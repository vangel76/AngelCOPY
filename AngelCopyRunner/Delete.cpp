#include "Delete.h"
#include "BatchQueue.h"
#include "../shared/Util.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <deque>
#include <map>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace angelcopy {

namespace {

std::wstring StripSep(std::wstring p) {
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    return p;
}

// \\?\ form so paths longer than MAX_PATH work. Explorer refuses those; we
// should not inherit that limit when deleting. Canonical: acutil::ExtLongPath.
std::wstring Ext(const std::wstring& p) { return acutil::ExtLongPath(p); }

std::wstring BaseName(const std::wstring& p) {
    std::wstring s = StripSep(p);
    size_t i = s.find_last_of(L"\\/");
    return (i == std::wstring::npos) ? s : s.substr(i + 1);
}

// Localized OS error text; canonical implementation in shared\Util.h.
std::wstring SysError(DWORD e) { return acutil::WinErrText(e); }

void ReportError(const DeleteSink& sink, const std::wstring& path, DWORD e) {
    if (sink.onError)
        sink.onError(path + L"  \x2014  " + SysError(e));
}

bool Cancelled(const DeleteSink& sink) {
    return sink.cancelled && sink.cancelled();
}

bool DeleteOneFile(const std::wstring& path, unsigned long long size,
                   const DeleteSink& sink) {
    std::wstring x = Ext(path);
    if (DeleteFileW(x.c_str())) {
        if (sink.onFile) sink.onFile(path, size);
        return true;
    }
    DWORD e = GetLastError();
    if (e == ERROR_ACCESS_DENIED) {
        // Most likely read-only; Explorer prompts here, we just clear it.
        SetFileAttributesW(x.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(x.c_str())) {
            if (sink.onFile) sink.onFile(path, size);
            return true;
        }
        e = GetLastError();
    }
    ReportError(sink, path, e);
    return false;
}

bool RemoveDir(const std::wstring& dir, const DeleteSink& sink) {
    std::wstring x = Ext(dir);
    if (RemoveDirectoryW(x.c_str())) return true;
    DWORD e = GetLastError();
    if (e == ERROR_ACCESS_DENIED) {
        SetFileAttributesW(x.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (RemoveDirectoryW(x.c_str())) return true;
        e = GetLastError();
    }
    ReportError(sink, dir, e);
    return false;
}

// ---- parallel tree delete --------------------------------------------------
// Measured (bench scenario D, 10k x 64 KiB): sequential 1358-1656 ms vs
// dir-sharded 8-thread pool 330-380 ms — 3.9x. (An earlier note claimed
// parallel deletion buys ~20% at best; that measured NAIVE parallelism. One
// directory's files per chunk sidesteps the NTFS per-directory serialization,
// exactly like the copy pool.) 16 threads measured no better than 8.

constexpr int    kDelThreads = 8;
constexpr size_t kDelChunkFiles = 256;

// Cap recursion so a pathologically deep tree (\\?\ paths allow ~32k chars,
// i.e. thousands of nesting levels) can't overflow the ~1 MB stack and crash
// the process mid-delete. At the cap we stop descending and report it as an
// error rather than crash. No normal tree comes near this.
constexpr int    kMaxDepth = 900;

// One selected folder. All targets share one pool: with a pool per target, 300
// selected folders cost 300 thread pools and a stop after each one (measured
// 336 ms against 107 ms for the same files under one parent).
struct TreeState {
    std::vector<std::wstring> dirsPost; // written by the walk only
    std::atomic<bool> ok{true};
    // Open batches plus the walk itself. Whoever brings it to zero removes the
    // folders, so a finished target is gone while others are still running.
    std::atomic<int> pending{1};
};

struct DelItem {
    std::wstring path;
    unsigned long long size;
    TreeState* tree; // null for a selected file
};

using DelQueue = BatchQueue<DelItem>;

// Streaming walk: enqueues one directory's files per chunk while the pool is
// already deleting earlier directories. Junctions/symlinks are removed as
// links inline, never followed. Real directories are collected post-order for
// the sequential bottom-up removal afterwards.
void WalkDelete(const std::wstring& dir, const DeleteSink& sink, DelQueue& q,
                TreeState& tree, int depth = 0) {
    std::atomic<bool>& ok = tree.ok;
    if (Cancelled(sink)) { ok = false; return; }
    if (depth >= kMaxDepth) {
        ReportError(sink, dir, ERROR_STACK_OVERFLOW);
        ok = false;
        return;
    }

    std::vector<DelItem> run;
    auto flush = [&] {
        if (!run.empty()) {
            tree.pending.fetch_add(1);
            q.Push(std::move(run));
        }
        run = std::vector<DelItem>();
    };

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((Ext(dir) + L"\\*").c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e != ERROR_FILE_NOT_FOUND) { ReportError(sink, dir, e); ok = false; }
    } else {
        do {
            if (Cancelled(sink)) { ok = false; break; }
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
                continue;

            std::wstring child = dir + L"\\" + fd.cFileName;

            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    // Junction/symlink: remove the link, never follow it —
                    // following would delete the target's contents.
                    if (!RemoveDir(child, sink)) ok = false;
                } else {
                    flush(); // keep chunks single-directory
                    WalkDelete(child, sink, q, tree, depth + 1);
                }
            } else {
                unsigned long long size =
                    ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                run.push_back(DelItem{std::move(child), size, &tree});
                if (run.size() >= kDelChunkFiles) flush();
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    flush();
    tree.dirsPost.push_back(dir);
}

// One batch (or the walk) of a target is through; the last one removes its
// folders. Bottom-up: every dir was pushed after its children, so plain order
// is already deepest-first. Only report removal errors when the files went — a
// dir left non-empty by a failed file delete is that failure, not a new one.
void FinishPart(TreeState& tree, const DeleteSink& sink) {
    if (tree.pending.fetch_sub(1) != 1) return;
    for (const auto& d : tree.dirsPost) {
        if (Cancelled(sink)) { tree.ok = false; return; }
        if (tree.ok.load()) {
            if (!RemoveDir(d, sink)) tree.ok = false;
        } else {
            RemoveDirectoryW(Ext(d).c_str());
        }
    }
}

// Attributes and size of every selected item, one round-trip each, fanned out:
// thousands of selected files on a share used to be asked one after the other.
struct TargetInfo {
    std::wstring path;
    DWORD attr = INVALID_FILE_ATTRIBUTES;
    DWORD error = 0;
    unsigned long long size = 0;
    bool mayBeCovered = false; // by name alone: a duplicate, or under another item
    bool covered = false; // listed twice, or a selected folder's walk gets it
    size_t wave = 0;      // higher goes first: it is reached through a link
    bool isDir() const { return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0; }
    bool isLink() const { return (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0; }
};

std::wstring Parent(const std::wstring& p) {
    const size_t cut = p.find_last_of(L'\\');
    if (cut == std::wstring::npos || cut == 0) return {};
    std::wstring up = p.substr(0, cut);
    if (up.size() == 2 && up[1] == L':') up += L'\\';
    return up.size() < p.size() ? up : std::wstring();
}

// Lookup key for paths that may name the same entry. LowerCopy only knows ASCII
// here, but the disk folds other letters too. SameEntry has the last word.
std::wstring PathKey(const std::wstring& p) {
    std::wstring k = p;
    if (!p.empty())
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, p.c_str(),
                      (int)p.size(), &k[0], (int)k.size(), nullptr, nullptr, 0);
    return k;
}

// `found` (optional) is told about each item as it comes in, on any thread.
std::vector<TargetInfo> StatTargets(
    const std::vector<std::wstring>& targets,
    const std::function<bool()>& cancelled,
    const std::function<void(const TargetInfo&)>& found = nullptr) {
    std::vector<TargetInfo> info;
    for (const auto& raw : targets) {
        std::wstring t = StripSep(raw);
        if (!t.empty()) { info.emplace_back(); info.back().path = std::move(t); }
    }
    std::unordered_set<std::wstring> keys;
    for (TargetInfo& t : info)
        t.mayBeCovered = !keys.insert(PathKey(t.path)).second;
    for (TargetInfo& t : info)
        for (std::wstring up = Parent(PathKey(t.path));
             !up.empty() && !t.mayBeCovered; up = Parent(up))
            t.mayBeCovered = keys.count(up) != 0;
    std::atomic<size_t> next{0};
    auto work = [&] {
        for (size_t i; (i = next.fetch_add(1)) < info.size();) {
            if (cancelled()) return;
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            if (GetFileAttributesExW(Ext(info[i].path).c_str(),
                                     GetFileExInfoStandard, &fa)) {
                info[i].attr = fa.dwFileAttributes;
                info[i].size =
                    ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
            } else {
                info[i].error = GetLastError();
            }
            if (found) found(info[i]);
        }
    };
    std::vector<std::thread> pool;
    const size_t threads = (std::min)((size_t)kDelThreads, info.size());
    for (size_t t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
    return info;
}

// The name of an entry as the disk stores it, empty if it cannot be read.
std::wstring StoredName(const std::wstring& path) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(Ext(path).c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return {};
    FindClose(h);
    return fd.cFileName;
}

// Do two paths that differ only in case name the same entry? In a
// case-sensitive folder they do not, and only the disk knows: compare the names
// it stores for the parts that differ.
bool SameEntry(const std::wstring& a, const std::wstring& b) {
    const bool unc = a.rfind(L"\\\\", 0) == 0;
    size_t from = 0, part = 0;
    for (size_t end; from < a.size(); from = end + 1, ++part) {
        end = a.find(L'\\', from);
        if (end == std::wstring::npos) end = a.size();
        if (a.compare(from, end - from, b, from, end - from) == 0) continue;
        if (unc ? part < 4 : part == 0) continue; // server, share, drive letter
        const std::wstring name = StoredName(a.substr(0, end));
        if (name.empty() || name != StoredName(b.substr(0, end))) return false;
    }
    return true;
}

// The one reading of a selection, shared by the count and the delete (search
// results can offer an item twice, or a folder together with its contents).
// Marks what another item already takes care of, and what must go before the
// rest because a selected link, or a link inside a selected folder, leads to it:
// a walk never enters a link, and once the link is gone the path is too.
// False if cancelled: the marks are incomplete then.
bool PlanSelection(std::vector<TargetInfo>& info,
                   const std::function<bool()>& cancelled) {
    using ByPath = std::unordered_map<std::wstring, std::vector<size_t>>;
    ByPath named, folders;
    auto find = [&info](const ByPath& m,
                        const std::wstring& path) -> const TargetInfo* {
        auto it = m.find(PathKey(path));
        if (it != m.end())
            for (size_t i : it->second)
                if (SameEntry(info[i].path, path)) return &info[i];
        return nullptr;
    };
    for (size_t i = 0; i < info.size(); ++i) {
        TargetInfo& t = info[i];
        if (cancelled()) return false;
        if (find(named, t.path)) { t.covered = true; continue; }
        const std::wstring key = PathKey(t.path);
        named[key].push_back(i);
        if (t.attr != INVALID_FILE_ATTRIBUTES && t.isDir()) folders[key].push_back(i);
    }
    if (folders.empty()) return true;

    std::unordered_map<std::wstring, bool> links; // asked once per folder
    auto isLink = [&links](const std::wstring& dir) {
        auto it = links.find(dir);
        if (it != links.end()) return it->second;
        const DWORD a = GetFileAttributesW(Ext(dir).c_str());
        // A folder that cannot be queried may be a link: what lies behind it
        // goes first, on its own.
        const DWORD e = a == INVALID_FILE_ATTRIBUTES ? GetLastError() : 0;
        const bool link = a == INVALID_FILE_ATTRIBUTES
                              ? e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND
                              : (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        return links.emplace(dir, link).first->second;
    };
    for (TargetInfo& t : info) {
        if (t.covered) continue;
        bool viaLink = false;
        std::vector<std::wstring> between; // folders not yet asked for a link
        for (std::wstring up = Parent(t.path); !up.empty(); up = Parent(up)) {
            if (cancelled()) return false;
            if (const TargetInfo* f = find(folders, up)) {
                for (const auto& dir : between) viaLink = isLink(dir) || viaLink;
                between.clear();
                if (!f->isLink() && !viaLink) { t.covered = true; break; }
                // Deeper paths first: a link behind a link goes before it.
                t.wave = 1 + std::count(t.path.begin(), t.path.end(), L'\\');
            }
            between.push_back(up);
        }
    }
    return true;
}

// Deletes one wave of the selection on one pool; returns when all of it is done,
// true if nothing failed or was left behind.
bool DeleteWave(const std::vector<const TargetInfo*>& items,
                const DeleteSink& sink) {
    std::atomic<bool> ok{true};
    std::deque<TreeState> trees; // stable addresses: the queue points into it
    DelQueue queue;
    std::vector<std::thread> pool;
    const size_t threads = items.size() == 1 && !items[0]->isDir() ? 1 : kDelThreads;
    for (size_t t = 0; t < threads; ++t)
        pool.emplace_back([&] {
            std::vector<DelItem> chunk;
            while (queue.Pop(chunk)) {
                TreeState* tree = chunk.front().tree; // batches are never mixed
                for (const DelItem& it : chunk) {
                    if (Cancelled(sink)) { ok = false; return; }
                    if (!DeleteOneFile(it.path, it.size, sink))
                        (tree ? tree->ok : ok) = false;
                }
                if (tree) FinishPart(*tree, sink);
            }
        });

    std::vector<DelItem> loose;
    auto flush = [&] {
        if (!loose.empty()) queue.Push(std::move(loose));
        loose = std::vector<DelItem>();
    };
    for (const TargetInfo* p : items) {
        const TargetInfo& t = *p;
        if (Cancelled(sink)) { ok = false; break; }
        if (t.attr == INVALID_FILE_ATTRIBUTES) {
            ReportError(sink, t.path, t.error);
            ok = false;
        } else if (!t.isDir()) {
            loose.push_back(DelItem{t.path, t.size, nullptr});
            if (loose.size() >= kDelChunkFiles) flush();
        } else {
            // The attributes date from before the first item. A folder that
            // has since become a junction must not be walked into.
            const DWORD now = GetFileAttributesW(Ext(t.path).c_str());
            if (now == INVALID_FILE_ATTRIBUTES) {
                ReportError(sink, t.path, GetLastError());
                ok = false;
            } else if ((now ^ t.attr) &
                       (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
                ReportError(sink, t.path, ERROR_UNTRUSTED_MOUNT_POINT);
                ok = false;
            } else if (t.isLink()) {
                if (!RemoveDir(t.path, sink)) ok = false;
            } else {
                flush();
                trees.emplace_back();
                WalkDelete(t.path, sink, queue, trees.back());
                FinishPart(trees.back(), sink);
            }
        }
    }
    flush();
    queue.Close();
    for (auto& t : pool) t.join();

    for (const TreeState& t : trees)
        if (!t.ok) ok = false;
    return ok;
}

// The pre-delete count is pure enumeration (sizes come free with the find
// data), so its cost is one FindFirstFile round-trip per directory —
// latency-bound on network/USB targets exactly like deletion itself. The
// serial recursive walk counted one directory at a time; the confirmation on
// a big tree made the user wait for minutes. Same cure as the deleter: a
// directory-granular work queue over kDelThreads workers, each accumulating
// into its own DeleteScan, merged at the end.
struct ScanWork {
    struct Entry {
        std::wstring dir;
        int depth = 0;
    };
    std::mutex m;
    std::condition_variable cv;
    std::deque<Entry> q;
    int active = 0;   // directories currently being enumerated
    bool done = false;

    void Push(std::wstring dir, int depth) {
        {
            std::lock_guard<std::mutex> l(m);
            q.push_back(Entry{std::move(dir), depth});
        }
        cv.notify_one();
    }
};

// Shared worker loop: kDelThreads pop directories until the queue is drained
// and nobody is left who could refill it. `perDir(entry, workerIndex)` does
// the actual enumeration (and pushes subdirectories back).
template <typename PerDir>
void DrainScanWork(ScanWork& work, ScanProgress* prog, PerDir perDir) {
    std::vector<std::thread> pool;
    for (int t = 0; t < kDelThreads; ++t)
        pool.emplace_back([&, t] {
            for (;;) {
                std::unique_lock<std::mutex> l(work.m);
                work.cv.wait(l, [&] { return work.done || !work.q.empty(); });
                if (work.q.empty()) return; // done and drained
                ScanWork::Entry e = std::move(work.q.front());
                work.q.pop_front();
                ++work.active;
                l.unlock();
                // On cancel just drain the queue; no further enumeration.
                if (!(prog && prog->cancel.load(std::memory_order_relaxed)))
                    perDir(e, t);
                l.lock();
                --work.active;
                // Last one out: queue empty and nobody left who could refill it.
                if (work.q.empty() && work.active == 0) {
                    work.done = true;
                    work.cv.notify_all();
                }
            }
        });
    for (auto& th : pool) th.join();
}

// Enumerate ONE directory into acc; subdirectories go back on the queue.
void ScanOneDir(const std::wstring& dir, int depth, DeleteScan& acc,
                ScanWork& work, ScanProgress* prog) {
    if (depth >= kMaxDepth) return; // matches WalkDelete's cap; stop descending
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((Ext(dir) + L"\\*").c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (prog && prog->cancel.load(std::memory_order_relaxed)) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            acc.dirs += 1;
            if (prog) prog->dirs.fetch_add(1, std::memory_order_relaxed);
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                work.Push(dir + L"\\" + fd.cFileName, depth + 1);
        } else {
            unsigned long long sz =
                ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            acc.files += 1;
            acc.bytes += sz;
            if (prog) {
                prog->files.fetch_add(1, std::memory_order_relaxed);
                prog->bytes.fetch_add(sz, std::memory_order_relaxed);
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

} // namespace

DeleteScan ScanDelete(const std::vector<std::wstring>& targets,
                      ScanProgress* prog) {
    DeleteScan s;
    ScanWork work;
    auto cancelled = [prog] {
        return prog && prog->cancel.load(std::memory_order_relaxed) != 0;
    };
    // One selected item into the live counter. It only ever goes up.
    auto tally = [prog](const TargetInfo& t) {
        if (!prog || t.attr == INVALID_FILE_ATTRIBUTES) return;
        if (t.isDir()) {
            prog->dirs.fetch_add(1, std::memory_order_relaxed);
        } else {
            prog->files.fetch_add(1, std::memory_order_relaxed);
            prog->bytes.fetch_add(t.size, std::memory_order_relaxed);
        }
    };
    // Counted while the queries run, so a slow target does not sit at zero.
    // Items another one may cover wait until that is decided.
    std::vector<TargetInfo> info =
        StatTargets(targets, cancelled, [&tally](const TargetInfo& t) {
            if (!t.mayBeCovered) tally(t);
        });
    if (cancelled() || !PlanSelection(info, cancelled)) return s;
    for (const TargetInfo& t : info) {
        s.sample.push_back(BaseName(t.path));
        if (t.attr == INVALID_FILE_ATTRIBUTES) continue;
        if (t.covered) continue; // counted with the item that covers it
        if (t.mayBeCovered) tally(t);
        if (t.isDir()) {
            s.dirs += 1;
            if (!t.isLink())
                work.q.push_back(ScanWork::Entry{t.path, 0}); // pre-pool: no lock yet
        } else {
            s.files += 1;
            s.bytes += t.size;
        }
    }
    if (work.q.empty()) return s;

    std::vector<DeleteScan> local(kDelThreads);
    DrainScanWork(work, prog, [&](const ScanWork::Entry& e, int t) {
        ScanOneDir(e.dir, e.depth, local[t], work, prog);
    });
    for (const auto& l : local) {
        s.files += l.files;
        s.dirs += l.dirs;
        s.bytes += l.bytes;
    }
    return s;
}

int DeleteTargets(const std::vector<std::wstring>& targets, const DeleteSink& sink) {
    const auto cancelled = [&sink] { return Cancelled(sink); };
    std::vector<TargetInfo> info = StatTargets(targets, cancelled);
    // An interrupted delete is not a complete one.
    if (Cancelled(sink)) return info.empty() ? 0 : 8;
    if (!PlanSelection(info, cancelled)) return 8;

    std::map<size_t, std::vector<const TargetInfo*>, std::greater<size_t>> waves;
    for (const TargetInfo& t : info)
        if (!t.covered) waves[t.wave].push_back(&t);

    bool ok = true;
    for (const auto& wave : waves) {
        if (Cancelled(sink)) return 8;
        if (!DeleteWave(wave.second, sink)) ok = false;
    }
    return ok ? 0 : 8;
}

} // namespace angelcopy
