// Verifies the deleter (Delete.cpp) on real files: many selected items at once,
// links, read-only entries, partial failures, cancellation, and that the count
// shown before the delete matches what is deleted.
//
// Build & run (from a VS x64 prompt):
//   cl /nologo /std:c++17 /EHsc /W4 /O2 /utf-8 /DUNICODE /D_UNICODE ^
//      tests\test_delete.cpp AngelCopyRunner\Delete.cpp ^
//      /Fe:build\test_delete.exe
//   build\test_delete.exe
#include "../AngelCopyRunner/Delete.h"

#include <windows.h>
#include <atomic>
#include <cstdio>
#include <mutex>

using namespace angelcopy;

static int g_fail = 0;
static void check(bool ok, const char* what) {
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

static void Write(const std::wstring& path, DWORD attr = FILE_ATTRIBUTE_NORMAL) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           attr, nullptr);
    if (h == INVALID_HANDLE_VALUE) { printf("cannot write %ws\n", path.c_str()); return; }
    DWORD w = 0;
    WriteFile(h, "12345", 5, &w, nullptr);
    CloseHandle(h);
}
static bool Exists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
static void Shell(const std::wstring& cmd) {
    _wsystem((L"cmd /c " + cmd + L" >nul 2>&1").c_str());
}
static std::wstring Dir(const std::wstring& p) {
    CreateDirectoryW(p.c_str(), nullptr);
    return p;
}

struct Counts {
    std::atomic<unsigned long long> files{0}, bytes{0};
    std::mutex m;
    std::vector<std::wstring> errors;
    std::atomic<bool> cancel{false};
    unsigned long long cancelAt = ~0ull;
    DeleteSink Sink() {
        DeleteSink s;
        s.onFile = [this](const std::wstring&, unsigned long long n) {
            bytes += n;
            if (++files >= cancelAt) cancel = true;
        };
        s.onError = [this](const std::wstring& e) {
            std::lock_guard<std::mutex> l(m);
            errors.push_back(e);
        };
        s.cancelled = [this] { return cancel.load(); };
        return s;
    }
};

int wmain() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring root = std::wstring(tmp) + L"acp_delete";
    Shell(L"rd /s /q \"" + root + L"\"");
    Dir(root);

    printf("Many folders and files in one selection:\n");
    {
        const std::wstring b = Dir(root + L"\\many");
        std::vector<std::wstring> sel;
        for (int i = 0; i < 40; ++i) {
            const std::wstring d = Dir(b + L"\\d" + std::to_wstring(i));
            Dir(d + L"\\empty");
            Dir(d + L"\\sub");
            for (int f = 0; f < 3; ++f) Write(d + L"\\sub\\" + std::to_wstring(f));
            sel.push_back(d);
        }
        for (int i = 0; i < 600; ++i) {
            sel.push_back(b + L"\\f" + std::to_wstring(i));
            Write(sel.back(), i % 7 ? FILE_ATTRIBUTE_NORMAL : FILE_ATTRIBUTE_READONLY);
        }
        SetFileAttributesW((b + L"\\d3\\empty").c_str(), FILE_ATTRIBUTE_READONLY);
        ScanProgress prog;
        DeleteScan s = ScanDelete(sel, &prog);
        check(s.files == 720 && s.dirs == 120 && s.bytes == 3600 &&
                  s.sample.size() == sel.size() && s.sample[41] == L"f1" &&
                  prog.files == 720 && prog.dirs == 120,
              "count is exact, names keep the selection's order");
        Counts c;
        int rc = DeleteTargets(sel, c.Sink());
        check(rc == 0 && c.errors.empty() && c.files == s.files && c.bytes == s.bytes,
              "everything counted is deleted, read-only entries included");
        check(RemoveDirectoryW(b.c_str()) != 0, "nothing is left behind");
    }

    printf("Links:\n");
    {
        const std::wstring b = Dir(root + L"\\links"), keep = Dir(root + L"\\precious");
        Write(keep + L"\\file");
        Dir(b + L"\\d");
        Shell(L"mklink /J \"" + b + L"\\top\" \"" + keep + L"\"");
        Shell(L"mklink /J \"" + b + L"\\d\\inner\" \"" + keep + L"\"");
        check(Exists(b + L"\\top\\file") && Exists(b + L"\\d\\inner\\file"),
              "(setup) junctions created");
        Counts c;
        int rc = DeleteTargets({b + L"\\top", b + L"\\d"}, c.Sink());
        check(rc == 0 && !Exists(b + L"\\top") && !Exists(b + L"\\d"), "are removed");
        check(Exists(keep + L"\\file") && c.files == 0, "their target is untouched");
    }

    printf("One target fails, the others do not:\n");
    {
        const std::wstring b = Dir(root + L"\\part");
        for (const wchar_t* d : {L"\\a", L"\\b", L"\\c"}) {
            Dir(b + d);
            Dir(b + d + L"\\sub");
            Write(b + d + L"\\sub\\f");
        }
        HANDLE h = CreateFileW((b + L"\\b\\sub\\f").c_str(), GENERIC_READ, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        Counts c;
        int rc = DeleteTargets({b + L"\\a", b + L"\\b", b + L"\\gone", b + L"\\c"}, c.Sink());
        CloseHandle(h);
        check(rc == 8 && c.errors.size() == 2,
              "the open file and the missing item are reported, nothing else");
        check(!Exists(b + L"\\a") && !Exists(b + L"\\c") && Exists(b + L"\\b\\sub\\f"),
              "the other folders are gone completely");
    }

    printf("Overlapping selection:\n");
    {
        const std::wstring b = Dir(root + L"\\over");
        Dir(b + L"\\a");
        Dir(b + L"\\a\\sub");
        Dir(b + L"\\ab");
        Write(b + L"\\a\\sub\\f");
        Write(b + L"\\ab\\f");
        Counts c;
        int rc = DeleteTargets({b + L"\\a\\sub\\f", b + L"\\a", b + L"\\A\\sub", b + L"\\ab",
                                b + L"\\ab"}, c.Sink());
        check(rc == 0 && c.errors.empty() && c.files == 2 && RemoveDirectoryW(b.c_str()),
              "a folder together with its own contents: no error, all gone");
    }

    printf("Cancel:\n");
    {
        const std::wstring b = Dir(root + L"\\cancel");
        std::vector<std::wstring> sel;
        for (int i = 0; i < 30; ++i) {
            sel.push_back(Dir(b + L"\\d" + std::to_wstring(i)));
            for (int f = 0; f < 50; ++f) Write(sel.back() + L"\\" + std::to_wstring(f));
        }
        Counts c;
        c.cancelAt = 200;
        DeleteTargets(sel, c.Sink());
        check(c.errors.empty() && c.files < 400 && Exists(sel.back()),
              "stops soon, without errors");
    }

    Shell(L"rd /s /q \"" + root + L"\"");
    printf("\n%s\n", g_fail == 0 ? "ALL PASS" : "FAILURES PRESENT");
    return g_fail == 0 ? 0 : 1;
}
