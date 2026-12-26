#include "Mirror.h"
#include "../shared/Util.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <thread>

namespace angelcopy {

namespace {

std::wstring Ext(const std::wstring& p) { return acutil::ExtLongPath(p); }

DWORD Attributes(const std::wstring& p) { return GetFileAttributesW(Ext(p).c_str()); }

// The whole-tree job `dst` lies in and the source entry it mirrors.
const RoboJob* TwinOf(const std::vector<RoboJob>& jobs, const std::wstring& dst,
                      std::wstring& src) {
    for (const RoboJob& j : jobs) {
        if (!j.files.empty()) continue;
        if (CompareStringOrdinal(dst.c_str(), -1, j.dstDir.c_str(), -1, TRUE) ==
            CSTR_EQUAL) {
            src = j.srcDir;
            return &j;
        }
        const std::wstring root = acutil::JoinPath(j.dstDir, L"");
        if (dst.size() > root.size() &&
            CompareStringOrdinal(dst.c_str(), (int)root.size(), root.c_str(),
                                 (int)root.size(), TRUE) == CSTR_EQUAL) {
            src = acutil::JoinPath(j.srcDir, dst.substr(root.size()));
            return &j;
        }
    }
    return nullptr;
}

bool IsTypeClash(const std::vector<RoboJob>& jobs, const std::wstring& dst) {
    std::wstring src;
    if (!TwinOf(jobs, dst, src)) return false;
    const DWORD s = Attributes(src), d = Attributes(dst);
    return s != INVALID_FILE_ATTRIBUTES && d != INVALID_FILE_ATTRIBUTES &&
           ((s ^ d) & FILE_ATTRIBUTE_DIRECTORY);
}

bool StillAbsent(const std::vector<RoboJob>& jobs, const std::wstring& dst) {
    std::wstring src;
    const RoboJob* job = TwinOf(jobs, dst, src);
    if (!job || !IsAbsent(src)) return false;
    // On an unplugged drive every path reads as "not found".
    const DWORD root = Attributes(job->srcDir);
    return root != INVALID_FILE_ATTRIBUTES && (root & FILE_ATTRIBUTE_DIRECTORY);
}

// May the mirror write or keep something under this name? Then it is no name
// for a backup, and a backup that has it now is not ours to delete.
bool IsIncoming(const std::vector<RoboJob>& jobs, const std::wstring& path) {
    std::wstring src;
    if (TwinOf(jobs, path, src) && !IsAbsent(src)) return true;
    for (const RoboJob& j : jobs)
        for (size_t i = 0; i < j.files.size(); ++i) {
            const std::wstring t = acutil::JoinPath(
                j.dstDir, i < j.dstNames.size() ? j.dstNames[i] : j.files[i]);
            if (CompareStringOrdinal(path.c_str(), -1, t.c_str(), -1, TRUE) == CSTR_EQUAL)
                return true;
        }
    return false;
}

struct Aside { std::wstring original, moved; };

// Same folder, so this is a rename on every file system. If the process dies
// in between, the next mirror finds the entry as an ordinary extra.
bool MoveAside(const std::vector<RoboJob>& jobs, const std::wstring& path,
               Aside& out) {
    const size_t name = path.find_last_of(L'\\') + 1;
    // Names end at 255 characters; the shortened one stays recognisable.
    const std::wstring base = path.substr(0, name) + path.substr(name, 200);
    for (int n = 1; n < 1000; ++n) {
        std::wstring to = base + L".angelcopy-old-" + std::to_wstring(n);
        if (IsIncoming(jobs, to)) continue;
        if (MoveFileExW(Ext(path).c_str(), Ext(to).c_str(), 0)) {
            out = {path, std::move(to)};
            return true;
        }
        const DWORD e = GetLastError();
        if (e != ERROR_ALREADY_EXISTS && e != ERROR_FILE_EXISTS) return false;
    }
    return false;
}

} // namespace

int RunMirror(const std::vector<RoboJob>& jobs,
              const std::vector<std::wstring>& extras, const MirrorSteps& steps) {
    auto cancelled = [&] { return steps.cancelled && steps.cancelled(); };

    // One or two stats per extra: latency-bound like the scan, so the same
    // eight threads.
    std::vector<char> flag(extras.size());
    auto check = [&](auto test) {
        std::atomic<size_t> next{0};
        auto work = [&] {
            for (size_t i; (i = next.fetch_add(1)) < extras.size();)
                flag[i] = !cancelled() && test(extras[i]);
        };
        std::vector<std::thread> pool;
        for (size_t t = 1; t < (std::min<size_t>)(8, extras.size()); ++t)
            pool.emplace_back(work);
        work();
        for (auto& t : pool) t.join();
    };

    std::vector<Aside> aside;
    std::vector<std::wstring> rest;
    check([&](const std::wstring& p) { return IsTypeClash(jobs, p); });
    for (size_t i = 0; i < extras.size(); ++i) {
        Aside a;
        if (flag[i] && !cancelled() && MoveAside(jobs, extras[i], a))
            aside.push_back(std::move(a));
    }

    auto putBack = [&](const Aside& a) { // fails where the new entry is in place
        if (!MoveFileExW(Ext(a.moved).c_str(), Ext(a.original).c_str(), 0) &&
            steps.onKept)
            steps.onKept(a.moved);
    };
    auto putAllBack = [&] { for (const Aside& a : aside) putBack(a); };

    const int rc = steps.copy();
    if (rc >= 8 || cancelled()) { putAllBack(); return rc; }

    std::vector<std::wstring> purge;
    check([&](const std::wstring& p) { return StillAbsent(jobs, p); });
    for (size_t i = 0; i < extras.size(); ++i)
        if (flag[i]) purge.push_back(extras[i]);
    if (cancelled()) { putAllBack(); return rc; }
    std::vector<std::wstring> backups; // those handed to the purge
    for (const Aside& a : aside)
        if (IsIncoming(jobs, a.moved)) { // the source has that name by now
            if (steps.onKept) steps.onKept(a.moved);
        } else if (Attributes(a.original) != INVALID_FILE_ATTRIBUTES) {
            backups.push_back(a.moved);
        } else {
            putBack(a); // nothing took its place
        }
    purge.insert(purge.end(), backups.begin(), backups.end());
    const int rd = steps.purge(purge);
    for (const auto& b : backups) // cancelled or failed on the way
        if (steps.onKept && Attributes(b) != INVALID_FILE_ATTRIBUTES) steps.onKept(b);
    return (std::max)(rc, rd);
}

} // namespace angelcopy
