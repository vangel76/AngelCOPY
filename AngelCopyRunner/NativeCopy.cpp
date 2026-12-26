#include "NativeCopy.h"
#include "BatchQueue.h"
#include "../shared/Util.h"

#include <windows.h>
#include <shlwapi.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <deque>
#include <memory>
#include <thread>

namespace angelcopy {

namespace {

// Measured tuning (bench/bench.cpp). Do not change without re-measuring.
constexpr unsigned long long kBigFileBytes = 32ull << 20; // ring threshold
constexpr DWORD  kRingChunk = 8u << 20;                   // 8 MiB
constexpr int    kRingDepth = 8;                          // QD8
constexpr size_t kChunkFiles = 256;  // dir-shard split so flat dirs parallelize
constexpr int    kRetries = 2;       // matches the old /R:2
constexpr DWORD  kRetryWaitMs = 2000; // matches the old /W:2

// 16 measured optimal on NVMe (more collapses on NTFS same-directory create
// contention). ANGELCOPY_THREADS overrides for future measurement (e.g. SMB).
int PoolThreads() {
    wchar_t buf[16];
    DWORD n = GetEnvironmentVariableW(L"ANGELCOPY_THREADS", buf, 16);
    if (n && n < 16) {
        int v = _wtoi(buf);
        if (v >= 1 && v <= 64) return v;
    }
    return 16;
}

// \\?\ lifts MAX_PATH for the actual I/O calls. Paths arrive absolute from
// the shell; UNC needs the \\?\UNC\ form. Canonical: acutil::ExtLongPath.
std::wstring ExtPath(const std::wstring& p) { return acutil::ExtLongPath(p); }

// Create every missing component of `dir` (robocopy creates the full
// destination path; the shell may hand us a target several levels deep).
void CreateDirDeep(const std::wstring& dir) {
    if (GetFileAttributesW(ExtPath(dir).c_str()) != INVALID_FILE_ATTRIBUTES)
        return;
    // Skip the volume root ("C:\") or the \\server\share of a UNC path.
    size_t start;
    if (dir.rfind(L"\\\\", 0) == 0) {
        size_t s1 = dir.find(L'\\', 2);
        size_t s2 = (s1 == std::wstring::npos) ? s1 : dir.find(L'\\', s1 + 1);
        if (s2 == std::wstring::npos) return;
        start = s2 + 1;
    } else {
        start = (dir.size() > 2 && dir[1] == L':') ? 3 : 0;
    }
    for (size_t i = start; i <= dir.size(); ++i) {
        if (i == dir.size() || dir[i] == L'\\') {
            if (i > start) CreateDirectoryW(ExtPath(dir.substr(0, i)).c_str(), nullptr);
        }
    }
}

std::wstring ParentOf(const std::wstring& p) {
    size_t cut = p.find_last_of(L'\\');
    if (cut == std::wstring::npos) return p;
    if (cut == 2 && p[1] == L':') ++cut; // "X:\" — "X:" is not a folder
    return p.substr(0, cut);
}

using acutil::JoinPath;

// Localized OS error text; canonical implementation in shared\Util.h.
std::wstring WinErrText(DWORD err) { return acutil::WinErrText(err); }

// Same language-neutral "(0xNNNNNNNN)" marker robocopy lines carried, so the
// report box looks familiar; the text itself is the OS's own localized string.
void ReportError(const CopySink& sink, const std::wstring& path, DWORD err) {
    if (!sink.onError) return;
    wchar_t code[32];
    swprintf(code, 32, L" (0x%08lX)  ", err);
    sink.onError(path + code + WinErrText(err));
}

bool Cancelled(const CopySink& sink) {
    return sink.cancelled && sink.cancelled();
}

// The engine's per-file decision IS the shared predicate (Robocopy.h) — the
// scan and the engine cannot drift apart when both read one definition.
bool PolicySkips(Conflict policy, FileClass fc) {
    return !PolicyCopies(policy, fc);
}

// Carried scan verdict, or a fresh destination stat on a miss. The carry
// (SetCarriedClasses, Robocopy.h) removes the copy phase's SECOND round of
// destination stats — on a skip-heavy mirror over a slow target those
// re-stats were the entire copy phase. A miss (file appeared or the map was
// discarded over the memory cap) stats for real, so carried verdicts are
// an optimization, never the only truth.
FileClass ClassifyOrCarried(const std::wstring& dst,
                            unsigned long long size, const FILETIME& mtime,
                            DirListing* listing = nullptr) {
    FileClass fc = FileClass::Lonely; // overwritten on a lookup hit (C4701)
    if (AnyCarriedClasses() && LookupCarriedClass(dst, fc))
        return fc;
    unsigned long long dstSize = 0;
    // Carried verdicts present: misses are rare, a listing would not pay.
    return ClassifyFile(AnyCarriedClasses() ? nullptr : listing, dst, size, mtime,
                        dstSize);
}

// One job's part in the shared pool. Jobs run side by side; what must not mix
// is what belongs to each of them: its error and skip count, and the cleanup of
// its source folders after a move.
struct JobRun {
    Operation op = Operation::Copy;
    CopySink sink; // the caller's, plus this job's counting
    std::vector<std::wstring> dirsPost; // source folders, deepest first
    std::wstring link; // a moved junction: only this is removed, if all was copied
    std::atomic<unsigned long long> notCopied{0}; // errors + skips
    // Open batches and big files, plus the producer. Whoever brings it to zero
    // cleans up, so a finished folder is gone while others are still moving.
    std::atomic<int> pending{1};
};

struct Item {
    std::wstring src, dst;
    unsigned long long size = 0;
    // Deferred classification (see WalkStream): the pool worker stats the
    // destination instead of the walk thread, so a skip-heavy re-mirror
    // parallelizes its stats instead of serializing them on the walk.
    FILETIME mtime{};
    bool classify = false;
    // "Keep both" target (compare dialog): the name was free when the user
    // picked it — never overwrite whatever may have appeared there since.
    bool noReplace = false;
    // Picked one by one (not found by a walk): size and date still to be read.
    bool selected = false;
    std::shared_ptr<DirListing> listing; // of the destination folder
    JobRun* job = nullptr;
};

// The per-file skip decision. A conflict the user decided in the compare
// dialog follows that pick (and a Rename retargets `it`); everything else
// follows the policy — the shared predicate, as before.
bool DecideSkip(Item& it, FileClass fc, Conflict policy) {
    if (AnyFileDecisions() &&
        (fc == FileClass::DiffNewer || fc == FileClass::DiffOlder)) {
        FileDecision d;
        if (LookupFileDecision(it.dst, d)) {
            switch (d.action) {
            case FileAction::Skip:      return true;
            case FileAction::Overwrite: return false;
            case FileAction::Rename:
                it.dst = JoinPath(ParentOf(it.dst), d.newName);
                it.noReplace = true;
                return false;
            }
        }
    }
    return PolicySkips(policy, fc);
}

// Streaming walker->pool queue; see BatchQueue.h for why it streams.
using ChunkQueue = BatchQueue<Item>;

// Big files wait here until the pool is done (the ring wants the bandwidth to
// itself). Filled by the walk and by workers that find a selected file is big.
struct BigFiles {
    std::mutex m;
    std::vector<Item> items;
    void Add(Item&& it) {
        it.job->pending.fetch_add(1);
        std::lock_guard<std::mutex> l(m);
        items.push_back(std::move(it));
    }
};

// False for a link (junction, symlink) and for the root of a drive or share.
bool HasOrdinaryDirAttributes(const std::wstring& dir) {
    if (PathIsRootW(dir.c_str())) return false;
    DWORD a = GetFileAttributesW(ExtPath(dir).c_str());
    return a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}

// Streaming walk mirroring ScanTree exactly (reparse points skipped — the old
// /XJ — so outcomes match the scan's totals). Creates destination dirs on the
// way down (CreateDirectoryEx copies the source dir's attributes), reports
// skips immediately (the green bar advances during the walk), collects big
// files for the ring, and enqueues small files in per-directory chunks. A
// chunk is flushed before recursing into a subdirectory and at 256 files, so
// copying starts as soon as the first directory is read.
void WalkStream(const std::wstring& srcDir, const std::wstring& dstDir,
                Conflict policy, JobRun& job, ChunkQueue& queue, BigFiles& bigs,
                int depth = 0) {
    const CopySink& sink = job.sink;
    if (Cancelled(sink)) return;
    if (depth >= kMaxTreeDepth) {
        ReportError(sink, srcDir, ERROR_STACK_OVERFLOW);
        return;
    }
    // `dstFresh`: this call CREATED the destination directory, so nothing can
    // exist inside it — every file below is Lonely by construction and the
    // per-file ClassifyFile destination stat (one round-trip per file; the
    // dominant cost on a slow USB/network target) is skipped.
    bool dstFresh = true;
    // Retried like a file (/R:2 /W:2): an SMB target transiently answered
    // ERROR_PATH_NOT_FOUND for directories that DID exist (seen live, Sep 2026,
    // a run of ~30 sibling dirs on \\mp-fileserver) — without the retry each
    // one dropped its whole subtree from the transfer. A directory that is
    // there after all is taken as existing, never reported.
    const std::wstring xsDir = ExtPath(srcDir), xdDir = ExtPath(dstDir);
    // CreateDirectoryEx clones its template. For a selected junction that made
    // the destination a link back to the original instead of a folder, and a
    // drive root would pass on its hidden + system attributes.
    const bool plainDir = depth == 0 && !HasOrdinaryDirAttributes(srcDir);
    for (int attempt = 0;; ++attempt) {
        if (!plainDir &&
            CreateDirectoryExW(xsDir.c_str(), xdDir.c_str(), nullptr)) break;
        DWORD err = plainDir ? ERROR_SUCCESS : GetLastError();
        if (err != ERROR_ALREADY_EXISTS) {
            if (CreateDirectoryW(xdDir.c_str(), nullptr))
                break; // created via the plain fallback: still fresh
            err = GetLastError();
        }
        DWORD a = GetFileAttributesW(xdDir.c_str());
        if (a != INVALID_FILE_ATTRIBUTES) {
            if (a & FILE_ATTRIBUTE_DIRECTORY) { dstFresh = false; break; }
            // A FILE has the folder's name. Waiting changes nothing, and every
            // file below would fail one by one.
            ReportError(sink, dstDir, err);
            return;
        }
        if (err == ERROR_ALREADY_EXISTS) { dstFresh = false; break; }
        if (attempt >= kRetries || Cancelled(sink)) {
            ReportError(sink, dstDir, err);
            return; // nothing below can succeed
        }
        Sleep(kRetryWaitMs);
    }

    std::shared_ptr<DirListing> listing;
    std::vector<Item> run;
    auto flush = [&] {
        if (!run.empty()) {
            // Batches leave before the folder is read to its end, so the
            // listing is told a full batch at least; a much larger destination
            // folder falls back to single queries.
            if (!dstFresh) {
                if (!listing)
                    listing = std::make_shared<DirListing>(dstDir, run.size());
                for (Item& it : run) it.listing = listing;
            }
            job.pending.fetch_add(1);
            queue.Push(std::move(run));
        }
        run = std::vector<Item>();
    };

    WIN32_FIND_DATAW fd;
    // \\?\-prefixed: the copy I/O uses ExtPath, so the walk must too, or a
    // source subtree past MAX_PATH is silently skipped and a short copy is
    // reported as complete. Matches ScanTree in Robocopy.cpp exactly.
    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD listErr = ERROR_SUCCESS;
    for (int attempt = 0;; ++attempt) {
        h = FindFirstFileExW(ExtPath(srcDir + L"\\*").c_str(), FindExInfoBasic,
                             &fd, FindExSearchNameMatch, nullptr, 0);
        if (h != INVALID_HANDLE_VALUE) break;
        listErr = GetLastError();
        if (listErr == ERROR_FILE_NOT_FOUND || // an empty drive root
            listErr == ERROR_ACCESS_DENIED || attempt >= kRetries ||
            Cancelled(sink))
            break;
        Sleep(kRetryWaitMs);
    }
    // A folder that cannot be listed (completely) is a failure like any file:
    // unreported, the copy looked complete, a mirror went on to its purge and
    // a move to its cleanup.
    if (h == INVALID_HANDLE_VALUE && listErr != ERROR_FILE_NOT_FOUND &&
        !Cancelled(sink))
        ReportError(sink, srcDir, listErr);
    if (h != INVALID_HANDLE_VALUE) {
        listErr = ERROR_NO_MORE_FILES;
        do {
            if (Cancelled(sink)) break;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
                continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                IsExcludedDir(fd.cFileName))
                continue; // /XD: excluded folder — must match ScanTree exactly
            if (depth == 0 && SkipsAtRoot(srcDir, fd.cFileName)) continue;

            std::wstring src = JoinPath(srcDir, fd.cFileName);
            std::wstring dst = JoinPath(dstDir, fd.cFileName);

            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                flush(); // keep chunks single-directory
                WalkStream(src, dst, policy, job, queue, bigs, depth + 1);
            } else {
                unsigned long long size =
                    ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                Item it{std::move(src), std::move(dst), size};
                it.job = &job;
                if (size >= kBigFileBytes) {
                    // Big files are rare: classify inline (they must be routed
                    // to the ring here, a worker can't do that).
                    FileClass fc = dstFresh
                                       ? FileClass::Lonely
                                       : ClassifyOrCarried(it.dst, size,
                                                           fd.ftLastWriteTime);
                    if (DecideSkip(it, fc, policy)) {
                        if (sink.onSkip) sink.onSkip(it.src, it.size);
                    } else {
                        bigs.Add(std::move(it));
                    }
                } else {
                    // Freshly created dir -> Lonely by construction, no dest
                    // stat anywhere. Otherwise classification is DEFERRED to
                    // the pool worker: the dest stat is one round-trip per
                    // file, and on a skip-heavy re-mirror those stats ARE the
                    // runtime — serial on the walk thread they idled all 16
                    // workers (measured: the whole transfer ran at one
                    // thread's stat rate).
                    if (!dstFresh) {
                        it.mtime = fd.ftLastWriteTime;
                        it.classify = true;
                    }
                    run.push_back(std::move(it));
                    if (run.size() >= kChunkFiles) flush();
                }
            }
        } while (FindNextFileW(h, &fd) || (listErr = GetLastError(), false));
        FindClose(h);
        if (listErr != ERROR_NO_MORE_FILES) ReportError(sink, srcDir, listErr);
    }
    flush();
    job.dirsPost.push_back(srcDir);
}

// ---- per-file copy (CopyFileEx) -------------------------------------------

struct ProgressCtx {
    const CopySink* sink;
    unsigned long long size;         // named streams count on top: not our total
    unsigned long long reported = 0; // survives retries: never double-count
};

DWORD CALLBACK CopyProgress(LARGE_INTEGER /*total*/, LARGE_INTEGER transferred,
                            LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD,
                            HANDLE, HANDLE, LPVOID param) {
    ProgressCtx* c = (ProgressCtx*)param;
    unsigned long long t =
        std::min<unsigned long long>(transferred.QuadPart, c->size);
    if (t > c->reported) {
        if (c->sink->onBytes) c->sink->onBytes(t - c->reported);
        c->reported = t;
    }
    return Cancelled(*c->sink) ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}

// One file via CopyFileEx: kernel fast-path locally, server-side copy on SMB;
// copies data + attributes + last-write time (the old /COPY:DAT). Retries a
// locked file kRetries times; clears a read-only destination once (robocopy
// overwrites those too). Returns false on failure or cancel.
bool CopyOneFile(const Item& it, const CopySink& sink) {
    ProgressCtx ctx{&sink, it.size};
    bool clearedRo = false;
    // Prefix once: 16 workers rebuilding these on every retry iteration was
    // pure allocator churn on the hottest path.
    const std::wstring xs = ExtPath(it.src), xd = ExtPath(it.dst);
    for (int attempt = 0;; ++attempt) {
        BOOL cancelFlag = FALSE;
        if (CopyFileExW(xs.c_str(), xd.c_str(), CopyProgress, &ctx, &cancelFlag,
                        it.noReplace ? COPY_FILE_FAIL_IF_EXISTS : 0)) {
            if (ctx.reported < it.size && sink.onBytes)
                sink.onBytes(it.size - ctx.reported); // tiny files see no callback delta
            return true;
        }
        DWORD err = GetLastError();
        if (err == ERROR_REQUEST_ABORTED) return false; // cancel: partial dst removed
        if (err == ERROR_FILE_EXISTS) { // keep-both target taken: retrying can't help
            ReportError(sink, it.dst, err);
            return false;
        }
        if (err == ERROR_ACCESS_DENIED && !clearedRo) {
            DWORD a = GetFileAttributesW(xd.c_str());
            if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
                // A folder has the file's name: retrying can't help.
                ReportError(sink, it.dst, ERROR_ALREADY_EXISTS);
                return false;
            }
            if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY)) {
                SetFileAttributesW(xd.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
                clearedRo = true;
                continue; // not a counted attempt
            }
        }
        if (attempt >= kRetries || Cancelled(sink)) {
            ReportError(sink, it.src, err);
            return false;
        }
        Sleep(kRetryWaitMs);
    }
}

bool DeleteSourceFile(const std::wstring& src) {
    const std::wstring xs = ExtPath(src);
    if (DeleteFileW(xs.c_str())) return true;
    DWORD a = GetFileAttributesW(xs.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY)) {
        SetFileAttributesW(xs.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
        return DeleteFileW(xs.c_str()) != 0;
    }
    return false;
}

// Remove an emptied source folder after a move. Fails harmlessly while skipped
// or failed files are still in it. RemoveDirectory refuses read-only folders
// (photo imports and unpacked archives are full of them); the attribute is put
// back if the folder stays.
void RemoveSourceDir(const std::wstring& dir) {
    const std::wstring x = ExtPath(dir);
    if (RemoveDirectoryW(x.c_str()) || GetLastError() != ERROR_ACCESS_DENIED)
        return;
    const DWORD a = GetFileAttributesW(x.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_READONLY)) return;
    SetFileAttributesW(x.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
    if (!RemoveDirectoryW(x.c_str())) SetFileAttributesW(x.c_str(), a);
}

// ---- big files: unbuffered overlapped ring --------------------------------

// qd buffers cycle read -> write-at-same-offset -> next read over an IOCP.
// Measured 3200 MB/s vs robocopy's 2430 on one cold 8 GiB file. Unbuffered on
// both sides: an 8 GiB stream through the page cache evicts everything else
// and the flush still gates completion. Returns 0, or a Win32 error
// (ERROR_REQUEST_ABORTED for cancel); partial destinations are deleted.
DWORD RingCopyFile(const Item& it, const CopySink& sink) {
    HANDLE hs = CreateFileW(ExtPath(it.src).c_str(), GENERIC_READ, FILE_SHARE_READ,
                            nullptr, OPEN_EXISTING,
                            FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED, nullptr);
    if (hs == INVALID_HANDLE_VALUE) return GetLastError();

    LARGE_INTEGER sz{};
    GetFileSizeEx(hs, &sz);
    const unsigned long long fileSize = (unsigned long long)sz.QuadPart;
    const unsigned long long alignedEnd = (fileSize + 4095) & ~4095ull;
    FILETIME tCreate{}, tAccess{}, tWrite{};
    GetFileTime(hs, &tCreate, &tAccess, &tWrite);

    HANDLE hd = CreateFileW(ExtPath(it.dst).c_str(), GENERIC_WRITE, 0, nullptr,
                            it.noReplace ? CREATE_NEW : CREATE_ALWAYS,
                            FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED, nullptr);
    if (hd == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        CloseHandle(hs);
        return e;
    }

    FILE_END_OF_FILE_INFO eof;
    eof.EndOfFile.QuadPart = (LONGLONG)alignedEnd; // preallocate
    SetFileInformationByHandle(hd, FileEndOfFileInfo, &eof, sizeof(eof));

    HANDLE iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
    DWORD fail = 0;
    if (!iocp || !CreateIoCompletionPort(hs, iocp, 1, 0) ||
        !CreateIoCompletionPort(hd, iocp, 2, 0))
        fail = GetLastError();

    struct Op {
        OVERLAPPED ov;
        unsigned char* buf;
        unsigned long long off;
        DWORD len;
    };
    // Ring buffers are reused across files: big files run strictly serially
    // (the bigs loop), and a batch of just-over-32-MiB files
    // paid an 8 x 8 MiB VirtualAlloc + zeroing per file for nothing. The
    // buffers live until process exit (the runner is short-lived). Geometry
    // (QD8 x 8 MiB) unchanged — this is allocation strategy, not tuning.
    static unsigned char* ringBufs[kRingDepth]{};
    Op ops[kRingDepth]{};
    for (int i = 0; i < kRingDepth; ++i) {
        if (!ringBufs[i])
            ringBufs[i] = (unsigned char*)VirtualAlloc(nullptr, kRingChunk,
                                                       MEM_COMMIT | MEM_RESERVE,
                                                       PAGE_READWRITE);
        ops[i].buf = ringBufs[i];
        if (!ops[i].buf) fail = ERROR_NOT_ENOUGH_MEMORY;
    }

    unsigned long long nextOff = 0;
    int inFlight = 0;
    bool aborted = false;

    auto issueRead = [&](Op& o) -> bool {
        if (fail || aborted || nextOff >= alignedEnd) return false;
        o.off = nextOff;
        o.len = (DWORD)std::min<unsigned long long>(kRingChunk, alignedEnd - nextOff);
        nextOff += o.len;
        memset(&o.ov, 0, sizeof(o.ov));
        o.ov.Offset = (DWORD)(o.off & 0xFFFFFFFFull);
        o.ov.OffsetHigh = (DWORD)(o.off >> 32);
        if (!ReadFile(hs, o.buf, o.len, nullptr, &o.ov) &&
            GetLastError() != ERROR_IO_PENDING) {
            fail = GetLastError();
            return false;
        }
        return true;
    };

    if (!fail)
        for (auto& o : ops)
            if (issueRead(o)) ++inFlight;

    while (inFlight > 0) {
        DWORD bytes = 0;
        ULONG_PTR key = 0;
        OVERLAPPED* pov = nullptr;
        BOOL ok = GetQueuedCompletionStatus(iocp, &bytes, &key, &pov, INFINITE);
        if (!pov) { fail = GetLastError(); break; } // port failure: bail out
        Op& o = *(Op*)pov; // OVERLAPPED is the first member

        if (!aborted && Cancelled(sink)) {
            aborted = true;
            CancelIoEx(hs, nullptr);
            CancelIoEx(hd, nullptr);
        }
        if (!ok) { // this op failed (or was cancelled): stop issuing new work
            if (!aborted && !fail) fail = GetLastError();
            --inFlight;
            continue;
        }
        if (aborted || fail) { --inFlight; continue; }

        if (key == 1) { // read done -> write the same offset, sector-rounded
            DWORD wlen = (bytes + 4095) & ~4095u;
            memset(&o.ov, 0, sizeof(o.ov));
            o.ov.Offset = (DWORD)(o.off & 0xFFFFFFFFull);
            o.ov.OffsetHigh = (DWORD)(o.off >> 32);
            if (!WriteFile(hd, o.buf, wlen, nullptr, &o.ov) &&
                GetLastError() != ERROR_IO_PENDING) {
                fail = GetLastError();
                --inFlight;
            }
        } else {        // write done -> report real bytes, reuse the buffer
            unsigned long long real =
                std::min<unsigned long long>(bytes, fileSize - o.off);
            if (sink.onBytes && real) sink.onBytes(real);
            if (!issueRead(o)) --inFlight;
        }
    }

    CloseHandle(iocp);
    CloseHandle(hs);
    CloseHandle(hd);
    // ringBufs stay allocated for the next big file (see above).

    const std::wstring xd = ExtPath(it.dst);
    if (aborted || fail) {
        DeleteFileW(xd.c_str()); // no partial leftovers
        return aborted ? ERROR_REQUEST_ABORTED : fail;
    }

    // Trim the sector-rounded tail, stamp times (/COPY:T) and attributes
    // (/COPY:A) so the result matches what CopyFileEx would have produced.
    HANDLE ht = CreateFileW(xd.c_str(), GENERIC_WRITE, 0, nullptr,
                            OPEN_EXISTING, 0, nullptr);
    if (ht == INVALID_HANDLE_VALUE) return GetLastError();
    LARGE_INTEGER p;
    p.QuadPart = (LONGLONG)fileSize;
    SetFilePointerEx(ht, p, nullptr, FILE_BEGIN);
    SetEndOfFile(ht);
    SetFileTime(ht, &tCreate, &tAccess, &tWrite);
    CloseHandle(ht);
    DWORD a = GetFileAttributesW(ExtPath(it.src).c_str());
    if (a != INVALID_FILE_ATTRIBUTES) SetFileAttributesW(xd.c_str(), a);
    return 0;
}

// The ring is a LOCAL-disk tool. Measured on \\mp-fileserver (July 2026,
// 2 GiB): share→share via CopyFileExW ~0.2 s — SMB server-side copy offload,
// the data never crosses the wire — vs the ring's 6–7 s (every byte over the
// wire twice, ~30x slower). share→local: unbuffered ring reads bypass the
// redirector's read-ahead, 4.9–5.1 s vs 2.0–2.7 s buffered (~2x slower).
// local→share the ring won by ~6% — not worth a third code path. Rule: the
// ring runs only when BOTH ends are local; any remote end goes to CopyFileEx.
bool IsRemotePath(const std::wstring& p) {
    if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') return true; // UNC
    if (p.size() >= 2 && p[1] == L':') {
        wchar_t letter = (wchar_t)towupper(p[0]);
        if (letter < L'A' || letter > L'Z') return false;
        // Per-letter cache queried from every copy-pool thread; atomic (relaxed)
        // because the writes are idempotent but a plain int would be a data race.
        static std::atomic<int> cache[26]; // 0 unknown, 1 local, 2 remote
        std::atomic<int>& slot = cache[letter - L'A'];
        int v = slot.load(std::memory_order_relaxed);
        if (v == 0) {
            wchar_t root[4] = {letter, L':', L'\\', 0};
            v = (GetDriveTypeW(root) == DRIVE_REMOTE) ? 2 : 1;
            slot.store(v, std::memory_order_relaxed);
        }
        return v == 2;
    }
    return false;
}

// True unless the file provably has nothing but its main stream. A lookup that
// fails says nothing, and the ring would drop what it did not see.
bool MayHaveNamedStreams(const std::wstring& path) {
    WIN32_FIND_STREAM_DATA sd;
    HANDLE h = FindFirstStreamW(ExtPath(path).c_str(), FindStreamInfoStandard, &sd, 0);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError(); // no streams, or a file system without
        return e != ERROR_HANDLE_EOF && e != ERROR_INVALID_PARAMETER;
    }
    bool named = false;
    for (;;) {
        if (wcscmp(sd.cStreamName, L"::$DATA") != 0) { named = true; break; }
        if (!FindNextStreamW(h, &sd)) {
            named = GetLastError() != ERROR_HANDLE_EOF;
            break;
        }
    }
    FindClose(h);
    return named;
}

// Big file with ring, falling back to CopyFileEx when the unbuffered open is
// refused (some filters/shares dislike FILE_FLAG_NO_BUFFERING).
bool CopyOneBig(const Item& it, const CopySink& sink) {
    if (IsRemotePath(it.src) || IsRemotePath(it.dst))
        return CopyOneFile(it, sink); // see IsRemotePath: measured, not a guess
    // The ring copies the main stream only; CopyFileEx carries them all, as it
    // does for every small file.
    if (MayHaveNamedStreams(it.src)) return CopyOneFile(it, sink);
    DWORD e = RingCopyFile(it, sink);
    if (e == 0) return true;
    if (e == ERROR_REQUEST_ABORTED) return false;
    return CopyOneFile(it, sink);
}

// ---- move -----------------------------------------------------------------

// Same-volume: a rename, ~free. Cross-volume: ERROR_NOT_SAME_DEVICE — copy
// then delete the source. The filesystem answers; no path heuristics.
bool MoveOneFile(const Item& it, const CopySink& sink) {
    const std::wstring xs = ExtPath(it.src), xd = ExtPath(it.dst);
    for (int pass = 0; pass < 2; ++pass) {
        if (MoveFileExW(xs.c_str(), xd.c_str(),
                        it.noReplace ? 0 : MOVEFILE_REPLACE_EXISTING)) {
            if (sink.onBytes && it.size) sink.onBytes(it.size);
            return true;
        }
        DWORD err = GetLastError();
        if (err == ERROR_NOT_SAME_DEVICE) break;
        if (err == ERROR_ACCESS_DENIED && pass == 0) {
            // read-only destination blocks the replace; clear it once
            DWORD a = GetFileAttributesW(xd.c_str());
            if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY) &&
                !(a & FILE_ATTRIBUTE_DIRECTORY)) {
                SetFileAttributesW(xd.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
                continue;
            }
        }
        break; // odd rename failure: the copy path gets its chance below
    }
    bool ok = (it.size >= kBigFileBytes) ? CopyOneBig(it, sink)
                                         : CopyOneFile(it, sink);
    if (!ok) return false;
    if (!DeleteSourceFile(it.src)) {
        ReportError(sink, it.src, GetLastError());
        return false; // moved data but the source remains: surface it
    }
    return true;
}

// Whole-tree move fast path: destination absent and the rename sticks — the
// entire tree moves in one metadata operation. Afterwards the moved tree is
// walked (cheap) so the progress totals still add up.
bool TryRenameTree(const RoboJob& job, const CopySink& sink) {
    // Same guard as TryQuickRenameMove: a whole-tree rename cannot honor
    // active directory exclusions — it would move the excluded caches along.
    if (AnyExcludedDirs()) return false;
    if (GetFileAttributesW(ExtPath(job.dstDir).c_str()) != INVALID_FILE_ATTRIBUTES)
        return false;
    if (!MoveFileExW(ExtPath(job.srcDir).c_str(), ExtPath(job.dstDir).c_str(), 0))
        return false;

    struct Reporter {
        const CopySink& sink;
        void Walk(const std::wstring& dir, int depth = 0) {
            if (depth >= kMaxTreeDepth) return; // totals only; safe to stop
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileExW(ExtPath(dir + L"\\*").c_str(),
                                        FindExInfoBasic, &fd,
                                        FindExSearchNameMatch, nullptr, 0);
            if (h == INVALID_HANDLE_VALUE) return;
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
                    continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                std::wstring p = dir + L"\\" + fd.cFileName;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    Walk(p, depth + 1);
                } else {
                    unsigned long long size =
                        ((unsigned long long)fd.nFileSizeHigh << 32) |
                        fd.nFileSizeLow;
                    if (sink.onBytes && size) sink.onBytes(size);
                    if (sink.onFileDone) sink.onFileDone(p, size);
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    } rep{sink};
    rep.Walk(job.dstDir);
    return true;
}

// ---- plan execution -------------------------------------------------------

// One work item, routed to the right primitive. Returns false on failure or
// cancel (the caller distinguishes via Cancelled()).
bool ProcessItem(const Item& it, Operation op, const CopySink& sink) {
    if (sink.onFileStart) sink.onFileStart(it.src);
    bool ok;
    if (op == Operation::Move)
        ok = MoveOneFile(it, sink);
    else if (it.size >= kBigFileBytes)
        ok = CopyOneBig(it, sink);
    else
        ok = CopyOneFile(it, sink);
    if (ok && sink.onFileDone) sink.onFileDone(it.src, it.size);
    return ok;
}

// One batch, one big file or the producer is through with this job.
void FinishPart(JobRun& job) {
    if (job.pending.fetch_sub(1) != 1 || Cancelled(job.sink)) return;
    if (!job.link.empty()) {
        if (job.notCopied == 0) RemoveSourceDir(job.link);
    } else if (job.op == Operation::Move) {
        // Fails harmlessly wherever skipped/failed files remain — robocopy
        // leaves those directories behind too.
        for (const auto& d : job.dirsPost) RemoveSourceDir(d);
    }
}

// Decide on one small or selected item and copy or move it.
void RunItem(Item& it, Conflict policy, BigFiles& bigs, std::atomic<bool>& anyError,
             std::atomic<bool>& anyCopied) {
    const CopySink& sink = it.job->sink;
    if (it.selected) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        // ExtPath is required here: ScanJobs stats the same file via Ext(), so
        // a bare query would drop a >MAX_PATH file the scan already counted.
        if (!GetFileAttributesExW(ExtPath(it.src).c_str(), GetFileExInfoStandard, &fa)) {
            // Selected, but gone or unreadable by now: say so.
            ReportError(sink, it.src, GetLastError());
            return;
        }
        it.size = ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        it.mtime = fa.ftLastWriteTime;
    }
    if (it.classify) {
        // Deferred dest stat (see WalkStream): decide skip-vs-copy here so 16
        // workers share the stat cost instead of the walk thread alone.
        // Carried scan verdicts skip the stat entirely.
        FileClass fc = ClassifyOrCarried(it.dst, it.size, it.mtime,
                                         it.listing.get());
        if (DecideSkip(it, fc, policy)) {
            if (sink.onSkip) sink.onSkip(it.src, it.size);
            return;
        }
    }
    if (it.selected && it.size >= kBigFileBytes) {
        bigs.Add(std::move(it));
        return;
    }
    if (ProcessItem(it, it.job->op, sink)) anyCopied = true;
    else if (!Cancelled(sink)) anyError = true;
}

// Run `count` jobs side by side: one producer (this thread), one pool.
//
// A pool per job made 300 selected folders 3.4 times as slow as one folder
// holding them: 300 times starting and joining 16 threads, and the last file of
// each folder held up the next one.
void RunTogether(Operation op, const RoboJob* jobs, size_t count, Conflict policy,
                 const CopySink& userSink, std::atomic<bool>& anyError,
                 std::atomic<bool>& anyCopied) {
    // Files only: no more threads than batches. A folder's size is unknown.
    size_t batches = 0;
    for (size_t i = 0; i < count; ++i)
        batches += jobs[i].files.empty() ? 64
                                         : (jobs[i].files.size() - 1) / kChunkFiles + 1;
    const size_t threads = std::min<size_t>((size_t)PoolThreads(), batches);

    std::deque<JobRun> runs; // stable addresses: the queued items point into it
    BigFiles bigs;
    ChunkQueue queue;
    std::vector<std::thread> pool;
    for (size_t t = 0; t < threads; ++t)
        pool.emplace_back([&] {
            std::vector<Item> chunk;
            while (queue.Pop(chunk)) {
                JobRun& job = *chunk.front().job; // batches are never mixed
                for (Item& it : chunk) {
                    if (Cancelled(userSink)) return;
                    RunItem(it, policy, bigs, anyError, anyCopied);
                }
                FinishPart(job);
            }
        });

    std::wstring parentMade;
    for (size_t i = 0; i < count && !Cancelled(userSink); ++i) {
        const RoboJob& job = jobs[i];
        JobRun& run = runs.emplace_back();
        run.op = op;
        run.sink = userSink;
        // Whatever gets reported as an error also makes the run a failure.
        // Counting the two separately let a folder that could not be created
        // end as success.
        run.sink.onError = [&run, &userSink, &anyError](const std::wstring& m) {
            anyError = true;
            ++run.notCopied;
            if (userSink.onError) userSink.onError(m);
        };
        run.sink.onSkip = [&run, &userSink](const std::wstring& p,
                                            unsigned long long size) {
            ++run.notCopied;
            if (userSink.onSkip) userSink.onSkip(p, size);
        };

        if (job.files.empty()) {
            // The destination's parents may not exist yet (robocopy created
            // the full path; so must we). Only the parents — TryRenameTree
            // needs dstDir itself absent for the rename fast path.
            std::wstring parent = ParentOf(job.dstDir);
            if (parent != parentMade) {
                CreateDirDeep(parent);
                parentMade = std::move(parent);
            }
            // Whole-tree job. A move whose destination doesn't exist yet may
            // collapse into a single rename (same volume only — the
            // filesystem decides).
            if (op == Operation::Move && TryRenameTree(job, run.sink)) {
                anyCopied = true;
                continue;
            }
            // Moving a selected junction to another drive (or into an existing
            // folder): the files belong to the folder it points at. Copy them
            // and remove the link itself afterwards, never the files.
            if (op == Operation::Move) {
                const DWORD a = GetFileAttributesW(ExtPath(job.srcDir).c_str());
                // Unknown is not "ordinary folder": moving the contents of what
                // turns out to be a junction would empty the folder it points at.
                if (a == INVALID_FILE_ATTRIBUTES) {
                    ReportError(run.sink, job.srcDir, GetLastError());
                    FinishPart(run);
                    continue;
                }
                if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
                    run.op = Operation::Copy;
                    run.link = job.srcDir;
                }
            }
            // Streaming: the pool copies the first directory while the walk is
            // still reading the rest of the tree.
            WalkStream(job.srcDir, job.dstDir, policy, run, queue, bigs);
        } else {
            // Loose files into dstDir (which may not exist yet).
            CreateDirDeep(job.dstDir);
            auto listing = std::make_shared<DirListing>(job.dstDir, job.files.size());
            std::vector<Item> chunk;
            for (size_t f = 0; f < job.files.size(); ++f) {
                Item it{JoinPath(job.srcDir, job.files[f]),
                        // dstNames[f] renames a same-folder copy ("x - Kopie");
                        // absent => keep the source name.
                        JoinPath(job.dstDir, f < job.dstNames.size() ? job.dstNames[f]
                                                                     : job.files[f])};
                it.selected = it.classify = true;
                it.listing = listing;
                it.job = &run;
                chunk.push_back(std::move(it));
                if (chunk.size() >= kChunkFiles || f + 1 == job.files.size()) {
                    run.pending.fetch_add(1);
                    queue.Push(std::move(chunk));
                    chunk = std::vector<Item>();
                }
            }
        }
        FinishPart(run);
    }
    queue.Close();
    for (auto& t : pool) t.join();

    for (const Item& it : bigs.items) {
        if (Cancelled(userSink)) break;
        if (ProcessItem(it, it.job->op, it.job->sink)) anyCopied = true;
        else if (!Cancelled(userSink)) anyError = true;
        FinishPart(*it.job);
    }
}

// Does one job read what another one writes or moves away? Then the order of
// the selection matters and they must run one after the other.
bool JobsInteract(Operation op, const std::vector<RoboJob>& jobs) {
    using acutil::LowerCopy;
    if (jobs.size() < 2) return false;
    std::unordered_map<std::wstring, size_t> written, moved; // path -> job
    for (size_t i = 0; i < jobs.size(); ++i) {
        const RoboJob& j = jobs[i];
        if (j.files.empty()) {
            written.emplace(LowerCopy(j.dstDir), i);
            if (op == Operation::Move) moved.emplace(LowerCopy(j.srcDir), i);
        }
        for (size_t f = 0; f < j.files.size(); ++f)
            written.emplace(LowerCopy(JoinPath(j.dstDir, f < j.dstNames.size()
                                                            ? j.dstNames[f]
                                                            : j.files[f])), i);
    }
    auto hit = [&](std::wstring p, size_t self) { // p itself or a folder above it
        for (p = LowerCopy(p);;) {
            for (const auto* set : {&written, &moved}) {
                auto it = set->find(p);
                if (it != set->end() && it->second != self) return true;
            }
            const size_t cut = p.find_last_of(L'\\');
            if (cut == std::wstring::npos) return false;
            p.resize(cut);
        }
    };
    for (size_t i = 0; i < jobs.size(); ++i) {
        if (jobs[i].files.empty()) { if (hit(jobs[i].srcDir, i)) return true; continue; }
        if (hit(jobs[i].srcDir, i)) return true;
        for (const auto& f : jobs[i].files) {
            auto it = written.find(LowerCopy(JoinPath(jobs[i].srcDir, f)));
            if (it != written.end() && it->second != i) return true;
        }
    }
    return false;
}

} // namespace

int RunNativeJobs(Operation op, const std::vector<RoboJob>& jobs,
                  Conflict policy, const CopySink& sink) {
    std::atomic<bool> anyError{false}, anyCopied{false};
    if (JobsInteract(op, jobs)) {
        for (const RoboJob& j : jobs)
            if (!Cancelled(sink))
                RunTogether(op, &j, 1, policy, sink, anyError, anyCopied);
    } else {
        RunTogether(op, jobs.data(), jobs.size(), policy, sink, anyError, anyCopied);
    }
    return anyError ? 8 : (anyCopied ? 1 : 0);
}

// A junction or symlink: renaming it moves no content. (A cloud folder is a
// reparse point, too, and does carry its content.)
bool IsNameLink(const std::wstring& path) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(ExtPath(path).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    return (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
           IsReparseTagNameSurrogate(fd.dwReserved0);
}

bool TryQuickRenameMove(const RoboJob& job) {
    if (!job.files.empty()) return false; // whole-tree jobs only
    // Exclusions active (Unreal preset): a whole-tree rename would move the
    // excluded cache folders along — silently ignoring the choice the user
    // just made in the prompt. Fall through to the per-file path, which is
    // the only way to honor them. A link is different: nothing moves along.
    if (AnyExcludedDirs() && !IsNameLink(job.srcDir)) return false;
    if (GetFileAttributesW(ExtPath(job.dstDir).c_str()) != INVALID_FILE_ATTRIBUTES)
        return false; // destination exists: conflicts possible, scan first
    CreateDirDeep(ParentOf(job.dstDir));
    return MoveFileExW(ExtPath(job.srcDir).c_str(), ExtPath(job.dstDir).c_str(),
                       0) != 0;
}

int RunJobsConsole(Operation op, const std::vector<RoboJob>& jobs,
                   Conflict policy) {
    std::mutex m;
    CopySink sink;
    sink.onError = [&m](const std::wstring& msg) {
        std::lock_guard<std::mutex> lock(m);
        fwprintf(stderr, L"[AngelCOPY] %s\n", msg.c_str());
    };
    for (const RoboJob& job : jobs)
        wprintf(L"\n[AngelCOPY] %s  ->  %s\n", job.srcDir.c_str(),
                job.dstDir.c_str());
    return RunNativeJobs(op, jobs, policy, sink);
}

} // namespace angelcopy
