// Verifies the whole mirror (RunMirror: copy, then purge) on real files. The
// rule under test: nothing is deleted at the destination unless the copy was
// clean and the entry is provably missing from the source at that moment.
//
// Build & run (from a VS x64 prompt):
//   cl /nologo /std:c++17 /EHsc /W4 /O2 /utf-8 /DUNICODE /D_UNICODE ^
//      tests\test_mirror.cpp AngelCopyRunner\Mirror.cpp ^
//      AngelCopyRunner\Robocopy.cpp AngelCopyRunner\NativeCopy.cpp ^
//      AngelCopyRunner\Delete.cpp /Fe:build\test_mirror.exe /link Shlwapi.lib
//   build\test_mirror.exe
#include "../AngelCopyRunner/Mirror.h"
#include "../AngelCopyRunner/NativeCopy.h"
#include "../AngelCopyRunner/Delete.h"

#include <windows.h>
#include <cstdio>

using namespace angelcopy;

static int g_fail = 0;
static void check(bool ok, const char* what) {
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

static void Write(const std::wstring& path, const char* text) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { printf("cannot write %ws\n", path.c_str()); return; }
    DWORD w = 0;
    WriteFile(h, text, (DWORD)strlen(text), &w, nullptr);
    CloseHandle(h);
}
static std::string Read(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return "<missing>";
    char buf[64]{};
    DWORD r = 0;
    ReadFile(h, buf, 63, &r, nullptr);
    CloseHandle(h);
    return std::string(buf, r);
}
static bool Exists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
static void Dirs(std::initializer_list<std::wstring> dirs) {
    for (const auto& d : dirs) CreateDirectoryW(d.c_str(), nullptr);
}
static void Shell(const std::wstring& cmd) {
    _wsystem((L"cmd /c " + cmd + L" >nul 2>&1").c_str());
}

static std::wstring g_src, g_dst; // <root>\src\m and <root>\dst\m

struct Run {
    std::function<void()> beforeCopy, beforePurge;
    bool cancelAfterCopy = false;
    int rc = 0, errors = 0;
    size_t purged = 0, kept = 0;
    bool purgeRan = false;

    void Go() {
        const std::wstring dest = g_dst.substr(0, g_dst.find_last_of(L'\\'));
        const auto jobs = PlanJobs(Operation::Copy, dest, {g_src});
        const auto extras = ScanExtras(jobs);
        bool cancelled = false;
        MirrorSteps s;
        s.copy = [&] {
            if (beforeCopy) beforeCopy();
            CopySink sink;
            sink.onError = [&](const std::wstring&) { ++errors; };
            int c = RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, sink);
            if (beforePurge) beforePurge();
            cancelled = cancelAfterCopy;
            return c;
        };
        s.purge = [&](const std::vector<std::wstring>& t) {
            purgeRan = true;
            purged = t.size();
            return DeleteTargets(t, DeleteSink{});
        };
        s.cancelled = [&] { return cancelled; };
        s.onKept = [&](const std::wstring&) { ++kept; };
        rc = RunMirror(jobs, extras, s);
    }
};

static void Reset(const std::wstring& root) {
    Shell(L"icacls \"" + root + L"\" /reset /T /C");
    Shell(L"rd /s /q \"" + root + L"\"");
    g_src = root + L"\\src\\m";
    g_dst = root + L"\\dst\\m";
    Dirs({root, root + L"\\src", root + L"\\dst", g_src, g_src + L"\\sub", g_dst,
          g_dst + L"\\sub"});
    Write(g_src + L"\\a.txt", "a");
    Write(g_src + L"\\sub\\b.txt", "b");
    Write(g_dst + L"\\sub\\b.txt", "b, older backup");
    Write(g_dst + L"\\extra.txt", "extra");
}

int wmain() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring root = std::wstring(tmp) + L"acp_mirror";

    printf("Plain mirror:\n");
    Reset(root);
    {
        Run r; r.Go();
        check(r.rc == 1 && Read(g_dst + L"\\a.txt") == "a" && !Exists(g_dst + L"\\extra.txt"),
              "copies, then deletes what the source lacks");
    }

    printf("Source folder that cannot be listed:\n");
    Reset(root);
    Shell(L"icacls \"" + g_src + L"\\sub\" /deny *S-1-1-0:(RD)");
    {
        Run r; r.Go();
        check(r.rc == 8 && r.errors == 1 && !r.purgeRan, "failed copy, no purge");
        check(Exists(g_dst + L"\\sub\\b.txt") && Exists(g_dst + L"\\extra.txt"),
              "nothing is deleted");
    }
    Shell(L"icacls \"" + g_src + L"\\sub\" /reset");

    printf("Source entry whose state cannot be read:\n");
    Reset(root);
    // Neither the folder nor its entries may be read: "access denied" is not
    // "missing".
    Shell(L"icacls \"" + g_src + L"\\sub\\b.txt\" /deny *S-1-1-0:(F)");
    Shell(L"icacls \"" + g_src + L"\\sub\" /deny *S-1-1-0:(RD,X,RA)");
    {
        const auto jobs = PlanJobs(Operation::Copy, root + L"\\dst", {g_src});
        bool listed = false;
        for (const auto& e : ScanExtras(jobs)) listed |= e == g_dst + L"\\sub\\b.txt";
        check(!listed, "is not listed for deletion");
    }

    printf("Changes between the scan and the purge:\n");
    Reset(root);
    {
        Run r;
        r.beforeCopy = [] { Write(g_src + L"\\extra.txt", "now in the source"); };
        r.Go();
        check(r.rc == 1 && Read(g_dst + L"\\extra.txt") == "now in the source",
              "a file that appeared in the source is copied and stays");
    }
    Reset(root);
    {
        Run r;
        r.beforePurge = [&] {
            MoveFileW((root + L"\\src").c_str(), (root + L"\\unplugged").c_str());
        };
        r.Go();
        check(Exists(g_dst + L"\\extra.txt") && r.purged == 0,
              "a source that disappeared (unplugged) deletes nothing");
        MoveFileW((root + L"\\unplugged").c_str(), (root + L"\\src").c_str());
    }

    printf("Source names that look like the set-aside copy:\n");
    for (int late = 0; late < 2; ++late) {
        Reset(root);
        Dirs({g_src + L"\\x"});
        Write(g_dst + L"\\x", "old file");
        Run r;
        auto add = [] { Write(g_src + L"\\x.angelcopy-old-1", "incoming file"); };
        if (late) r.beforeCopy = add; else add();
        r.Go();
        check(Read(g_dst + L"\\x.angelcopy-old-1") == "incoming file" &&
                  Exists(g_dst + L"\\x\\."),
              late ? "  also when it appears during the run" : "the new file stays");
    }

    printf("A file where the selected folder belongs:\n");
    Reset(root);
    Shell(L"rd /s /q \"" + g_dst + L"\"");
    Write(g_dst, "in the way");
    {
        Run r; r.Go();
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((g_dst + L".angelcopy-old*").c_str(), &fd);
        check(r.rc == 1 && Read(g_dst + L"\\a.txt") == "a" && h == INVALID_HANDLE_VALUE,
              "is replaced by the folder");
        if (h != INVALID_HANDLE_VALUE) FindClose(h);
    }

    printf("File where a folder belongs, and the reverse:\n");
    auto clash = [&] {
        Reset(root);
        Dirs({g_src + L"\\was-file", g_dst + L"\\was-dir"});
        Write(g_src + L"\\was-file\\new.txt", "new");
        Write(g_dst + L"\\was-file", "old file");
        Write(g_src + L"\\was-dir", "");
        Write(g_dst + L"\\was-dir\\old.txt", "old");
    };
    clash();
    {
        Run r; r.Go();
        check(r.rc == 1 && r.errors == 0 && Read(g_dst + L"\\was-file\\new.txt") == "new" &&
                  Read(g_dst + L"\\was-dir") == "",
              "both are replaced");
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((g_dst + L"\\*angelcopy-old*").c_str(), &fd);
        check(h == INVALID_HANDLE_VALUE, "  no set-aside entry remains");
        if (h != INVALID_HANDLE_VALUE) FindClose(h);
    }
    clash();
    {
        Run r;
        r.beforePurge = nullptr;
        r.beforeCopy = [] { // make the copy fail before it reaches the clash
            Shell(L"icacls \"" + g_src + L"\" /deny *S-1-1-0:(RD)");
        };
        r.Go();
        Shell(L"icacls \"" + g_src + L"\" /reset");
        check(r.rc == 8 && !r.purgeRan && r.kept == 0 &&
                  Read(g_dst + L"\\was-file") == "old file" &&
                  Read(g_dst + L"\\was-dir\\old.txt") == "old",
              "after a failed copy the old entries are back");
    }
    clash();
    {
        // In the meantime the source folder has become a link, which no copy
        // follows: nothing takes the old entry's place.
        Run r;
        r.beforeCopy = [&] {
            Shell(L"rd /s /q \"" + g_src + L"\\was-file\"");
            Shell(L"mklink /J \"" + g_src + L"\\was-file\" \"" + g_src + L"\\sub\"");
        };
        r.Go();
        check(r.rc == 1 && Read(g_dst + L"\\was-file") == "old file",
              "an old entry that nothing replaced is put back");
        const auto jobs = PlanJobs(Operation::Copy, root + L"\\dst", {g_src});
        bool listed = false;
        for (const auto& e : ScanExtras(jobs)) listed |= e == g_dst + L"\\was-file";
        check(!listed, "  and is no extra the next time");
    }
    clash();
    {
        Run r; r.cancelAfterCopy = true; r.Go();
        check(!r.purgeRan && r.kept == 2 && Read(g_dst + L"\\was-file\\new.txt") == "new" &&
                  Read(g_dst + L"\\was-file.angelcopy-old-1") == "old file" &&
                  Exists(g_dst + L"\\extra.txt"),
              "cancelled after the copy: both versions stay and are reported");
        Run again; again.Go();
        check(again.rc < 8 && !Exists(g_dst + L"\\was-file.angelcopy-old-1"),
              "  the next mirror cleans them up");
    }

    Shell(L"icacls \"" + root + L"\" /reset /T /C");
    Shell(L"rd /s /q \"" + root + L"\"");
    printf("\n%s\n", g_fail == 0 ? "ALL PASS" : "FAILURES PRESENT");
    return g_fail == 0 ? 0 : 1;
}
