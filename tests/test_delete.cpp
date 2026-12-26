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
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>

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
        const std::vector<std::wstring> sel{b + L"\\a\\sub\\f", b + L"\\a",
                                            b + L"\\A\\sub", b + L"\\ab",
                                            b + L"\\ab", b + L"\\AB\\F",
                                            b + L"\\ab\\f"};
        ScanProgress prog;
        DeleteScan s = ScanDelete(sel, &prog);
        Counts c;
        int rc = DeleteTargets(sel, c.Sink());
        check(rc == 0 && c.errors.empty() && c.files == 2 && RemoveDirectoryW(b.c_str()),
              "a folder together with its own contents: no error, all gone");
        check(s.files == c.files && s.bytes == c.bytes && s.dirs == 3 &&
                  prog.files == s.files && prog.dirs == s.dirs && prog.bytes == s.bytes,
              "  and each file is counted once");
    }

    printf("Listed twice in different case:\n");
    {
        const std::wstring b = Dir(root + L"\\twice");
        Write(b + L"\\File");
        const std::vector<std::wstring> sel{b + L"\\File", b + L"\\FILE"};
        DeleteScan s = ScanDelete(sel);
        Counts c;
        int rc = DeleteTargets(sel, c.Sink());
        check(s.files == 1 && rc == 0 && c.errors.empty() && c.files == 1,
              "counted and deleted once");
    }

    printf("Case-sensitive folder:\n");
    {
        const std::wstring b = Dir(root + L"\\cs");
        Shell(L"fsutil file setCaseSensitiveInfo \"" + b + L"\" enable");
        Write(b + L"\\same");
        Write(b + L"\\SAME");
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((b + L"\\*").c_str(), &fd);
        int entries = 0;
        do { if (fd.cFileName[0] != L'.') ++entries; } while (FindNextFileW(h, &fd));
        FindClose(h);
        if (entries != 2) {
            printf("  [SKIP] this machine cannot make a folder case-sensitive\n");
        } else {
            Dir(b + L"\\Dir");
            Dir(b + L"\\dir");
            Write(b + L"\\Dir\\x");
            Write(b + L"\\dir\\y");
            Write(b + L"\\dir\\stays");
            const std::vector<std::wstring> sel{b + L"\\same", b + L"\\SAME",
                                                b + L"\\Dir", b + L"\\dir\\y"};
            DeleteScan s = ScanDelete(sel);
            Counts c;
            int rc = DeleteTargets(sel, c.Sink());
            check(rc == 0 && c.errors.empty() && s.files == 4 && c.files == 4,
                  "names differing only in case are separate entries");
            check(!Exists(b + L"\\same") && !Exists(b + L"\\SAME") &&
                      !Exists(b + L"\\Dir") && !Exists(b + L"\\dir\\y") &&
                      Exists(b + L"\\dir\\stays"),
                  "  and exactly the selected ones are gone");
        }
    }

    printf("Items behind a selected or an inner link:\n");
    for (int order = 0; order < 2; ++order) {
        const std::wstring b = Dir(root + L"\\behind" + std::to_wstring(order));
        const std::wstring T = Dir(b + L"\\T"), U = Dir(b + L"\\U"), p = Dir(b + L"\\p");
        Write(T + L"\\f");
        Write(T + L"\\g");
        Write(T + L"\\keep");
        Write(U + L"\\h");
        Write(p + L"\\own");
        Shell(L"mklink /J \"" + b + L"\\J\" \"" + T + L"\"");
        Shell(L"mklink /J \"" + T + L"\\K\" \"" + U + L"\"");
        Shell(L"mklink /J \"" + p + L"\\j\" \"" + T + L"\"");
        std::vector<std::wstring> sel{b + L"\\J\\f", b + L"\\J\\K\\h",
                                      b + L"\\J\\K",   b + L"\\J",
                                      p + L"\\j\\g",   p};
        if (order) std::reverse(sel.begin(), sel.end());
        DeleteScan s = ScanDelete(sel);
        Counts c;
        int rc = DeleteTargets(sel, c.Sink());
        check(rc == 0 && c.errors.empty() && s.files == 4 && c.files == 4,
              order ? "links listed first: all reached, counted as deleted"
                    : "links listed last: all reached, counted as deleted");
        check(!Exists(T + L"\\f") && !Exists(T + L"\\g") && !Exists(U + L"\\h") &&
                  !Exists(T + L"\\K") && !Exists(b + L"\\J") && !Exists(p) &&
                  Exists(T + L"\\keep"),
              "  the selected ones are gone, the rest of the targets stays");
    }

    printf("A selected folder turns into a junction:\n");
    {
        const std::wstring b = Dir(root + L"\\swap"), keep = Dir(root + L"\\swapkeep");
        Write(keep + L"\\file");
        Dir(b + L"\\B");
        Counts c;
        DeleteSink s = c.Sink();
        const auto report = s.onError;
        bool swapped = false;
        // The missing first item is reported before the second one is started.
        s.onError = [&](const std::wstring& e) {
            report(e);
            if (swapped) return;
            swapped = true;
            RemoveDirectoryW((b + L"\\B").c_str());
            Shell(L"mklink /J \"" + b + L"\\B\" \"" + keep + L"\"");
        };
        int rc = DeleteTargets({b + L"\\gone", b + L"\\B"}, s);
        check(Exists(b + L"\\B\\file") && Exists(keep + L"\\file") && c.files == 0,
              "its target is untouched");
        check(rc == 8 && c.errors.size() == 2, "  and the change is reported");
        RemoveDirectoryW((b + L"\\B").c_str());
    }

    printf("Junction and path that differ in the case of a non-ASCII letter:\n");
    for (int order = 0; order < 2; ++order) {
        const std::wstring b = Dir(root + L"\\umlaut" + std::to_wstring(order));
        const std::wstring T = Dir(b + L"\\T"), J = b + L"\\\u00C4";
        Write(T + L"\\f");
        Shell(L"mklink /J \"" + J + L"\" \"" + T + L"\"");
        std::vector<std::wstring> sel{b + L"\\\u00E4\\f", J};
        if (order) std::reverse(sel.begin(), sel.end());
        Counts c;
        int rc = DeleteTargets(sel, c.Sink());
        check(rc == 0 && c.errors.empty() && !Exists(T + L"\\f") && !Exists(J),
              order ? "link listed first: the file goes before it"
                    : "link listed last: the file goes before it");
    }

    printf("A folder on the way cannot be queried:\n");
    {
        const std::wstring b = Dir(root + L"\\noattr"), T = Dir(b + L"\\T"),
                           p = Dir(b + L"\\p"), j = p + L"\\j";
        Write(T + L"\\f");
        Shell(L"mklink /J \"" + j + L"\" \"" + T + L"\"");
        Shell(L"icacls \"" + j + L"\" /L /deny *S-1-1-0:(RA)");
        Shell(L"icacls \"" + p + L"\" /deny *S-1-1-0:(RD)");
        if (Exists(j) || !Exists(j + L"\\f")) {
            printf("  [SKIP] this machine cannot hide the junction's attributes\n");
        } else {
            Counts c;
            int rc = DeleteTargets({p, j + L"\\f"}, c.Sink());
            check(rc == 8 && !Exists(T + L"\\f"),
                  "the selected file behind it is not left to the folder's walk");
        }
        Shell(L"icacls \"" + p + L"\" /remove:d *S-1-1-0");
        Shell(L"icacls \"" + j + L"\" /L /remove:d *S-1-1-0");
    }

    printf("Live count of a folder selected with its files:\n");
    {
        const std::wstring b = Dir(root + L"\\mono");
        std::vector<std::wstring> sel{b};
        for (int i = 0; i < 3000; ++i) {
            sel.push_back(b + L"\\" + std::to_wstring(i));
            Write(sel.back());
        }
        ScanProgress prog;
        std::atomic<bool> done{false};
        bool fell = false;
        std::thread watch([&] {
            unsigned long long last = 0;
            while (!done) {
                const unsigned long long now = prog.files;
                if (now < last) fell = true;
                last = now;
            }
        });
        DeleteScan s = ScanDelete(sel, &prog);
        done = true;
        watch.join();
        check(!fell && prog.files == 3000 && s.files == 3000, "never goes down");
    }

    printf("Cancel while the selection is being sorted out:\n");
    {
        const std::wstring b = Dir(root + L"\\cancelplan"), d = Dir(b + L"\\d");
        Write(d + L"\\f");
        Write(b + L"\\x");
        Counts c;
        DeleteSink s = c.Sink();
        std::atomic<int> asked{0};
        s.cancelled = [&asked] { return ++asked > 4; }; // 3 queries, 1 check after
        int rc = DeleteTargets({d, d + L"\\f", b + L"\\x"}, s);
        check(rc == 8 && c.files == 0 && Exists(d + L"\\f") && Exists(b + L"\\x"),
              "nothing is deleted");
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
        int rc = DeleteTargets(sel, c.Sink());
        check(rc == 8 && c.errors.empty() && c.files < 400 && Exists(sel.back()),
              "stops soon, without errors");

        const std::wstring l = Dir(root + L"\\cancelloose");
        std::vector<std::wstring> files;
        for (int i = 0; i < 600; ++i) {
            files.push_back(l + L"\\" + std::to_wstring(i));
            Write(files.back());
        }
        Counts some;
        some.cancelAt = 5;
        rc = DeleteTargets(files, some.Sink());
        check(rc == 8 && some.files < 600, "selected files left over: not a success");
        Write(l + L"\\one");
        Counts last;
        last.cancelAt = 1;
        check(DeleteTargets({l + L"\\one"}, last.Sink()) == 0,
              "cancel after the last file: a success");
    }

    Shell(L"rd /s /q \"" + root + L"\"");
    printf("\n%s\n", g_fail == 0 ? "ALL PASS" : "FAILURES PRESENT");
    return g_fail == 0 ? 0 : 1;
}
