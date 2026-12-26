#include "Robocopy.h"
#include "BatchQueue.h"
#include "../shared/Util.h"

#include <windows.h>
#include <shlwapi.h>
#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <thread>

#pragma comment(lib, "Shlwapi.lib")

namespace angelcopy {

namespace {

std::wstring StripTrailingSep(std::wstring p) {
    while (p.size() > 1 && (p.back() == L'\\' || p.back() == L'/')) {
        // keep a root like "C:\" intact
        if (p.size() == 3 && p[1] == L':') break;
        p.pop_back();
    }
    return p;
}

std::wstring ParentDir(const std::wstring& path) {
    std::wstring p = StripTrailingSep(path);
    size_t slash = p.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return p;
    if (slash == 2 && p[1] == L':') return p.substr(0, 3); // "C:\"
    return p.substr(0, slash);
}

// "X:\" — the one folder whose path ends in a separator and has no name.
bool IsDriveRoot(const std::wstring& path) {
    std::wstring p = StripTrailingSep(path);
    return p.size() == 3 && p[1] == L':';
}

std::wstring BaseName(const std::wstring& path) {
    std::wstring p = StripTrailingSep(path);
    if (IsDriveRoot(p)) return p.substr(0, 1); // whole drive -> folder "X"
    size_t slash = p.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? p : p.substr(slash + 1);
}

// Ext() below is declared after this point; forward-declare so the long-path
// form is used here too. A >MAX_PATH source directory that read as "not a
// directory" was planned as a loose-file job and then copied nothing.
std::wstring Ext(const std::wstring& p);

bool IsDirectory(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(Ext(path).c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    return acutil::JoinPath(StripTrailingSep(dir), name);
}

// \\?\ long-path form for the scan/enumeration side, so a source subtree past
// MAX_PATH is walked and classified exactly like the native engine copies it.
// Without this, FindFirstFile on a >MAX_PATH path fails and the scan silently
// omits those files — a copy reported complete but short, and (worse) in a
// mirror an existing source read as "missing" so its destination twin was
// purged. Canonical implementation: acutil::ExtLongPath (shared\Util.h).
std::wstring Ext(const std::wstring& p) { return acutil::ExtLongPath(p); }

std::wstring LowerCopy(std::wstring s) { return acutil::LowerCopy(std::move(s)); }

// Set once in main before any scan/transfer, read-only thereafter from every
// walk thread (see Robocopy.h). Lowercased directory names.
std::unordered_set<std::wstring> g_excludedDirs;

// Whether Account() collects per-file verdicts into ScanResult::classes for
// the engine carry (default OFF: tests and the robocopy fallback don't use
// it). Set between the confirmation and the run, read concurrently by the
// copy pool afterwards — same lifecycle contract as g_excludedDirs.
bool g_collectClasses = false;
std::unordered_map<std::wstring, FileClass> g_carriedClasses;

// Compare-dialog plumbing; same set-once-then-read-only contract as above.
bool g_collectConflicts = false;
std::unordered_map<std::wstring, FileDecision> g_fileDecisions;

bool SamePath(const std::wstring& a, const std::wstring& b) {
    return LowerCopy(StripTrailingSep(a)) == LowerCopy(StripTrailingSep(b));
}

bool Exists(const std::wstring& p) {
    // Long-path form: UniqueCopyName uses this to find a free "<name> - Kopie";
    // a bare query on a >MAX_PATH candidate reads as free and the copy then
    // OVERWRITES the existing one.
    return GetFileAttributesW(Ext(p).c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Windows-style "<stem> - <copyWord><ext>", bumped to " (2)", " (3)" … until
// the name is free in `dir`. For files the extension is the last dot (so
// "a.tar.gz" -> "a.tar - Kopie.gz", matching Explorer); folders have none.
std::wstring UniqueCopyName(const std::wstring& dir, const std::wstring& name,
                            bool isDir, const std::wstring& copyWord) {
    std::wstring stem = name, ext;
    if (!isDir) {
        size_t dot = name.find_last_of(L'.');
        if (dot != std::wstring::npos && dot != 0) {
            stem = name.substr(0, dot);
            ext = name.substr(dot);
        }
    }
    for (int n = 1;; ++n) {
        std::wstring cand = stem + L" - " + copyWord;
        if (n > 1) cand += L" (" + std::to_wstring(n) + L")";
        cand += ext;
        if (!Exists(JoinPath(dir, cand))) return cand;
    }
}

bool IsLink(const std::wstring& path) {
    DWORD a = GetFileAttributesW(Ext(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
}

// Selected paths, found again under any spelling the disk takes for the same
// entry: "C:\J\f.txt" lies in a selected "c:\j".
class SelectedPaths {
public:
    bool has(const std::wstring& path) const {
        auto it = byKey_.find(LowerCopy(path));
        if (it != byKey_.end())
            for (const auto& s : it->second)
                if (acutil::SameEntry(s, path)) return true;
        return false;
    }
    // False if it was there already.
    bool add(const std::wstring& path) {
        if (has(path)) return false;
        byKey_[LowerCopy(path)].push_back(path);
        return true;
    }

private:
    std::unordered_map<std::wstring, std::vector<std::wstring>> byKey_;
};

// Search results can offer a folder together with something inside it. A move
// takes the inner item along with its folder, so its own job would only find
// its source gone. Two exceptions keep the job and run it first: the folder's
// move does not reach the item (a link or an excluded folder lies between), or
// the item is reached through a selected link, which must not move away first.
void DropItemsInMovedFolders(std::vector<RoboJob>& jobs) {
    SelectedPaths moved, links;
    for (const RoboJob& j : jobs)
        if (j.files.empty()) (IsLink(j.srcDir) ? links : moved).add(j.srcDir);
    enum class Reach { Outside, TakenAlong, First };
    // Is a move never going to walk into `p`?
    auto closed = [](const std::wstring& p) {
        return IsLink(p) || IsExcludedDir(BaseName(p));
    };
    auto reach = [&](std::wstring p) { // does a moved folder's walk get into p?
        std::vector<std::wstring> between;
        bool throughLink = false;
        for (;;) {
            if (moved.has(p)) {
                for (const auto& d : between)
                    if (closed(d)) return Reach::First;
                return Reach::TakenAlong;
            }
            if (links.has(p)) throughLink = true;
            between.push_back(p);
            const std::wstring up = ParentDir(p);
            if (up.size() >= p.size())
                return throughLink ? Reach::First : Reach::Outside;
            p = up;
        }
    };
    std::vector<RoboJob> first, rest;
    for (RoboJob& j : jobs) {
        Reach r = Reach::Outside;
        if (j.files.empty()) {
            const std::wstring up = ParentDir(j.srcDir);
            if (up.size() < j.srcDir.size()) r = reach(up);
            if (r == Reach::TakenAlong && closed(j.srcDir)) r = Reach::First;
        } else {
            r = reach(j.srcDir);
            if (r == Reach::TakenAlong) { // the walk skips linked files, too
                std::vector<std::wstring> linked;
                for (const auto& f : j.files)
                    if (IsLink(JoinPath(j.srcDir, f))) linked.push_back(f);
                if (!linked.empty()) { j.files = std::move(linked); r = Reach::First; }
            }
        }
        if (r == Reach::TakenAlong) continue;
        j.runsFirst = r == Reach::First;
        (j.runsFirst ? first : rest).push_back(std::move(j));
    }
    // Deeper paths first: what lies behind a link goes before the link. Loose
    // files are one level below their folder, so they precede its own job.
    auto depth = [](const RoboJob& j) { return j.srcDir.size() + (j.files.empty() ? 0 : 1); };
    std::stable_sort(first.begin(), first.end(), [&](const RoboJob& a, const RoboJob& b) {
        return depth(a) > depth(b);
    });
    for (RoboJob& j : rest) first.push_back(std::move(j));
    jobs = std::move(first);
}

} // namespace

std::vector<RoboJob> PlanJobs(Operation op,
                              const std::wstring& destDir,
                              const std::vector<std::wstring>& sources,
                              const std::wstring& copyWord) {
    std::vector<RoboJob> jobs;
    // parent dir -> index into `jobs` for grouped loose files. Exact spelling:
    // in a case-sensitive folder "A" and "a" are two parents.
    std::map<std::wstring, size_t> fileGroups;
    SelectedPaths seen;
    const bool isCopy = (op == Operation::Copy);

    for (const auto& raw : sources) {
        std::wstring src = StripTrailingSep(raw);
        if (src.empty()) continue;
        // Listed twice. In a case-sensitive folder "README" and "readme" are two
        // files, so another spelling alone does not make it the same.
        if (!seen.add(src)) continue;

        if (IsDirectory(src)) {
            // Whole-tree copy: C:\a\sub  ->  dest\sub
            RoboJob job;
            job.srcDir = src;
            std::wstring dst = JoinPath(destDir, BaseName(src));
            if (SamePath(dst, src)) {
                // Pasting a folder into its own parent. A move onto itself is a
                // no-op — drop it; a copy becomes "<name> - Kopie".
                if (!isCopy) continue;
                dst = JoinPath(destDir,
                               UniqueCopyName(destDir, BaseName(src), true, copyWord));
            }
            job.dstDir = std::move(dst);
            jobs.push_back(std::move(job));
        } else {
            std::wstring parent = ParentDir(src);
            std::wstring dstDir = StripTrailingSep(destDir);
            std::wstring name = BaseName(src);

            if (SamePath(parent, dstDir)) {
                // Same-folder paste of a loose file. Move onto itself: nothing
                // to do. Copy: emit an own job with a renamed destination.
                if (!isCopy) continue;
                RoboJob job;
                job.srcDir = parent;
                job.dstDir = dstDir;
                job.files.push_back(name);
                job.dstNames.push_back(
                    UniqueCopyName(dstDir, name, false, copyWord));
                jobs.push_back(std::move(job));
                continue;
            }

            // Different folder: group by parent directory so files sharing a
            // folder become one job with multiple file filters.
            auto it = fileGroups.find(parent);
            if (it == fileGroups.end()) {
                RoboJob job;
                job.srcDir = parent;
                job.dstDir = dstDir;
                job.files.push_back(name);
                fileGroups[parent] = jobs.size();
                jobs.push_back(std::move(job));
            } else {
                jobs[it->second].files.push_back(name);
            }
        }
    }
    if (!isCopy) DropItemsInMovedFolders(jobs);
    return jobs;
}

namespace {

// Where a path really is: links, subst drives and mount points resolved, on
// local volumes in volume-GUID form. Two spellings of one folder compare equal
// this way. File IDs are deliberately not used: a cloned backup disk carries
// the same volume serial and the same IDs as its original.
std::wstring FinalPath(const std::wstring& p) {
    HANDLE h = CreateFileW(Ext(p).c_str(), FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    std::wstring out;
    for (DWORD flags : {(DWORD)VOLUME_NAME_GUID, (DWORD)VOLUME_NAME_DOS}) {
        std::wstring buf(512, L'\0');
        DWORD n = GetFinalPathNameByHandleW(h, &buf[0], (DWORD)buf.size(), flags);
        if (n > buf.size()) {
            buf.resize(n);
            n = GetFinalPathNameByHandleW(h, &buf[0], (DWORD)buf.size(), flags);
        }
        if (n && n < buf.size()) { buf.resize(n); out = std::move(buf); break; }
    }
    CloseHandle(h);
    return out;
}

// Comparison keys for folders that may not exist yet. The parent is resolved
// once per distinct folder, so 300 selected folders on a share cost one stat
// each instead of one open each.
class DirKeys {
public:
    std::wstring Of(const std::wstring& path) {
        const std::wstring p = StripTrailingSep(path);
        const std::wstring parent = ParentDir(p);
        const std::wstring name = BaseName(p);
        const DWORD a = GetFileAttributesW(Ext(p).c_str());
        // The last component names itself unless it is a root, a link or
        // possibly an 8.3 short name.
        if (PathIsRootW(p.c_str()) || parent.size() >= p.size() ||
            (a != INVALID_FILE_ATTRIBUTES &&
             ((a & FILE_ATTRIBUTE_REPARSE_POINT) ||
              name.find(L'~') != std::wstring::npos))) {
            std::wstring f = FinalPath(p);
            return Key(f.empty() ? p : f);
        }
        return Key(JoinPath(ParentKey(parent), name));
    }

private:
    static std::wstring Key(const std::wstring& p) {
        return LowerCopy(StripTrailingSep(p));
    }
    std::wstring ParentKey(const std::wstring& dir) {
        // Cached by the exact spelling: in a case-sensitive folder "A" and "a"
        // are two folders, and two links can lead to different places.
        const std::wstring k = StripTrailingSep(dir);
        auto it = cache_.find(k);
        if (it != cache_.end()) return it->second;
        std::wstring v = FinalPath(dir);
        if (v.empty()) {
            // Missing or unreadable: resolve what is above it, keep the rest.
            const std::wstring up = ParentDir(dir);
            v = (PathIsRootW(dir.c_str()) || up.size() >= StripTrailingSep(dir).size())
                    ? dir : JoinPath(ParentKey(up), BaseName(dir));
        }
        v = Key(v);
        cache_.emplace(k, v);
        return v;
    }
    std::unordered_map<std::wstring, std::wstring> cache_;
};

bool SameOrInside(const std::wstring& key, const std::wstring& folderKey) {
    const std::wstring f = JoinPath(folderKey, L"");
    return key == folderKey || key.compare(0, f.size(), f) == 0;
}

std::wstring TargetName(const RoboJob& j, size_t i) {
    return i < j.dstNames.size() ? j.dstNames[i] : j.files[i];
}

} // namespace

void KeepSameNamesApart(std::vector<RoboJob>& jobs) {
    // Every name first, so a new "a (2).jpg" cannot land on a real one that is
    // only planned later.
    std::unordered_set<std::wstring> planned, used;
    for (const RoboJob& j : jobs) {
        if (j.files.empty()) planned.insert(LowerCopy(j.dstDir));
        for (size_t i = 0; i < j.files.size(); ++i)
            planned.insert(LowerCopy(JoinPath(j.dstDir, TargetName(j, i))));
    }
    // Existing destination entries are deliberately not considered: they are
    // ordinary conflicts, and repeating a copy must reproduce the same names
    // instead of piling up numbers.
    auto freeName = [&](const std::wstring& dir, const std::wstring& name, bool isDir) {
        for (int n = 2;; ++n) {
            std::wstring cand = isDir ? name + L" (" + std::to_wstring(n) + L")"
                                      : NumberedName(name, n);
            if (planned.insert(LowerCopy(JoinPath(dir, cand))).second) return cand;
        }
    };
    for (RoboJob& j : jobs) {
        if (j.files.empty()) {
            if (!used.insert(LowerCopy(j.dstDir)).second) {
                const std::wstring dir = ParentDir(j.dstDir);
                j.dstDir = JoinPath(dir, freeName(dir, BaseName(j.dstDir), true));
            }
            continue;
        }
        for (size_t i = 0; i < j.files.size(); ++i) {
            if (used.insert(LowerCopy(JoinPath(j.dstDir, TargetName(j, i)))).second)
                continue;
            while (j.dstNames.size() < j.files.size())
                j.dstNames.push_back(j.files[j.dstNames.size()]);
            j.dstNames[i] = freeName(j.dstDir, j.dstNames[i], false);
        }
    }
}

// Compared by where the folders really are: a junction can name a source that
// another job writes to.
bool JobsInteract(Operation op, const std::vector<RoboJob>& jobs) {
    if (jobs.size() < 2) return false;
    for (const RoboJob& j : jobs)
        if (j.runsFirst) return true; // it has to run before its folder
    DirKeys keys;
    using Paths = std::unordered_multimap<std::wstring, size_t>; // key -> job
    Paths read, written;
    // A drive root ends in a separator; the walk up below compares without one.
    auto bare = [](std::wstring k) {
        while (!k.empty() && k.back() == L'\\') k.pop_back();
        return k;
    };
    for (size_t i = 0; i < jobs.size(); ++i) {
        const RoboJob& j = jobs[i];
        const std::wstring s = keys.Of(j.srcDir), d = keys.Of(j.dstDir);
        if (j.files.empty()) {
            read.emplace(bare(s), i);
            written.emplace(bare(d), i);
        }
        for (size_t f = 0; f < j.files.size(); ++f) {
            read.emplace(LowerCopy(JoinPath(s, j.files[f])), i);
            written.emplace(LowerCopy(JoinPath(d, TargetName(j, f))), i);
        }
    }
    if (op == Operation::Move) // taking away changes the source, too
        written.insert(read.begin(), read.end());
    // Is `k`, or a folder above it, another job's entry in `m`?
    auto touches = [](const Paths& m, std::wstring k, size_t self) {
        for (;;) {
            const auto range = m.equal_range(k);
            for (auto it = range.first; it != range.second; ++it)
                if (it->second != self) return true;
            const size_t cut = k.find_last_of(L'\\');
            if (cut == std::wstring::npos) return false;
            k.resize(cut);
        }
    };
    for (const auto& e : read)
        if (touches(written, e.first, e.second)) return true;
    for (const auto& e : written)
        if (touches(read, e.first, e.second)) return true;
    return false;
}

PlanIssue CheckJobs(const std::vector<RoboJob>& jobs, bool mirror) {
    DirKeys keys;
    std::vector<std::wstring> srcKeys, dstKeys;
    for (const RoboJob& j : jobs) {
        srcKeys.push_back(keys.Of(j.srcDir));
        dstKeys.push_back(keys.Of(j.dstDir));
        if (j.files.empty() && SameOrInside(dstKeys.back(), srcKeys.back()))
            return {PlanProblem::TargetInsideSource, j.dstDir};
        // Merging "a\\a" upwards into "a" is fine unless there is an "a\\a\\a":
        // its files would land on files of the source that are still to be
        // copied.
        if (j.files.empty() && !mirror && SameOrInside(srcKeys.back(), dstKeys.back()) &&
            Exists(JoinPath(j.srcDir, srcKeys.back().substr(
                                          JoinPath(dstKeys.back(), L"").size()))))
            return {PlanProblem::TargetOverSource, j.srcDir};
    }
    if (!mirror) return {};
    // A mirror deletes below every destination folder. No source may live
    // there, and no two sources may share one: each would purge the other's.
    std::unordered_set<std::wstring> targets, purged;
    std::vector<std::pair<std::wstring, std::wstring>> written; // key, path
    for (size_t i = 0; i < jobs.size(); ++i) {
        const RoboJob& j = jobs[i];
        if (j.files.empty()) {
            purged.insert(dstKeys[i]);
            written.emplace_back(dstKeys[i], j.dstDir);
            if (!targets.insert(dstKeys[i]).second)
                return {PlanProblem::SameTarget, j.dstDir};
        }
        for (size_t k = 0; k < j.files.size(); ++k) {
            const std::wstring t = JoinPath(dstKeys[i], TargetName(j, k));
            written.emplace_back(LowerCopy(t), JoinPath(j.dstDir, TargetName(j, k)));
            if (!targets.insert(LowerCopy(t)).second)
                return {PlanProblem::SameTarget, JoinPath(j.dstDir, TargetName(j, k))};
        }
    }
    // The names may not nest and the places still do (a destination that is a
    // link into another one): the outer purge would take the inner files.
    for (const auto& w : written)
        for (std::wstring k = w.first;;) {
            const size_t cut = k.find_last_of(L'\\');
            if (cut == std::wstring::npos) break;
            k.resize(cut);
            if (purged.count(k)) return {PlanProblem::SameTarget, w.second};
        }
    for (size_t i = 0; i < jobs.size(); ++i)
        for (std::wstring k = srcKeys[i];;) { // the source and everything above it
            if (purged.count(k))
                return {PlanProblem::SourceInsideTarget, jobs[i].srcDir};
            const size_t cut = k.find_last_of(L'\\');
            if (cut == std::wstring::npos) break;
            k.resize(cut);
        }
    return {};
}

bool SkipsAtRoot(const std::wstring& srcDir, const wchar_t* name) {
    if (!PathIsRootW(srcDir.c_str())) return false;
    for (const wchar_t* own : {L"System Volume Information", L"$RECYCLE.BIN",
                               L"pagefile.sys", L"swapfile.sys", L"hiberfil.sys"})
        if (_wcsicmp(name, own) == 0) return true;
    return false;
}

namespace {

constexpr size_t kConflictSampleMax = 500;

unsigned long long FileTimeToU64(const FILETIME& ft) {
    return ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

constexpr unsigned long long kTimeTolerance = 20000000ULL; // 2s in 100ns ticks

} // namespace

// Definition lives in Robocopy.cpp next to the scan that depends on it; the
// declaration is public (Robocopy.h) for the native engine.
static FileClass Compare(const DirListing::Entry& d, unsigned long long srcSize,
                         const FILETIME& srcTime, unsigned long long& dstSize) {
    // A folder where the file belongs is never "the same", whatever its date.
    if (d.attr & FILE_ATTRIBUTE_DIRECTORY) return FileClass::DiffNewer;

    dstSize = d.size;
    unsigned long long a = FileTimeToU64(srcTime);
    unsigned long long b = FileTimeToU64(d.mtime);
    unsigned long long diff = (a > b) ? a - b : b - a;

    if (dstSize == srcSize && diff <= kTimeTolerance) return FileClass::Same;
    // Same timestamp but different size is robocopy's "changed": copied by
    // default and not excluded by /XO, so it belongs with the newer bucket.
    if (b > a && diff > kTimeTolerance) return FileClass::DiffOlder;
    return FileClass::DiffNewer;
}

FileClass ClassifyFile(const std::wstring& dst, unsigned long long srcSize,
                       const FILETIME& srcTime, unsigned long long& dstSize) {
    dstSize = 0;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(Ext(dst).c_str(), GetFileExInfoStandard, &fa))
        return FileClass::Lonely;
    return Compare({fa.dwFileAttributes,
                    ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow,
                    fa.ftLastWriteTime},
                   srcSize, srcTime, dstSize);
}

FileClass ClassifyFile(DirListing* listing, const std::wstring& dst,
                       unsigned long long srcSize, const FILETIME& srcTime,
                       unsigned long long& dstSize) {
    DirListing::Entry e;
    if (!listing || !listing->Find(dst, e))
        return ClassifyFile(dst, srcSize, srcTime, dstSize);
    dstSize = 0;
    return Compare(e, srcSize, srcTime, dstSize);
}

void DirListing::Read() {
    if (wanted_ < kMinWanted) return;
    // Measured per entry on a share: 5 us listed, 42 us asked for by eight
    // threads; locally 0.7 against 9.5. Up to eight times as many entries as
    // files still pays, and 1000 entries fit a few round-trips anyway.
    const size_t limit = wanted_ * 8 + 1000;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(Ext(JoinPath(dir_, L"*")).c_str(), FindExInfoBasic,
                                &fd, FindExSearchNameMatch, nullptr,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        // Checked before links are passed over: a folder full of them must not
        // be read to its end after a cancel.
        if (entries_.size() >= limit || (cancelled_ && cancelled_())) {
            entries_.clear();
            break;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        entries_.emplace(
            fd.cFileName,
            Entry{fd.dwFileAttributes,
                  ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow,
                  fd.ftLastWriteTime});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool DirListing::Find(const std::wstring& path, Entry& e) {
    std::call_once(once_, [this] { Read(); });
    if (entries_.empty()) return false;
    auto it = entries_.find(path.substr(path.find_last_of(L'\\') + 1));
    if (it == entries_.end()) return false;
    e = it->second;
    return true;
}

namespace {

void CollectClass(ScanResult& acc, FileClass fc, const std::wstring& dst) {
    // Fast-path Lonely entries arrive with an empty dst (no strings built);
    // the engine's dstFresh shortcut covers those statlessly anyway.
    if (g_collectClasses && !dst.empty())
        acc.classes.emplace(dst, fc);
}

void Account(ScanResult& acc, FileClass fc, unsigned long long size,
             unsigned long long dstSize, const std::wstring& src,
             const std::wstring& dst) {
    unsigned long long grow = (size > dstSize) ? size - dstSize : 0;
    CollectClass(acc, fc, dst);
    switch (fc) {
    case FileClass::Lonely:
        acc.lonelyFiles++; acc.lonelyBytes += size;
        return;
    case FileClass::Same:
        acc.sameFiles++;   acc.sameBytes += size;
        return;
    case FileClass::DiffNewer:
        acc.newerFiles++;  acc.newerBytes += size;
        acc.newerGrowBytes += grow;
        break;
    case FileClass::DiffOlder:
        acc.olderFiles++;  acc.olderBytes += size;
        acc.olderGrowBytes += grow;
        break;
    }
    acc.conflicts++;
    if (acc.conflictSample.size() < kConflictSampleMax)
        acc.conflictSample.push_back(dst);
    if (g_collectConflicts && acc.conflictItems.size() < kMaxConflictItems)
        acc.conflictItems.push_back(ConflictItem{src, dst, size, dstSize, fc});
}

// (The former single-threaded ScanTree lives on as WalkForScan below: same
// walk, but the expensive per-file destination stats fan out to a pool.)

} // namespace

// ---- parallel destination classification ----------------------------------
// The scan's cost is NOT the source enumeration — it is the one destination
// stat per file (ClassifyFile), a latency-bound metadata round-trip that on a
// slow USB/SMB target dominates "Preparing" entirely. Latency parallelizes:
// the delete pool measured 3.5x with 8 threads on exactly this kind of load.
// So the walk (producer) stays single-threaded and cheap, while the per-file
// classification fans out to a small pool. Each worker accumulates into its
// own ScanResult; results merge at the end (order inside conflictSample is
// arbitrary anyway). 8 threads mirrors kDelThreads — same bound, same disk
// behavior (re-measure per target before changing, as ever).

namespace {

constexpr int kScanThreads = 8;

struct ScanFileItem {
    std::wstring src, dst;
    unsigned long long size;
    FILETIME mtime;
    std::shared_ptr<DirListing> listing; // of the destination folder
    bool selected = false; // picked one by one: size and date still to be read
};

using ScanQueue = BatchQueue<ScanFileItem>;

// Same safety net as the copy/delete chunk split: without a cap one flat
// 100k-file directory would land as ONE batch on ONE of the 8 workers while
// the other 7 idle — on exactly the latency-bound load this pool exists for.
constexpr size_t kScanBatchFiles = 256;

// Hand one destination folder's files to the pool.
void PushForScan(std::vector<ScanFileItem>& files,
                 std::shared_ptr<DirListing> listing, ScanQueue& queue) {
    if (files.empty()) return;
    std::vector<ScanFileItem> batch;
    for (auto& f : files) {
        f.listing = listing;
        batch.push_back(std::move(f));
        if (batch.size() >= kScanBatchFiles) { queue.Push(std::move(batch)); batch = {}; }
    }
    if (!batch.empty()) queue.Push(std::move(batch));
    files = {};
}

std::function<bool()> Stop(const ScanProgress* prog) {
    return [prog] { return prog && prog->cancel.load(std::memory_order_relaxed) != 0; };
}

// Walk one tree, pushing per-directory batches of files that still need the
// destination stat. Files under a missing destination dir are accounted
// directly as Lonely (no stat needed, no batch).
void WalkForScan(const std::wstring& srcDir, const std::wstring& dstDir,
                 ScanResult& lonelyAcc, ScanProgress* prog, ScanQueue& queue,
                 int depth, bool dstExists) {
    if (depth >= kMaxTreeDepth) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(Ext(srcDir + L"\\*").c_str(), FindExInfoBasic,
                                &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return; // the copy walk reports it
    // Subfolders follow after the files: the listing has to know how many files
    // it serves before the first batch leaves, and this way only one folder's
    // files are held back, not those of all its parents.
    std::vector<ScanFileItem> files;
    std::vector<std::wstring> subdirs;
    do {
        if (prog && prog->cancel.load(std::memory_order_relaxed)) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue; // /XJ
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            IsExcludedDir(fd.cFileName))
            continue; // /XD
        if (depth == 0 && SkipsAtRoot(srcDir, fd.cFileName)) continue;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            subdirs.push_back(fd.cFileName);
        } else {
            if (prog) prog->files.fetch_add(1, std::memory_order_relaxed);
            unsigned long long size =
                ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (!dstExists) {
                // Lonely by construction: Account uses neither path for this
                // class, so the fast path builds no strings at all.
                Account(lonelyAcc, FileClass::Lonely, size, 0, L"", L"");
            } else {
                files.push_back(ScanFileItem{acutil::JoinPath(srcDir, fd.cFileName),
                                             acutil::JoinPath(dstDir, fd.cFileName),
                                             size, fd.ftLastWriteTime, nullptr});
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    PushForScan(files,
                std::make_shared<DirListing>(dstDir, files.size(), Stop(prog)), queue);
    for (const std::wstring& name : subdirs) {
        if (prog && prog->cancel.load(std::memory_order_relaxed)) return;
        std::wstring dst = acutil::JoinPath(dstDir, name);
        const bool childDst = dstExists && IsDirectory(dst);
        WalkForScan(acutil::JoinPath(srcDir, name), dst, lonelyAcc, prog, queue,
                    depth + 1, childDst);
    }
}

void MergeScan(ScanResult& into, ScanResult& from) {
    into.lonelyBytes += from.lonelyBytes;   into.lonelyFiles += from.lonelyFiles;
    into.sameBytes += from.sameBytes;       into.sameFiles += from.sameFiles;
    into.newerBytes += from.newerBytes;     into.newerFiles += from.newerFiles;
    into.olderBytes += from.olderBytes;     into.olderFiles += from.olderFiles;
    into.newerGrowBytes += from.newerGrowBytes;
    into.olderGrowBytes += from.olderGrowBytes;
    into.conflicts += from.conflicts;
    for (auto& s : from.conflictSample)
        if (into.conflictSample.size() < kConflictSampleMax)
            into.conflictSample.push_back(std::move(s));
    // Capped like the per-worker lists: over the cap the merged list is
    // short of `conflicts`, which is exactly what conflictItemsComplete()
    // detects (the compare dialog is then not offered).
    for (auto& c : from.conflictItems)
        if (into.conflictItems.size() < kMaxConflictItems)
            into.conflictItems.push_back(std::move(c));
    if (into.classes.empty()) into.classes = std::move(from.classes);
    else into.classes.merge(from.classes);
}

} // namespace

ScanResult ScanJobs(const std::vector<RoboJob>& jobs, ScanProgress* prog) {
    ScanResult r;
    // Pool + queue live across all whole-tree jobs so one warm-up serves all.
    ScanQueue queue;
    std::vector<ScanResult> local(kScanThreads);
    std::vector<std::thread> pool;
    for (int t = 0; t < kScanThreads; ++t)
        pool.emplace_back([&queue, &local, t, prog] {
            std::vector<ScanFileItem> batch;
            while (queue.Pop(batch))
                for (auto& it : batch) {
                    if (prog && prog->cancel.load(std::memory_order_relaxed))
                        return;
                    if (it.selected) {
                        WIN32_FILE_ATTRIBUTE_DATA fa{};
                        if (!GetFileAttributesExW(Ext(it.src).c_str(),
                                                  GetFileExInfoStandard, &fa))
                            continue; // the engine reports it
                        it.size = ((unsigned long long)fa.nFileSizeHigh << 32) |
                                  fa.nFileSizeLow;
                        it.mtime = fa.ftLastWriteTime;
                    }
                    unsigned long long dstSize = 0;
                    FileClass fc = ClassifyFile(it.listing.get(), it.dst, it.size,
                                                it.mtime, dstSize);
                    Account(local[t], fc, it.size, dstSize, it.src, it.dst);
                }
        });

    // Jobs that put selected files into the same folder share its listing.
    std::unordered_map<std::wstring, size_t> wanted;
    for (const RoboJob& job : jobs)
        if (!job.files.empty()) wanted[job.dstDir] += job.files.size();
    std::unordered_map<std::wstring, std::shared_ptr<DirListing>> listings;

    for (const RoboJob& job : jobs) {
        if (prog && prog->cancel.load(std::memory_order_relaxed)) break;
        if (job.files.empty()) {
            // Whole-tree job: srcDir maps onto dstDir. If the destination root
            // doesn't exist (fresh backup), the whole tree is Lonely and every
            // per-file destination stat is skipped — the scan collapses to a
            // source-only walk, which is what makes "Preparing" fast on a slow
            // target. Otherwise the stats fan out to the pool above.
            WalkForScan(job.srcDir, job.dstDir, r, prog, queue, 0,
                        IsDirectory(job.dstDir));
        } else {
            std::vector<ScanFileItem> files;
            for (size_t i = 0; i < job.files.size(); ++i) {
                if (prog) prog->files.fetch_add(1, std::memory_order_relaxed);
                files.push_back(ScanFileItem{
                    acutil::JoinPath(job.srcDir, job.files[i]),
                    acutil::JoinPath(job.dstDir, TargetName(job, i)), 0, {},
                    nullptr, true});
            }
            auto& listing = listings[job.dstDir];
            if (!listing)
                listing = std::make_shared<DirListing>(job.dstDir, wanted[job.dstDir],
                                                       Stop(prog));
            PushForScan(files, listing, queue);
        }
    }

    queue.Close();
    for (auto& t : pool) t.join();
    for (auto& l : local) MergeScan(r, l);
    return r;
}

bool PolicyCopies(Conflict policy, FileClass fc) {
    switch (fc) {
    case FileClass::Lonely:    return true;  // nothing at the destination
    case FileClass::Same:      return false; // identical is never copied
    case FileClass::DiffNewer: return policy != Conflict::Skip;
    case FileClass::DiffOlder: return policy == Conflict::Replace;
    }
    return true;
}

namespace {

// The four class buckets of a ScanResult, so the aggregates below iterate
// against PolicyCopies instead of each re-encoding the policy by hand.
struct ClassBucket {
    FileClass fc;
    unsigned long long files, bytes;
};

std::array<ClassBucket, 4> BucketsOf(const ScanResult& s) {
    return {{{FileClass::Lonely, s.lonelyFiles, s.lonelyBytes},
             {FileClass::Same, s.sameFiles, s.sameBytes},
             {FileClass::DiffNewer, s.newerFiles, s.newerBytes},
             {FileClass::DiffOlder, s.olderFiles, s.olderBytes}}};
}

} // namespace

void ExpectedFor(const ScanResult& s, Conflict policy,
                 unsigned long long& bytes, unsigned long long& files) {
    bytes = files = 0;
    for (const auto& b : BucketsOf(s))
        if (PolicyCopies(policy, b.fc)) { bytes += b.bytes; files += b.files; }
}

unsigned long long NeededSpaceFor(const ScanResult& s, Conflict policy) {
    // Lonely files cost their full size; overwrites cost only their GROWTH
    // (in-place, measured) — deliberately not a plain bucket sum. Which
    // classes are overwritten at all still comes from the shared predicate.
    unsigned long long need = s.lonelyBytes;
    if (PolicyCopies(policy, FileClass::DiffNewer)) need += s.newerGrowBytes;
    if (PolicyCopies(policy, FileClass::DiffOlder)) need += s.olderGrowBytes;
    return need;
}

bool IsAbsent(const std::wstring& path) {
    if (GetFileAttributesW(Ext(path).c_str()) != INVALID_FILE_ATTRIBUTES)
        return false;
    // Only these two mean "not there". Access denied, a sharing problem or a
    // dropped connection say nothing about the entry, and a mirror that took
    // them for "missing" would delete the backup of a file it could not read.
    const DWORD e = GetLastError();
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
}

namespace {

// Walk one destination directory; anything not present in the source (or
// present with a different type) is an extra. Recurse only where BOTH sides
// are real directories — a reparse point at the destination is either an
// extra (deleted as a link) or left alone, never entered.
void FindExtras(const std::wstring& srcDir, const std::wstring& dstDir,
                std::vector<std::wstring>& out, ScanProgress* prog,
                int depth = 0) {
    // At the depth cap, stop descending WITHOUT emitting extras: an unscanned
    // level must never have its destination entries deleted as "missing".
    if (depth >= kMaxTreeDepth) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(Ext(dstDir + L"\\*").c_str(), FindExInfoBasic,
                                &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return;
    // The source twin is read whole, not entry by entry. Its size is unknown
    // here, but the copy walk has just read it as well, so no limit applies.
    DirListing source(srcDir, SIZE_MAX / 16, Stop(prog));
    do {
        if (prog && prog->cancel.load(std::memory_order_relaxed)) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        // /XD safety: an excluded folder at the destination is neither purged
        // nor entered — the copy skipped it, so treating it as "not in source"
        // would delete the cache the user asked to keep.
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            IsExcludedDir(fd.cFileName))
            continue;
        if (depth == 0 && SkipsAtRoot(srcDir, fd.cFileName)) continue;
        if (prog && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            prog->files.fetch_add(1, std::memory_order_relaxed);

        std::wstring dst = acutil::JoinPath(dstDir, fd.cFileName);
        std::wstring src = acutil::JoinPath(srcDir, fd.cFileName);
        bool dstIsDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        bool dstIsLink = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;

        // MUST be \\?\-prefixed: a long src path reading as INVALID here would
        // mark an existing source entry as "extra" and DELETE its destination
        // twin during the purge — destination data loss in the safest op.
        // The listing may only confirm that an entry exists. "Missing" is
        // always asked for by name.
        DirListing::Entry se;
        DWORD sa = source.Find(src, se) ? se.attr
                                        : GetFileAttributesW(Ext(src).c_str());
        if (sa == INVALID_FILE_ATTRIBUTES) {
            if (IsAbsent(src)) out.push_back(dst); // not in the source at all
            continue;
        }
        // A SOURCE-side reparse point is neither copied nor traversed. The copy
        // phase skips source links entirely (ScanTree/WalkStream `continue` on
        // them), so descending here would compare the destination against the
        // LINK TARGET's contents and purge everything that isn't in it —
        // destination data loss driven by a link the copy never followed. For
        // the same reason an entry of another type is no extra: nothing would
        // take its place.
        if (sa & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        bool srcIsDir = (sa & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (srcIsDir != dstIsDir) {
            // Type mismatch: the copy phase can only recreate it if the old
            // entry is gone first.
            out.push_back(dst);
            continue;
        }
        if (dstIsDir && !dstIsLink) FindExtras(src, dst, out, prog, depth + 1);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

} // namespace

std::vector<std::wstring> ScanExtras(const std::vector<RoboJob>& jobs,
                                     ScanProgress* prog) {
    std::vector<std::wstring> extras;
    for (const RoboJob& job : jobs) {
        if (prog && prog->cancel.load(std::memory_order_relaxed)) break;
        if (!job.files.empty()) continue; // loose files: plain copy, no purge
        if (!IsDirectory(job.dstDir)) {
            // A file where the selected folder belongs: the mirror replaces it.
            if (Exists(job.dstDir) && IsDirectory(job.srcDir))
                extras.push_back(job.dstDir);
            continue;
        }
        FindExtras(job.srcDir, job.dstDir, extras, prog);
    }
    return extras;
}

SkipInfo SkippedFor(const ScanResult& s, Conflict policy) {
    SkipInfo k;
    for (const auto& b : BucketsOf(s)) {
        if (PolicyCopies(policy, b.fc)) continue;
        if (b.fc == FileClass::Same) {
            // Identical files are skipped under every policy — reported as
            // their own line ("already up to date"), not as a policy skip.
            k.identicalFiles = b.files;
            k.identicalBytes = b.bytes;
        } else {
            k.policyFiles += b.files;
            k.policyBytes += b.bytes;
        }
    }
    return k;
}

// ---- directory exclusions (Unreal preset) --------------------------------

void SetExcludedDirs(const std::vector<std::wstring>& names) {
    g_excludedDirs.clear();
    for (const auto& n : names) g_excludedDirs.insert(LowerCopy(n));
}

void SetCollectClasses(bool on) { g_collectClasses = on; }

void SetCarriedClasses(std::unordered_map<std::wstring, FileClass>&& m) {
    // Memory cap: a huge tree's verdict map is discarded rather than pinned —
    // the engine then re-classifies streamed, exactly as before the carry.
    if (m.size() > kMaxCarriedClasses) m.clear();
    g_carriedClasses = std::move(m);
}

bool AnyCarriedClasses() { return !g_carriedClasses.empty(); }

bool LookupCarriedClass(const std::wstring& dst, FileClass& fc) {
    auto it = g_carriedClasses.find(dst);
    if (it == g_carriedClasses.end()) return false;
    fc = it->second;
    return true;
}

// ---- per-file conflict decisions ------------------------------------------

void SetCollectConflicts(bool on) { g_collectConflicts = on; }

void SetFileDecisions(std::unordered_map<std::wstring, FileDecision>&& m) {
    g_fileDecisions = std::move(m);
}

bool AnyFileDecisions() { return !g_fileDecisions.empty(); }

bool LookupFileDecision(const std::wstring& dst, FileDecision& d) {
    auto it = g_fileDecisions.find(dst);
    if (it == g_fileDecisions.end()) return false;
    d = it->second;
    return true;
}

void AdjustForDecisions(const std::vector<ConflictItem>& items, Conflict policy,
                        unsigned long long& bytes, unsigned long long& files,
                        SkipInfo& skipped, unsigned long long& need) {
    if (g_fileDecisions.empty()) return;
    skipped.byChoice = true;
    for (const ConflictItem& it : items) {
        FileDecision d;
        if (!LookupFileDecision(it.dst, d)) continue;
        const unsigned long long grow =
            (it.size > it.dstSize) ? it.size - it.dstSize : 0;
        const bool policyCopies = PolicyCopies(policy, it.fc);
        const bool userCopies = d.action != FileAction::Skip;
        // Undo what the policy totals assumed for this file...
        if (policyCopies) {
            bytes -= it.size; files -= 1; need -= grow;
        } else {
            skipped.policyFiles -= 1; skipped.policyBytes -= it.size;
        }
        // ...and apply the user's pick instead.
        if (userCopies) {
            bytes += it.size; files += 1;
            need += (d.action == FileAction::Rename) ? it.size : grow;
        } else {
            skipped.policyFiles += 1; skipped.policyBytes += it.size;
        }
    }
}

bool IsImageFile(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    size_t slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash))
        return false;
    static const std::unordered_set<std::wstring> kExt = {
        L"jpg", L"jpeg", L"jpe", L"jfif", L"png", L"gif", L"bmp", L"dib",
        L"tif", L"tiff", L"webp", L"heic", L"heif", L"avif", L"jxl", L"ico",
        L"psd", L"tga", L"exr", L"hdr",
        // camera RAW
        L"dng", L"cr2", L"cr3", L"crw", L"nef", L"nrw", L"arw", L"srf", L"sr2",
        L"orf", L"rw2", L"raf", L"pef", L"srw", L"x3f", L"3fr", L"erf", L"kdc",
        L"mrw", L"raw", L"rwl", L"iiq"};
    return kExt.count(LowerCopy(path.substr(dot + 1))) > 0;
}

std::wstring NumberedName(const std::wstring& name, int n) {
    std::wstring stem = name, ext;
    size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot != 0) {
        stem = name.substr(0, dot);
        ext = name.substr(dot);
    }
    return stem + L" (" + std::to_wstring(n) + L")" + ext;
}

RenamePlanner::RenamePlanner(const std::vector<RoboJob>& jobs) {
    // Loose-file jobs: exactly these names arrive in dstDir. (Whole-tree
    // jobs are covered by checking the item's own source folder in Reserve —
    // a tree maps one source folder onto one destination folder.)
    for (const RoboJob& j : jobs) {
        if (j.files.empty()) continue;
        auto& set = incoming_[LowerCopy(StripTrailingSep(j.dstDir))];
        for (size_t i = 0; i < j.files.size(); ++i)
            set.insert(LowerCopy(i < j.dstNames.size() ? j.dstNames[i] : j.files[i]));
    }
}

std::wstring RenamePlanner::Reserve(const ConflictItem& it) {
    std::wstring name = Peek(it);
    taken_.insert(LowerCopy(JoinPath(ParentDir(it.dst), name)));
    return name;
}

std::wstring RenamePlanner::Peek(const ConflictItem& it) const {
    const std::wstring dir = ParentDir(it.dst);
    const std::wstring srcDir = ParentDir(it.src);
    const std::wstring name = BaseName(it.dst);
    const auto inc = incoming_.find(LowerCopy(dir));
    for (int n = 2;; ++n) {
        std::wstring cand = NumberedName(name, n);
        std::wstring full = JoinPath(dir, cand);
        std::wstring key = LowerCopy(full);
        if (taken_.count(key)) continue;
        if (Exists(full)) continue;
        // Conservative: any same-named file in the source folder counts as
        // incoming, selected or not — costs at most a higher number.
        if (Exists(JoinPath(srcDir, cand))) continue;
        if (inc != incoming_.end() && inc->second.count(LowerCopy(cand))) continue;
        return cand;
    }
}

bool IsExcludedDir(const std::wstring& name) {
    return !g_excludedDirs.empty() && g_excludedDirs.count(LowerCopy(name)) > 0;
}

// find-data overload: the walks call this with fd.cFileName for EVERY
// directory entry; without it the wstring parameter forced a heap temporary
// before the empty() early-out could run — an allocation per directory in
// copy, scan and purge, even with no exclusions set (the common case).
bool IsExcludedDir(const wchar_t* name) {
    if (g_excludedDirs.empty()) return false;
    return IsExcludedDir(std::wstring(name));
}

bool AnyExcludedDirs() { return !g_excludedDirs.empty(); }

const std::vector<std::wstring>& UnrealExcludeNames() {
    // The four regenerable folders from the user's own robocopy /XD line.
    static const std::vector<std::wstring> names = {
        L"DerivedDataCache", L"Intermediate", L"Saved", L"Binaries"};
    return names;
}

bool IsUnrealProject(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(Ext(dir + L"\\*.uproject").c_str(),
                               FindExInfoBasic, &fd, FindExSearchNameMatch,
                               nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { found = true; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

} // namespace angelcopy
