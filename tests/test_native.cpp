// Verifies the native engine (NativeCopy.cpp) end-to-end against the real
// filesystem: policy outcomes must match what the robocopy path produced
// (test_conflict.cpp), plus the engine-only behaviors — rename moves, the
// big-file ring, junction safety, skip/byte accounting, cancellation.
//
// Build (same pattern as the other tests):
//   cl /std:c++17 /EHsc /W4 /O2 /utf-8 /DUNICODE /D_UNICODE test_native.cpp ^
//      ..\AngelCopyRunner\NativeCopy.cpp ..\AngelCopyRunner\Robocopy.cpp ^
//      Shlwapi.lib
#include "../AngelCopyRunner/NativeCopy.h"
#include "../shared/Util.h"

#include <windows.h>
#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

using namespace angelcopy;

static int g_fail = 0;
static void check(bool ok, const char* what) {
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

static std::wstring g_root;

static void WriteFileText(const std::wstring& path, const char* text,
                          int dayOffset) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { printf("cannot write %ws\n", path.c_str()); return; }
    DWORD w = 0;
    WriteFile(h, text, (DWORD)strlen(text), &w, nullptr);
    if (dayOffset != 0) {
        FILETIME ft;
        SYSTEMTIME st;
        GetSystemTime(&st);
        SystemTimeToFileTime(&st, &ft);
        ULARGE_INTEGER u;
        u.LowPart = ft.dwLowDateTime;
        u.HighPart = ft.dwHighDateTime;
        u.QuadPart += (long long)dayOffset * 24LL * 3600LL * 10000000LL;
        ft.dwLowDateTime = u.LowPart;
        ft.dwHighDateTime = u.HighPart;
        SetFileTime(h, nullptr, nullptr, &ft);
    }
    CloseHandle(h);
}

static std::string ReadText(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return "<missing>";
    char buf[256]{};
    DWORD r = 0;
    ReadFile(h, buf, 255, &r, nullptr);
    CloseHandle(h);
    return std::string(buf, r);
}

static bool Exists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
static bool IsDir(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static unsigned long long SizeOf(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fa)) return ~0ull;
    return ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
}

static void RmTree(const std::wstring& dir) {
    std::wstring cmd = L"cmd /c rd /s /q \"" + dir + L"\" 2>nul";
    _wsystem(cmd.c_str());
}

// Local \\?\ helper for the long-path test (the engine's own is internal).
static std::wstring Ext(const std::wstring& p) {
    if (p.size() >= 4 && p.compare(0, 4, L"\\\\?\\") == 0) return p;
    return L"\\\\?\\" + p;
}

// Counting sink shared by the tests; errors print so failures are diagnosable.
struct Counts {
    std::atomic<unsigned long long> bytes{0}, files{0}, skips{0}, skipBytes{0},
        errors{0};
    bool cancel = false;
    CopySink Sink() {
        CopySink s;
        s.onBytes = [this](unsigned long long d) { bytes += d; };
        s.onFileDone = [this](const std::wstring&, unsigned long long) { files += 1; };
        s.onSkip = [this](const std::wstring&, unsigned long long sz) {
            skips += 1;
            skipBytes += sz;
        };
        s.onError = [this](const std::wstring& m) {
            errors += 1;
            printf("    engine error: %ws\n", m.c_str());
        };
        s.cancelled = [this] { return cancel; };
        return s;
    }
};

// ---- policy matrix (mirror of test_conflict.cpp, native engine) ------------

static void SetupConflict(const std::wstring& base) {
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW((base + L"\\src").c_str(), nullptr);
    CreateDirectoryW((base + L"\\dest").c_str(), nullptr);
    CreateDirectoryW((base + L"\\dest\\src").c_str(), nullptr);

    WriteFileText(base + L"\\src\\lonely.txt", "FROM-SOURCE", 0);

    WriteFileText(base + L"\\src\\same.txt", "IDENTICAL", 0);
    WriteFileText(base + L"\\dest\\src\\same.txt", "IDENTICAL", 0);
    {
        HANDLE a = CreateFileW((base + L"\\src\\same.txt").c_str(), GENERIC_READ,
                               FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        FILETIME ft{};
        GetFileTime(a, nullptr, nullptr, &ft);
        CloseHandle(a);
        HANDLE b = CreateFileW((base + L"\\dest\\src\\same.txt").c_str(),
                               FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        SetFileTime(b, nullptr, nullptr, &ft);
        CloseHandle(b);
    }

    WriteFileText(base + L"\\dest\\src\\newer.txt", "DEST-OLD-DATA", -10);
    WriteFileText(base + L"\\src\\newer.txt", "SRC-NEW", 0);

    WriteFileText(base + L"\\src\\older.txt", "SRC-OLD", -10);
    WriteFileText(base + L"\\dest\\src\\older.txt", "DEST-NEWER-DATA", 0);
}

static void RunPolicy(Conflict policy, const char* name, const char* expNewer,
                      const char* expOlder, unsigned long long expSkips) {
    std::wstring base = g_root + L"\\p_" + std::to_wstring((int)policy);
    SetupConflict(base);

    std::vector<std::wstring> sources{base + L"\\src"};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dest", sources);
    Counts c;
    RunNativeJobs(Operation::Copy, jobs, policy, c.Sink());

    printf("%s:\n", name);
    std::string newer = ReadText(base + L"\\dest\\src\\newer.txt");
    std::string older = ReadText(base + L"\\dest\\src\\older.txt");
    check(newer == expNewer, (std::string("  newer.txt == ") + expNewer +
                              " (got " + newer + ")").c_str());
    check(older == expOlder, (std::string("  older.txt == ") + expOlder +
                              " (got " + older + ")").c_str());
    check(ReadText(base + L"\\dest\\src\\lonely.txt") == "FROM-SOURCE",
          "  lonely.txt always copied");
    check(c.skips == expSkips, "  skip count matches policy");
    check(c.errors == 0, "  no errors");
    RmTree(base);
}

// ---- tree copy: structure, empty dirs, accounting, re-copy rc --------------

static void TestTreeCopy() {
    printf("tree copy:\n");
    std::wstring base = g_root + L"\\tree";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW((base + L"\\src").c_str(), nullptr);
    CreateDirectoryW((base + L"\\src\\a").c_str(), nullptr);
    CreateDirectoryW((base + L"\\src\\a\\deep").c_str(), nullptr);
    CreateDirectoryW((base + L"\\src\\emptydir").c_str(), nullptr);
    CreateDirectoryW((base + L"\\dest").c_str(), nullptr);
    WriteFileText(base + L"\\src\\top.txt", "TOP", 0);
    WriteFileText(base + L"\\src\\a\\mid.txt", "MID", 0);
    WriteFileText(base + L"\\src\\a\\deep\\leaf.txt", "LEAF", 0);

    std::vector<std::wstring> sources{base + L"\\src"};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dest", sources);
    Counts c;
    int rc = RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());

    check(rc == 1, "  rc == 1 (copied something)");
    check(ReadText(base + L"\\dest\\src\\a\\deep\\leaf.txt") == "LEAF",
          "  nested file arrived");
    check(IsDir(base + L"\\dest\\src\\emptydir"), "  empty dir created (/E parity)");
    check(c.files == 3 && c.bytes == 3 + 3 + 4, "  bytes/files accounted exactly");

    // Timestamp preserved (/COPY:T parity, 2s tolerance).
    WIN32_FILE_ATTRIBUTE_DATA s{}, d{};
    GetFileAttributesExW((base + L"\\src\\top.txt").c_str(), GetFileExInfoStandard, &s);
    GetFileAttributesExW((base + L"\\dest\\src\\top.txt").c_str(), GetFileExInfoStandard, &d);
    unsigned long long ts = ((unsigned long long)s.ftLastWriteTime.dwHighDateTime << 32) | s.ftLastWriteTime.dwLowDateTime;
    unsigned long long td = ((unsigned long long)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
    check((ts > td ? ts - td : td - ts) <= 20000000ULL, "  mtime preserved");

    // Second run: everything identical -> all skips, nothing copied, rc 0.
    Counts c2;
    int rc2 = RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c2.Sink());
    check(rc2 == 0, "  re-copy rc == 0 (nothing to do)");
    check(c2.files == 0 && c2.skips == 3, "  re-copy skips everything");
    RmTree(base);
}

// ---- move: whole-tree rename, policy-skip leftovers, loose file ------------

static void TestMove() {
    printf("move:\n");
    std::wstring base = g_root + L"\\mv";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW((base + L"\\src").c_str(), nullptr);
    CreateDirectoryW((base + L"\\src\\sub").c_str(), nullptr);
    CreateDirectoryW((base + L"\\dest").c_str(), nullptr);
    WriteFileText(base + L"\\src\\f1.txt", "ONE", 0);
    WriteFileText(base + L"\\src\\sub\\f2.txt", "TWO", 0);

    // Whole-tree move, destination absent: must collapse to a rename.
    std::vector<std::wstring> sources{base + L"\\src"};
    auto jobs = PlanJobs(Operation::Move, base + L"\\dest", sources);
    Counts c;
    int rc = RunNativeJobs(Operation::Move, jobs, Conflict::Replace, c.Sink());
    check(rc == 1, "  rc == 1");
    check(ReadText(base + L"\\dest\\src\\sub\\f2.txt") == "TWO", "  tree arrived");
    check(!Exists(base + L"\\src"), "  source tree gone (rename)");
    check(c.bytes == 6 && c.files == 2, "  rename reported bytes/files");

    // Move into EXISTING dest with Skip policy: conflicting file must survive
    // at the source (robocopy /MOVE parity: excluded files are not deleted).
    CreateDirectoryW((base + L"\\src2").c_str(), nullptr);
    WriteFileText(base + L"\\src2\\keep.txt", "SRC-KEEP", 0);
    WriteFileText(base + L"\\src2\\move.txt", "SRC-MOVE", 0);
    CreateDirectoryW((base + L"\\dest\\src2").c_str(), nullptr);
    WriteFileText(base + L"\\dest\\src2\\keep.txt", "DEST-KEEP", -10);
    std::vector<std::wstring> s2{base + L"\\src2"};
    auto jobs2 = PlanJobs(Operation::Move, base + L"\\dest", s2);
    Counts c2;
    RunNativeJobs(Operation::Move, jobs2, Conflict::Skip, c2.Sink());
    check(ReadText(base + L"\\dest\\src2\\keep.txt") == "DEST-KEEP",
          "  skip policy left destination alone");
    check(ReadText(base + L"\\src2\\keep.txt") == "SRC-KEEP",
          "  skipped file still at source");
    check(ReadText(base + L"\\dest\\src2\\move.txt") == "SRC-MOVE",
          "  lonely file moved");
    check(!Exists(base + L"\\src2\\move.txt"), "  moved file left the source");
    check(Exists(base + L"\\src2"), "  source dir kept (still holds a skip)");

    // GUI fast path: whole-tree rename before any scan (absent destination).
    CreateDirectoryW((base + L"\\src3").c_str(), nullptr);
    WriteFileText(base + L"\\src3\\q.txt", "QUICK", 0);
    RoboJob qr;
    qr.srcDir = base + L"\\src3";
    qr.dstDir = base + L"\\destq\\src3"; // parent doesn't exist either
    check(TryQuickRenameMove(qr), "  quick rename succeeds");
    check(ReadText(base + L"\\destq\\src3\\q.txt") == "QUICK", "  quick rename moved tree");
    check(!Exists(base + L"\\src3"), "  quick rename source gone");
    RoboJob qr2;
    qr2.srcDir = base + L"\\destq\\src3";
    qr2.dstDir = base + L"\\destq\\src3"; // destination exists -> must refuse
    check(!TryQuickRenameMove(qr2), "  quick rename refuses existing dest");

    // Loose-file move (file source -> per-file rename).
    WriteFileText(base + L"\\loose.txt", "LOOSE", 0);
    std::vector<std::wstring> s3{base + L"\\loose.txt"};
    auto jobs3 = PlanJobs(Operation::Move, base + L"\\dest", s3);
    Counts c3;
    RunNativeJobs(Operation::Move, jobs3, Conflict::Replace, c3.Sink());
    check(ReadText(base + L"\\dest\\loose.txt") == "LOOSE", "  loose file moved");
    check(!Exists(base + L"\\loose.txt"), "  loose source gone");
    RmTree(base);
}

// ---- junction safety (/XJ parity) ------------------------------------------

static void TestJunction() {
    printf("junction safety:\n");
    std::wstring base = g_root + L"\\junc";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW((base + L"\\precious").c_str(), nullptr);
    WriteFileText(base + L"\\precious\\data.txt", "PRECIOUS", 0);
    CreateDirectoryW((base + L"\\src").c_str(), nullptr);
    WriteFileText(base + L"\\src\\normal.txt", "NORMAL", 0);
    std::wstring mk = L"cmd /c mklink /J \"" + base + L"\\src\\link\" \"" + base +
                      L"\\precious\" >nul";
    _wsystem(mk.c_str());
    CreateDirectoryW((base + L"\\dest").c_str(), nullptr);

    if (!Exists(base + L"\\src\\link")) {
        check(false, "  mklink /J failed (cannot test)");
        return;
    }

    std::vector<std::wstring> sources{base + L"\\src"};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dest", sources);
    Counts c;
    RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
    check(ReadText(base + L"\\dest\\src\\normal.txt") == "NORMAL", "  file copied");
    check(!Exists(base + L"\\dest\\src\\link"), "  junction NOT copied/followed");
    check(ReadText(base + L"\\precious\\data.txt") == "PRECIOUS", "  target intact");
    RmTree(base);
}

// ---- big file: overlapped ring ---------------------------------------------

static void TestBigFile() {
    printf("big file (ring):\n");
    std::wstring base = g_root + L"\\big";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW((base + L"\\src").c_str(), nullptr);
    CreateDirectoryW((base + L"\\dest").c_str(), nullptr);

    // 40 MiB + 1234 bytes: over the 32 MiB ring threshold AND deliberately not
    // sector-aligned, so the trim path is exercised.
    const unsigned long long kSize = (40ull << 20) + 1234;
    std::wstring srcFile = base + L"\\src\\huge.bin";
    {
        HANDLE h = CreateFileW(srcFile.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        std::vector<unsigned char> chunk(1 << 20);
        unsigned long long written = 0;
        unsigned counter = 0x1234567u;
        while (written < kSize) {
            for (size_t i = 0; i < chunk.size(); i += 4) {
                counter = counter * 1664525u + 1013904223u;
                memcpy(&chunk[i], &counter, 4);
            }
            DWORD n = (DWORD)((kSize - written < chunk.size()) ? kSize - written
                                                               : chunk.size());
            DWORD w = 0;
            WriteFile(h, chunk.data(), n, &w, nullptr);
            written += w;
        }
        CloseHandle(h);
    }

    std::vector<std::wstring> sources{srcFile};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dest", sources);
    Counts c;
    int rc = RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
    std::wstring dstFile = base + L"\\dest\\huge.bin";

    check(rc == 1, "  rc == 1");
    check(SizeOf(dstFile) == kSize, "  exact size (tail trimmed)");
    check(c.bytes == kSize, "  ring reported every byte");

    // Full content compare.
    bool same = true;
    {
        HANDLE a = CreateFileW(srcFile.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        HANDLE b = CreateFileW(dstFile.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        std::vector<unsigned char> ba(1 << 20), bb(1 << 20);
        for (;;) {
            DWORD ra = 0, rb = 0;
            BOOL oa = ReadFile(a, ba.data(), (DWORD)ba.size(), &ra, nullptr);
            BOOL ob = ReadFile(b, bb.data(), (DWORD)bb.size(), &rb, nullptr);
            if (!oa || !ob || ra != rb) { same = (oa && ob && ra == rb); break; }
            if (ra == 0) break;
            if (memcmp(ba.data(), bb.data(), ra) != 0) { same = false; break; }
        }
        CloseHandle(a);
        CloseHandle(b);
    }
    check(same, "  content identical");

    // mtime preserved.
    WIN32_FILE_ATTRIBUTE_DATA s{}, d{};
    GetFileAttributesExW(srcFile.c_str(), GetFileExInfoStandard, &s);
    GetFileAttributesExW(dstFile.c_str(), GetFileExInfoStandard, &d);
    unsigned long long ts = ((unsigned long long)s.ftLastWriteTime.dwHighDateTime << 32) | s.ftLastWriteTime.dwLowDateTime;
    unsigned long long td = ((unsigned long long)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
    check((ts > td ? ts - td : td - ts) <= 20000000ULL, "  mtime preserved");
    RmTree(base);
}

// ---- read-only destination overwrite ---------------------------------------

static void TestReadonlyDest() {
    printf("read-only destination:\n");
    std::wstring base = g_root + L"\\ro";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW((base + L"\\src").c_str(), nullptr);
    CreateDirectoryW((base + L"\\dest").c_str(), nullptr);
    WriteFileText(base + L"\\src\\f.txt", "NEW-DATA", 0);
    WriteFileText(base + L"\\dest\\f.txt", "OLD-RO", -10);
    SetFileAttributesW((base + L"\\dest\\f.txt").c_str(), FILE_ATTRIBUTE_READONLY);

    std::vector<std::wstring> sources{base + L"\\src\\f.txt"};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dest", sources);
    Counts c;
    RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
    check(ReadText(base + L"\\dest\\f.txt") == "NEW-DATA",
          "  read-only file overwritten");
    check(c.errors == 0, "  no errors");
    SetFileAttributesW((base + L"\\dest\\f.txt").c_str(), FILE_ATTRIBUTE_NORMAL);
    RmTree(base);
}

// ---- cancel -----------------------------------------------------------------

static void TestCancel() {
    printf("cancel:\n");
    std::wstring base = g_root + L"\\cx";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW((base + L"\\src").c_str(), nullptr);
    CreateDirectoryW((base + L"\\dest").c_str(), nullptr);
    WriteFileText(base + L"\\src\\f.txt", "DATA", 0);

    std::vector<std::wstring> sources{base + L"\\src"};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dest", sources);
    Counts c;
    c.cancel = true; // cancelled before anything starts
    RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
    check(!Exists(base + L"\\dest\\src\\f.txt"), "  nothing copied after cancel");
    check(c.errors == 0, "  cancel is not an error");
    RmTree(base);
}

// ---- same-folder copy -> "<name> - Copy" -----------------------------------

static void TestSameFolderCopy() {
    printf("same-folder copy:\n");
    std::wstring base = g_root + L"\\sfc";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    WriteFileText(base + L"\\doc.txt", "ORIGINAL", 0);
    CreateDirectoryW((base + L"\\folder").c_str(), nullptr);
    WriteFileText(base + L"\\folder\\inner.txt", "INNER", 0);

    // Loose file pasted into its own folder.
    std::vector<std::wstring> s1{base + L"\\doc.txt"};
    auto j1 = PlanJobs(Operation::Copy, base, s1, L"Copy");
    Counts c1;
    RunNativeJobs(Operation::Copy, j1, Conflict::Replace, c1.Sink());
    check(ReadText(base + L"\\doc.txt") == "ORIGINAL", "  original untouched");
    check(ReadText(base + L"\\doc - Copy.txt") == "ORIGINAL",
          "  made 'doc - Copy.txt'");

    // Paste again -> " (2)".
    auto j2 = PlanJobs(Operation::Copy, base, s1, L"Copy");
    RunNativeJobs(Operation::Copy, j2, Conflict::Replace, Counts{}.Sink());
    check(Exists(base + L"\\doc - Copy (2).txt"), "  second paste -> ' (2)'");

    // Folder pasted into its own parent.
    std::vector<std::wstring> s3{base + L"\\folder"};
    auto j3 = PlanJobs(Operation::Copy, base, s3, L"Copy");
    RunNativeJobs(Operation::Copy, j3, Conflict::Replace, Counts{}.Sink());
    check(ReadText(base + L"\\folder - Copy\\inner.txt") == "INNER",
          "  made 'folder - Copy' with contents");
    check(IsDir(base + L"\\folder"), "  original folder intact");

    // Same-folder MOVE is a no-op (no self-destruction, no rename).
    std::vector<std::wstring> s4{base + L"\\doc.txt"};
    auto j4 = PlanJobs(Operation::Move, base, s4, L"Copy");
    check(j4.empty(), "  same-folder move planned as no-op");
    RunNativeJobs(Operation::Move, j4, Conflict::Replace, Counts{}.Sink());
    check(ReadText(base + L"\\doc.txt") == "ORIGINAL", "  move no-op kept original");
    RmTree(base);
}

// Regression: paths past MAX_PATH must be scanned AND copied. The walkers once
// enumerated/stat'd without the \\?\ prefix while the I/O used it, so long
// paths were silently dropped — a copy reported complete but short, and in a
// mirror an existing source read as "missing" and its destination twin was
// purged. Covers both the whole-tree walk and the loose-file plan/engine pair.
static void TestLongPaths() {
    printf("Long paths (>MAX_PATH):\n");
    std::wstring base = g_root + L"\\longp";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);

    // Build a source tree whose leaf path exceeds MAX_PATH. Each level needs
    // the \\?\ form to be created at all.
    std::wstring seg(60, L'x');
    std::wstring deep = base + L"\\src";
    CreateDirectoryW(Ext(deep).c_str(), nullptr);
    for (int i = 0; i < 5; ++i) {          // 5 * 61 chars past the base
        deep += L"\\" + seg;
        CreateDirectoryW(Ext(deep).c_str(), nullptr);
    }
    check(deep.size() > MAX_PATH, "  (setup) source path exceeds MAX_PATH");
    WriteFileText(Ext(deep + L"\\deep.txt"), "DEEPDATA", 0);
    check(Exists(Ext(deep + L"\\deep.txt")), "  (setup) deep file created");

    // Whole-tree copy: the scan must count it and the engine must copy it.
    std::vector<std::wstring> sources{base + L"\\src"};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dst", sources, L"Copy");
    check(!jobs.empty() && jobs[0].files.empty(),
          "  deep source planned as a whole-tree job (IsDirectory saw it)");

    ScanResult scan = ScanJobs(jobs, nullptr);
    check(scan.lonelyFiles == 1, "  scan counted the deep file");

    Counts c;
    RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
    // PlanJobs maps <src> onto <destDir>\<basename(src)>, so the tree lands
    // under dst\src, not directly under dst.
    std::wstring dstDeep = base + L"\\dst\\src";
    for (int i = 0; i < 5; ++i) dstDeep += L"\\" + seg;
    check(ReadText(Ext(dstDeep + L"\\deep.txt")) == "DEEPDATA",
          "  deep file actually copied");
    check(c.files.load() == 1, "  engine reported the deep file (no silent drop)");
    check(c.errors.load() == 0, "  no errors");

    // Second case: the SOURCE ROOT ITSELF is past MAX_PATH (user selects the
    // deep folder directly). This is what exercises PlanJobs' IsDirectory —
    // with a bare GetFileAttributesW it reads as "not a directory", the folder
    // is planned as a LOOSE FILE, and nothing is copied. The first case above
    // cannot catch that: its source root is short.
    {
        std::vector<std::wstring> deepSrc{deep};              // > MAX_PATH
        auto j = PlanJobs(Operation::Copy, base + L"\\dst2", deepSrc, L"Copy");
        check(j.size() == 1 && j[0].files.empty(),
              "  long source ROOT planned as a whole-tree job, not a loose file");

        Counts c2;
        RunNativeJobs(Operation::Copy, j, Conflict::Replace, c2.Sink());
        check(Exists(Ext(base + L"\\dst2\\" + seg + L"\\deep.txt")),
              "  long source ROOT actually copied");
        check(c2.errors.load() == 0, "  no errors (long source root)");
    }

    RmTree(base);
}

// The native copy engine must skip excluded folders (Unreal preset), matching
// the scan. Verifies WalkStream honors IsExcludedDir end-to-end.
static void TestExcludeDirs() {
    printf("Excluded folders (Unreal preset):\n");
    std::wstring base = g_root + L"\\excl";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW((base + L"\\src").c_str(), nullptr);
    CreateDirectoryW((base + L"\\src\\Content").c_str(), nullptr);
    WriteFileText(base + L"\\src\\Content\\a.uasset", "asset", 0);
    CreateDirectoryW((base + L"\\src\\Intermediate").c_str(), nullptr);
    WriteFileText(base + L"\\src\\Intermediate\\junk.tmp", "junk", 0);
    CreateDirectoryW((base + L"\\src\\Intermediate\\deep").c_str(), nullptr);
    WriteFileText(base + L"\\src\\Intermediate\\deep\\more.tmp", "more", 0);

    SetExcludedDirs(UnrealExcludeNames());
    std::vector<std::wstring> sources{base + L"\\src"};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dst", sources, L"Copy");
    Counts c;
    RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
    SetExcludedDirs({}); // reset global

    check(Exists(base + L"\\dst\\src\\Content\\a.uasset"),
          "  Content copied");
    check(!Exists(base + L"\\dst\\src\\Intermediate"),
          "  Intermediate folder NOT copied (whole subtree skipped)");
    check(c.files.load() == 1, "  exactly one file copied (only the asset)");
    check(c.errors.load() == 0, "  no errors");
    RmTree(base);
}

// Carried scan verdicts (SetCarriedClasses): the engine must CONSUME them —
// proven adversarially with a deliberately WRONG "Same" verdict for a changed
// file: consuming the carry skips it, re-statting would copy it. A lookup
// miss must fall back to a real classification, and an over-cap map must be
// discarded.
static void TestCarriedClasses() {
    printf("carried scan verdicts:\n");
    std::wstring base = g_root + L"\\carry";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW((base + L"\\src").c_str(), nullptr);
    CreateDirectoryW((base + L"\\dest").c_str(), nullptr);
    CreateDirectoryW((base + L"\\dest\\src").c_str(), nullptr);

    // Both files differ at the destination — Replace would copy both.
    WriteFileText(base + L"\\dest\\src\\changed.txt", "DEST-OLD", -10);
    WriteFileText(base + L"\\src\\changed.txt", "SRC-NEW", 0);
    WriteFileText(base + L"\\dest\\src\\missfile.txt", "DEST-OLD", -10);
    WriteFileText(base + L"\\src\\missfile.txt", "SRC-NEW", 0);

    std::vector<std::wstring> sources{base + L"\\src"};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dest", sources);

    std::unordered_map<std::wstring, FileClass> m;
    m[base + L"\\dest\\src\\changed.txt"] = FileClass::Same;
    SetCarriedClasses(std::move(m));

    Counts c;
    RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
    check(ReadText(base + L"\\dest\\src\\changed.txt") == "DEST-OLD",
          "  carried verdict consumed (engine skipped per the carry)");
    check(ReadText(base + L"\\dest\\src\\missfile.txt") == "SRC-NEW",
          "  lookup miss fell back to a real classification (copied)");
    check(c.skips.load() == 1, "  exactly the carried file counted as a skip");
    check(c.errors.load() == 0, "  no errors");

    // A map over the memory cap must be discarded entirely.
    std::unordered_map<std::wstring, FileClass> big;
    big.reserve(kMaxCarriedClasses + 2);
    for (size_t i = 0; i <= kMaxCarriedClasses; ++i)
        big.emplace(L"k" + std::to_wstring(i), FileClass::Same);
    SetCarriedClasses(std::move(big));
    check(!AnyCarriedClasses(), "  over-cap map discarded (memory cap)");

    SetCarriedClasses({}); // reset for anything that runs after this test
    RmTree(base);
}

// ---- per-file conflict decisions (image compare dialog) ---------------------

static void WriteFilled(const std::wstring& path, unsigned long long size,
                        unsigned char fill, int dayOffset) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    std::vector<unsigned char> chunk(1 << 20, fill);
    for (unsigned long long done = 0; done < size;) {
        DWORD n = (DWORD)std::min<unsigned long long>(chunk.size(), size - done);
        DWORD w = 0;
        WriteFile(h, chunk.data(), n, &w, nullptr);
        done += n;
    }
    if (dayOffset != 0) {
        FILETIME ft;
        SYSTEMTIME st;
        GetSystemTime(&st);
        SystemTimeToFileTime(&st, &ft);
        ULARGE_INTEGER u;
        u.LowPart = ft.dwLowDateTime;
        u.HighPart = ft.dwHighDateTime;
        u.QuadPart += (long long)dayOffset * 24LL * 3600LL * 10000000LL;
        ft.dwLowDateTime = u.LowPart;
        ft.dwHighDateTime = u.HighPart;
        SetFileTime(h, nullptr, nullptr, &ft);
    }
    CloseHandle(h);
}

static unsigned char FirstByte(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    unsigned char b = 0;
    DWORD r = 0;
    ReadFile(h, &b, 1, &r, nullptr);
    CloseHandle(h);
    return b;
}

// Overwrite / Skip / Rename decisions must override the policy for exactly
// their file — on the deferred pool path (whole tree), the inline big-file
// path, and the loose-file plan — while undecided conflicts follow the
// policy. Policy Skip makes every decision observable: without the override
// nothing would be written at all.
static void TestFileDecisions() {
    printf("per-file decisions:\n");
    const std::wstring base = g_root + L"\\dec";
    for (int loose = 0; loose < 2; ++loose) {
        RmTree(base);
        CreateDirectoryW(base.c_str(), nullptr);
        CreateDirectoryW((base + L"\\src").c_str(), nullptr);
        CreateDirectoryW((base + L"\\dest").c_str(), nullptr);
        const std::wstring S = base + L"\\src";
        const std::wstring D = loose ? base + L"\\dest" : base + L"\\dest\\src";
        CreateDirectoryW(D.c_str(), nullptr);
        for (const wchar_t* n : {L"a.jpg", L"b.jpg", L"c.jpg", L"d.txt"}) {
            WriteFileText(D + L"\\" + n, "DEST-OLD", -10);
            WriteFileText(S + L"\\" + n, "SRC-NEW", 0);
        }
        // Over the ring threshold: classified inline on the walk thread.
        const unsigned long long kBig = (33ull << 20) + 7;
        WriteFilled(D + L"\\big.png", 1234, 0xDD, -10);
        WriteFilled(S + L"\\big.png", kBig, 0x5A, 0);

        std::unordered_map<std::wstring, FileDecision> m;
        auto put = [&](const wchar_t* n, FileAction a, const wchar_t* nn) {
            FileDecision d;
            d.action = a;
            d.newName = nn;
            m[D + L"\\" + n] = d;
        };
        put(L"a.jpg", FileAction::Overwrite, L"");
        put(L"b.jpg", FileAction::Skip, L"");
        put(L"c.jpg", FileAction::Rename, L"c (2).jpg");
        put(L"big.png", FileAction::Rename, L"big (2).png");
        SetFileDecisions(std::move(m));

        std::vector<std::wstring> sources;
        if (loose)
            for (const wchar_t* n : {L"a.jpg", L"b.jpg", L"c.jpg", L"d.txt", L"big.png"})
                sources.push_back(S + L"\\" + n);
        else
            sources.push_back(S);
        auto jobs = PlanJobs(Operation::Copy, base + L"\\dest", sources);
        Counts c;
        RunNativeJobs(Operation::Copy, jobs, Conflict::Skip, c.Sink());

        printf(loose ? " loose files:\n" : " whole tree:\n");
        check(ReadText(D + L"\\a.jpg") == "SRC-NEW", "  Overwrite beat policy Skip");
        check(ReadText(D + L"\\b.jpg") == "DEST-OLD", "  Skip kept the destination");
        check(ReadText(D + L"\\c.jpg") == "DEST-OLD", "  Rename left the original alone");
        check(ReadText(D + L"\\c (2).jpg") == "SRC-NEW", "  Rename wrote 'c (2).jpg'");
        check(ReadText(D + L"\\d.txt") == "DEST-OLD", "  undecided file followed the policy");
        check(SizeOf(D + L"\\big.png") == 1234, "  big file: original alone");
        check(SizeOf(D + L"\\big (2).png") == kBig &&
                  FirstByte(D + L"\\big (2).png") == 0x5A,
              "  big file: renamed copy via the ring");
        check(c.skips == 2, "  skips = b.jpg + d.txt");
        check(c.errors == 0, "  no errors");
    }

    // Move + Rename: source leaves, original stays, renamed copy arrives.
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW((base + L"\\src").c_str(), nullptr);
    CreateDirectoryW((base + L"\\dest").c_str(), nullptr);
    WriteFileText(base + L"\\dest\\p.jpg", "DEST-OLD", -10);
    WriteFileText(base + L"\\src\\p.jpg", "SRC-NEW", 0);
    // A file already sits under the reserved name: noReplace must refuse it.
    WriteFileText(base + L"\\dest\\q.jpg", "DEST-OLD", -10);
    WriteFileText(base + L"\\dest\\q (2).jpg", "PRECIOUS", -10);
    WriteFileText(base + L"\\src\\q.jpg", "SRC-NEW", 0);
    {
        std::unordered_map<std::wstring, FileDecision> m;
        FileDecision d;
        d.action = FileAction::Rename;
        d.newName = L"p (2).jpg";
        m[base + L"\\dest\\p.jpg"] = d;
        d.newName = L"q (2).jpg"; // deliberately taken (appeared after the prompt)
        m[base + L"\\dest\\q.jpg"] = d;
        SetFileDecisions(std::move(m));
    }
    std::vector<std::wstring> mv{base + L"\\src\\p.jpg", base + L"\\src\\q.jpg"};
    auto jm = PlanJobs(Operation::Move, base + L"\\dest", mv);
    Counts cm;
    RunNativeJobs(Operation::Move, jm, Conflict::Replace, cm.Sink());
    printf(" move + rename:\n");
    check(!Exists(base + L"\\src\\p.jpg"), "  source moved away");
    check(ReadText(base + L"\\dest\\p.jpg") == "DEST-OLD", "  original untouched");
    check(ReadText(base + L"\\dest\\p (2).jpg") == "SRC-NEW", "  arrived as 'p (2).jpg'");
    check(ReadText(base + L"\\dest\\q (2).jpg") == "PRECIOUS",
          "  taken rename target NOT overwritten");
    check(ReadText(base + L"\\src\\q.jpg") == "SRC-NEW", "  its source kept");
    check(cm.errors == 1, "  the refusal is reported as an error");

    SetFileDecisions({});
    RmTree(base);
}

// RenamePlanner: "(n)" names avoid existing destination files, files still
// coming in (same source folder, or another loose job into the same folder)
// and names it already handed out.
static void TestRenamePlanner() {
    printf("rename planner:\n");
    const std::wstring base = g_root + L"\\rp";
    RmTree(base);
    CreateDirectoryW(base.c_str(), nullptr);
    for (const wchar_t* d : {L"\\src", L"\\other", L"\\dest"})
        CreateDirectoryW((base + d).c_str(), nullptr);
    WriteFileText(base + L"\\dest\\a.jpg", "D", 0);
    WriteFileText(base + L"\\dest\\a (2).jpg", "D", 0);
    WriteFileText(base + L"\\src\\a.jpg", "S", 0);
    WriteFileText(base + L"\\src\\a (3).jpg", "S", 0);     // incoming, same folder
    WriteFileText(base + L"\\dest\\x.jpg", "D", 0);
    WriteFileText(base + L"\\src\\x.jpg", "S", 0);
    WriteFileText(base + L"\\other\\x (2).jpg", "S", 0);   // incoming, other job

    std::vector<std::wstring> sources{base + L"\\src\\a.jpg", base + L"\\src\\x.jpg",
                                      base + L"\\other\\x (2).jpg"};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dest", sources);
    RenamePlanner rp(jobs);
    ConflictItem a{base + L"\\src\\a.jpg", base + L"\\dest\\a.jpg", 1, 1,
                   FileClass::DiffNewer};
    ConflictItem x{base + L"\\src\\x.jpg", base + L"\\dest\\x.jpg", 1, 1,
                   FileClass::DiffNewer};
    check(rp.Peek(a) == L"a (4).jpg" && rp.Peek(a) == L"a (4).jpg",
          "  Peek shows the name without reserving it");
    check(rp.Reserve(a) == L"a (4).jpg", "  skips existing (2) and incoming (3)");
    check(rp.Reserve(a) == L"a (5).jpg", "  never hands out a name twice");
    check(rp.Reserve(x) == L"x (3).jpg", "  skips a name another job brings in");
    check(NumberedName(L"noext", 2) == L"noext (2)", "  NumberedName without extension");
    check(NumberedName(L"a.tar.gz", 2) == L"a.tar (2).gz", "  NumberedName: last dot");
    check(IsImageFile(L"C:\\x\\IMG.JPG") && IsImageFile(L"r.cr3") &&
              !IsImageFile(L"doc.txt") && !IsImageFile(L"C:\\a.jpg\\noext"),
          "  IsImageFile by extension, case-insensitive");
    RmTree(base);
}

// Totals corrected for decisions: what the progress bar, the skip report and
// the space check see must match what the engine will do.
static void TestAdjustForDecisions() {
    printf("decision totals:\n");
    std::vector<ConflictItem> items = {
        {L"C:\\s\\o.jpg", L"C:\\d\\o.jpg", 100, 40, FileClass::DiffNewer},
        {L"C:\\s\\k.jpg", L"C:\\d\\k.jpg", 200, 10, FileClass::DiffOlder},
        {L"C:\\s\\r.jpg", L"C:\\d\\r.jpg", 300, 290, FileClass::DiffNewer},
        {L"C:\\s\\u.txt", L"C:\\d\\u.txt", 50, 0, FileClass::DiffNewer},
    };
    std::unordered_map<std::wstring, FileDecision> m;
    FileDecision d;
    d.action = FileAction::Skip;      m[L"C:\\d\\o.jpg"] = d;
    d.action = FileAction::Overwrite; m[L"C:\\d\\k.jpg"] = d;
    d.action = FileAction::Rename;    d.newName = L"r (2).jpg"; m[L"C:\\d\\r.jpg"] = d;
    SetFileDecisions(std::move(m));

    // Policy Replace copies all four: bytes 650, files 4, need = growth 60+190+10+50.
    unsigned long long bytes = 650, files = 4, need = 310;
    SkipInfo k;
    AdjustForDecisions(items, Conflict::Replace, bytes, files, k, need);
    check(bytes == 550 && files == 3, "  skip removed o.jpg from the copy totals");
    check(k.policyFiles == 1 && k.policyBytes == 100 && k.byChoice,
          "  ...and moved it into the skip line (by choice)");
    check(need == 310 - 60 + (300 - 10), "  rename costs full size, skip frees its growth");

    // Policy Skip copies none: the Overwrite and Rename picks add back.
    bytes = 0; files = 0; need = 0;
    SkipInfo k2;
    k2.policyFiles = 4; k2.policyBytes = 650;
    AdjustForDecisions(items, Conflict::Skip, bytes, files, k2, need);
    check(bytes == 500 && files == 2, "  overwrite + rename added under policy Skip");
    check(k2.policyFiles == 2 && k2.policyBytes == 150, "  o.jpg + u.txt still skipped");
    check(need == 190 + 300, "  overwrite growth + rename full size");
    SetFileDecisions({});
}

// The scan collects every conflict (with sizes) when asked, so the compare
// dialog can walk them and the totals can be corrected.
static void TestConflictItems() {
    printf("scan conflict items:\n");
    const std::wstring base = g_root + L"\\ci";
    SetupConflict(base);
    std::vector<std::wstring> sources{base + L"\\src"};
    auto jobs = PlanJobs(Operation::Copy, base + L"\\dest", sources);
    SetCollectConflicts(true);
    ScanResult r = ScanJobs(jobs);
    SetCollectConflicts(false);
    check(r.conflicts == 2 && r.conflictItemsComplete(), "  both conflicts collected");
    bool sizes = true;
    for (const auto& c : r.conflictItems)
        sizes = sizes && c.size == SizeOf(c.src) && c.dstSize == SizeOf(c.dst);
    check(sizes, "  source and destination sizes recorded");
    ScanResult off = ScanJobs(jobs);
    check(off.conflictItems.empty() && !off.conflictItemsComplete(),
          "  collection off by default (not offered)");
    RmTree(base);
}

// ---- nothing gets lost ----------------------------------------------------

static int RunPlan(Operation op, const std::wstring& dest,
                   const std::vector<std::wstring>& sources, Counts& c) {
    auto jobs = PlanJobs(op, dest, sources, L"Copy");
    KeepSameNamesApart(jobs);
    return RunNativeJobs(op, jobs, Conflict::Replace, c.Sink());
}

static void MakeDirs(std::initializer_list<std::wstring> dirs) {
    for (const auto& d : dirs) CreateDirectoryW(d.c_str(), nullptr);
}

static void Shell(const std::wstring& cmd) {
    _wsystem((L"cmd /c " + cmd + L" >nul 2>&1").c_str());
}

static void TestFailuresCount() {
    printf("Failures are reported and count:\n");
    std::wstring b = g_root + L"\\fail";
    RmTree(b);
    MakeDirs({b, b + L"\\src", b + L"\\src\\locked", b + L"\\src\\sub", b + L"\\dst",
              b + L"\\dst\\src"});
    WriteFileText(b + L"\\src\\locked\\a.txt", "a", 0);
    WriteFileText(b + L"\\src\\sub\\b.txt", "b", 0);
    WriteFileText(b + L"\\src\\sub\\c.txt", "c", 0);
    WriteFileText(b + L"\\src\\file", "file", 0);

    Shell(L"icacls \"" + b + L"\\src\\locked\" /deny *S-1-1-0:(RD)");
    {
        Counts c;
        int rc = RunPlan(Operation::Copy, b + L"\\dst", {b + L"\\src"}, c);
        check(rc == 8 && c.errors == 1, "unreadable source folder: one error, code 8");
    }
    Shell(L"icacls \"" + b + L"\\src\\locked\" /reset");

    // Wrong type in both directions, without four seconds of retries per file.
    RmTree(b + L"\\dst\\src");
    MakeDirs({b + L"\\dst\\src", b + L"\\dst\\src\\file"});
    WriteFileText(b + L"\\dst\\src\\sub", "a file where a folder belongs", 0);
    {
        Counts c;
        ULONGLONG t0 = GetTickCount64();
        int rc = RunPlan(Operation::Copy, b + L"\\dst", {b + L"\\src"}, c);
        check(rc == 8 && c.errors == 2, "folder<->file clashes: one error each, code 8");
        check(GetTickCount64() - t0 < 1500, "  and no pointless retries");
        check(Exists(b + L"\\dst\\src\\locked\\a.txt"), "  the rest is copied");
        check(ReadText(b + L"\\dst\\src\\sub") == "a file where a folder belongs",
              "  the clashing file is untouched");
    }
    {
        Counts c;
        int rc = RunPlan(Operation::Copy, b + L"\\dst", {b + L"\\src\\gone.txt"}, c);
        check(rc == 8 && c.errors == 1, "selected file that vanished: reported, code 8");
    }
    RmTree(b);
}

static void TestSameNames() {
    printf("Same names from different folders:\n");
    std::wstring b = g_root + L"\\names";
    RmTree(b);
    const std::wstring A = L"\\K\x00C4LTE.jpg", a = L"\\k\x00E4lte.jpg";
    MakeDirs({b, b + L"\\1", b + L"\\2", b + L"\\3", b + L"\\1\\d.v1", b + L"\\2\\d.v1",
              b + L"\\dst"});
    WriteFileText(b + L"\\1\\x.jpg", "one", 0);
    WriteFileText(b + L"\\2\\x.jpg", "two", 0);
    WriteFileText(b + L"\\3\\X (2).jpg", "real two", 0);
    WriteFileText(b + L"\\1" + A, "upper", 0);
    WriteFileText(b + L"\\2" + a, "lower", 0);
    WriteFileText(b + L"\\1\\d.v1\\f", "d1", 0);
    WriteFileText(b + L"\\2\\d.v1\\f", "d2", 0);
    const std::vector<std::wstring> all{
        b + L"\\1\\x.jpg", b + L"\\2\\x.jpg", b + L"\\3\\X (2).jpg", b + L"\\1" + A,
        b + L"\\2" + a, b + L"\\1\\d.v1", b + L"\\2\\d.v1", b + L"\\1\\x.jpg"};
    {
        auto jobs = PlanJobs(Operation::Copy, b + L"\\dst", all);
        KeepSameNamesApart(jobs);
        ScanResult s = ScanJobs(jobs);
        Counts c;
        RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
        check(s.lonelyFiles == 7 && c.files == 7, "scan and copy agree on 7 files");
        Counts again;
        RunPlan(Operation::Copy, b + L"\\dst", all, again);
        check(again.files == 0 && again.skips == 7, "repeating the copy adds nothing");
    }
    RmTree(b + L"\\dst");
    MakeDirs({b + L"\\dst"});
    Counts c;
    int rc = RunPlan(Operation::Move, b + L"\\dst", all, c);
    const std::wstring d = b + L"\\dst";
    check(rc == 1 && c.errors == 0, "move succeeds");
    check(ReadText(d + L"\\x.jpg") == "one" && ReadText(d + L"\\x (3).jpg") == "two" &&
              ReadText(d + L"\\X (2).jpg") == "real two",
          "all three x.jpg survive, a real \"(2)\" keeps its name");
    check(ReadText(d + A) == "upper" && ReadText(d + L"\\k\x00E4lte (2).jpg") == "lower",
          "names differing only in the case of an umlaut are kept apart");
    check(ReadText(d + L"\\d.v1\\f") == "d1" && ReadText(d + L"\\d.v1 (2)\\f") == "d2",
          "two folders of one name are not merged");
    RmTree(b);
}

static void TestDriveRoot() {
    printf("Drive roots:\n");
    std::wstring b = g_root + L"\\root";
    RmTree(b);
    MakeDirs({b, b + L"\\drv", b + L"\\drv\\sub", b + L"\\drv\\System Volume Information",
              b + L"\\in", b + L"\\in\\tree", b + L"\\dst"});
    WriteFileText(b + L"\\drv\\r.txt", "root file", 0);
    WriteFileText(b + L"\\drv\\sub\\s.txt", "sub file", 0);
    WriteFileText(b + L"\\drv\\System Volume Information\\own", "x", 0);
    WriteFileText(b + L"\\in\\l.txt", "loose", 0);
    WriteFileText(b + L"\\in\\tree\\t.txt", "tree", 0);
    wchar_t drv[] = L"?:";
    for (wchar_t l = L'Z'; l > L'F'; --l)
        if (!(GetLogicalDrives() & (1u << (l - L'A')))) { drv[0] = l; break; }
    if (drv[0] == L'?' || !DefineDosDeviceW(0, drv, (b + L"\\drv").c_str())) {
        check(false, "(setup) no free drive letter");
        return;
    }
    const std::wstring X = std::wstring(drv) + L"\\";
    {
        Counts c;
        int rc = RunPlan(Operation::Copy, X, {b + L"\\in\\l.txt", b + L"\\in\\tree"}, c);
        check(rc == 1 && c.errors == 0 && Exists(b + L"\\drv\\l.txt") &&
                  Exists(b + L"\\drv\\tree\\t.txt"),
              "file and folder INTO a drive root");
    }
    {
        Counts c;
        int rc = RunPlan(Operation::Copy, b + L"\\dst", {X + L"r.txt", X + L"sub"}, c);
        check(rc == 1 && c.errors == 0 && Exists(b + L"\\dst\\r.txt") &&
                  Exists(b + L"\\dst\\sub\\s.txt"),
              "file and folder OUT OF a drive root");
    }
    {
        auto jobs = PlanJobs(Operation::Copy, b + L"\\dst", {X});
        ScanResult s = ScanJobs(jobs);
        Counts c;
        int rc = RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
        const std::wstring d = b + L"\\dst\\" + drv[0];
        check(rc == 1 && Exists(d + L"\\r.txt") && Exists(d + L"\\sub\\s.txt"),
              "a whole drive lands in a folder named after its letter");
        check(s.lonelyFiles == c.files && !Exists(d + L"\\System Volume Information"),
              "  Windows' own folders are skipped by scan and copy");
        check(!(GetFileAttributesW(d.c_str()) &
                (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)),
              "  and the folder is not hidden");
    }
    {
        auto jobs = PlanJobs(Operation::Copy, X, {X + L"sub"}, L"Copy");
        check(jobs.size() == 1 && jobs[0].dstDir == X + L"sub - Copy",
              "pasting into the same root makes a renamed copy");
        // The same folder under its real path and under the drive letter.
        check(CheckJobs(PlanJobs(Operation::Copy, X + L"sub", {b + L"\\drv"}), false)
                      .problem == PlanProblem::TargetInsideSource,
              "a destination inside the source is recognised through a drive letter");
    }
    DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_EXACT_MATCH_ON_REMOVE, drv,
                     (b + L"\\drv").c_str());
    RmTree(b);
}

static void TestDeepTree() {
    printf("Tree deeper than the recursion cap:\n");
    std::wstring b = g_root + L"\\deep";
    MakeDirs({b, b + L"\\src"});
    const std::wstring tail = L"\\d";
    const int levels = kMaxTreeDepth + 100;
    std::wstring p = Ext(b + L"\\src");
    for (int i = 0; i < levels; ++i) CreateDirectoryW((p += tail).c_str(), nullptr);
    WriteFileText(p + L"\\f.txt", "bottom", 0);
    WriteFileText(b + L"\\src\\top.txt", "top", 0);
    auto jobs = PlanJobs(Operation::Copy, b + L"\\dst", {b + L"\\src"});
    ScanJobs(jobs);
    Counts c;
    int rc = RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
    check(rc == 8 && c.errors == 1, "stops with an error instead of a stack overflow");
    check(Exists(b + L"\\dst\\src\\top.txt"), "  everything above the cap is copied");
    for (const wchar_t* side : {L"\\src", L"\\dst\\src"}) {
        std::wstring d = Ext(b + side);
        const size_t base = d.size();
        for (int i = 0; i < levels; ++i) d += tail;
        DeleteFileW((d + L"\\f.txt").c_str());
        for (; d.size() > base; d.resize(d.size() - tail.size()))
            RemoveDirectoryW(d.c_str());
    }
    RmTree(b);
}

static void TestStreams() {
    printf("Named streams:\n");
    std::wstring b = g_root + L"\\ads";
    RmTree(b);
    MakeDirs({b, b + L"\\src"});
    WriteFilled(b + L"\\src\\big.bin", 40ull << 20, 0x5A, 0);
    WriteFileText(b + L"\\src\\big.bin:Zone.Identifier", "ZoneId=3", 0);
    Counts c;
    RunPlan(Operation::Copy, b + L"\\dst", {b + L"\\src"}, c);
    check(ReadText(b + L"\\dst\\src\\big.bin:Zone.Identifier") == "ZoneId=3",
          "a big file keeps its named streams");
    check(SizeOf(b + L"\\dst\\src\\big.bin") == (40ull << 20) && c.bytes == (40ull << 20),
          "  size and progress are exact");
    RmTree(b);
}

static void TestLinkRoot() {
    printf("A selected junction:\n");
    std::wstring b = g_root + L"\\linkroot";
    RmTree(b);
    MakeDirs({b, b + L"\\real", b + L"\\real\\sub", b + L"\\dst"});
    WriteFileText(b + L"\\real\\a.txt", "a", 0);
    WriteFileText(b + L"\\real\\sub\\b.txt", "b", 0);
    Shell(L"mklink /J \"" + b + L"\\link\" \"" + b + L"\\real\"");
    const std::wstring d = b + L"\\dst\\link";
    {
        Counts c;
        int rc = RunPlan(Operation::Copy, b + L"\\dst", {b + L"\\link"}, c);
        check(rc == 1 && c.errors == 0 && IsDir(d) &&
                  !(GetFileAttributesW(d.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) &&
                  ReadText(d + L"\\sub\\b.txt") == "b",
              "copy creates a real folder with the contents");
    }
    {
        // The destination exists, so this is not a rename of the link.
        Counts skipping;
        int rc = RunPlan(Operation::Move, b + L"\\dst", {b + L"\\link"}, skipping);
        check(rc == 0 && Exists(b + L"\\link"), "move that skips files keeps the link");
        WriteFileText(b + L"\\dst\\link\\a.txt", "older", -5);
        WriteFileText(b + L"\\dst\\link\\sub\\b.txt", "older", -5);
        Counts c;
        rc = RunPlan(Operation::Move, b + L"\\dst", {b + L"\\link"}, c);
        check(rc == 1 && !Exists(b + L"\\link"), "complete move removes the link");
        check(ReadText(b + L"\\real\\a.txt") == "a" &&
                  ReadText(b + L"\\real\\sub\\b.txt") == "b" && ReadText(d + L"\\a.txt") == "a",
              "  the folder it pointed at keeps its files");
    }
    // What the old code left behind: a destination that is a link back.
    MakeDirs({b + L"\\old"});
    Shell(L"mklink /J \"" + b + L"\\old\\real\" \"" + b + L"\\real\"");
    check(CheckJobs(PlanJobs(Operation::Copy, b + L"\\old", {b + L"\\real"}), false)
                  .problem == PlanProblem::TargetInsideSource,
          "a destination that links back to the source is refused");
    RemoveDirectoryW((b + L"\\old\\real").c_str());
    RmTree(b);
}

static void TestLinkRenameWithExclusions() {
    printf("Move of a junction while folders are excluded:\n");
    std::wstring b = g_root + L"\\linkexclude";
    RmTree(b);
    MakeDirs({b, b + L"\\t", b + L"\\dst", b + L"\\plain"});
    Shell(L"mklink /J \"" + b + L"\\j\" \"" + b + L"\\t\"");
    SetExcludedDirs({L"Saved"});
    auto link = PlanJobs(Operation::Move, b + L"\\dst", {b + L"\\j"}, L"Copy");
    auto folder = PlanJobs(Operation::Move, b + L"\\dst", {b + L"\\plain"}, L"Copy");
    check(TryQuickRenameMove(link[0]) && Exists(b + L"\\dst\\j"), "the link is renamed");
    check(!TryQuickRenameMove(folder[0]), "  a folder is not");
    SetExcludedDirs({});
    Shell(L"rd \"" + b + L"\\dst\\j\"");
    RmTree(b);
}

static void TestReadonlyDirs() {
    printf("Moving read-only folders:\n");
    std::wstring b = g_root + L"\\rodirs";
    RmTree(b);
    MakeDirs({b, b + L"\\src", b + L"\\src\\empty", b + L"\\src\\kept", b + L"\\dst",
              b + L"\\dst\\src", b + L"\\dst\\src\\kept"});
    WriteFileText(b + L"\\src\\kept\\newer-there.txt", "old", -5);
    WriteFileText(b + L"\\dst\\src\\kept\\newer-there.txt", "new", 0);
    SetFileAttributesW((b + L"\\src\\empty").c_str(), FILE_ATTRIBUTE_READONLY);
    SetFileAttributesW((b + L"\\src\\kept").c_str(), FILE_ATTRIBUTE_READONLY);
    Counts c;
    RunNativeJobs(Operation::Move, PlanJobs(Operation::Move, b + L"\\dst", {b + L"\\src"}),
                  Conflict::ReplaceIfNewer, c.Sink());
    check(!Exists(b + L"\\src\\empty"), "an emptied read-only folder is removed");
    check(Exists(b + L"\\src\\kept\\newer-there.txt") &&
              (GetFileAttributesW((b + L"\\src\\kept").c_str()) & FILE_ATTRIBUTE_READONLY),
          "one that still holds a skipped file stays, attribute included");
    RmTree(b);
}

static void TestCheckJobs() {
    printf("Plans that are refused:\n");
    std::wstring b = g_root + L"\\plan";
    RmTree(b);
    MakeDirs({b, b + L"\\a", b + L"\\a\\a", b + L"\\a\\sub", b + L"\\ab", b + L"\\o",
              b + L"\\o\\a"});
    WriteFileText(b + L"\\a\\a\\f.txt", "f", 0);
    auto problem = [&](const std::wstring& dest, std::vector<std::wstring> src, bool mirror) {
        return CheckJobs(PlanJobs(Operation::Copy, dest, src), mirror).problem;
    };
    check(problem(b + L"\\a\\sub", {b + L"\\a"}, false) == PlanProblem::TargetInsideSource,
          "folder into its own subfolder");
    check(problem(b + L"\\A\\new\\deeper", {b + L"\\a"}, false) ==
              PlanProblem::TargetInsideSource,
          "  also if that does not exist yet");
    check(problem(b + L"\\ab", {b + L"\\a"}, true) == PlanProblem::None,
          "a folder whose name merely starts the same is fine");
    check(problem(b, {b + L"\\a"}, false) == PlanProblem::None, "a same-folder copy is fine");
    check(problem(b, {b + L"\\a\\a"}, false) == PlanProblem::None &&
              problem(b, {b + L"\\a\\a"}, true) == PlanProblem::SourceInsideTarget,
          "a source inside the destination folder: copy yes, mirror no");
    check(problem(b, {b + L"\\o\\a", b + L"\\a\\a\\f.txt"}, true) ==
              PlanProblem::SourceInsideTarget,
          "  also if another item's purge would hit it");
    MakeDirs({b + L"\\a\\a\\a"});
    check(problem(b, {b + L"\\a\\a"}, false) == PlanProblem::TargetOverSource,
          "  and no copy that would land on its own source");
    check(problem(L"\\\\localhost\\c$\\new", {L"\\\\localhost\\c$"}, false) ==
              PlanProblem::TargetInsideSource,
          "a whole share into itself (needs the admin share)");
    check(PlanJobs(Operation::Copy, b, {b + L"\\ab\\README", b + L"\\ab\\readme"})[0]
                  .files.size() == 2,
          "names differing only in case may be two files");
    check(problem(b + L"\\ab", {b + L"\\a", b + L"\\o\\a"}, true) == PlanProblem::SameTarget,
          "two sources mirrored onto one folder");
    MakeDirs({b + L"\\m", b + L"\\l", b + L"\\t", b + L"\\t\\m", b + L"\\t\\m\\sub"});
    Shell(L"mklink /J \"" + b + L"\\t\\l\" \"" + b + L"\\t\\m\\sub\"");
    check(problem(b + L"\\t", {b + L"\\m", b + L"\\l"}, true) == PlanProblem::SameTarget,
          "  or one into the other through a link at the destination");
    check(PlanJobs(Operation::Move, b, {b + L"\\o\\Ab\\x", b + L"\\o\\ab\\y"}).size() == 2 &&
              PlanJobs(Operation::Move, b, {b + L"\\o\\\u00C4\\x", b + L"\\o\\\u00E4\\y"})
                      .size() == 2,
          "parents differing only in case are not merged");
    RmTree(b);
}

static void TestNestedSelection() {
    printf("A folder selected together with something inside it:\n");
    std::wstring b = g_root + L"\\nested";
    auto setup = [&] {
        RmTree(b);
        MakeDirs({b, b + L"\\a", b + L"\\a\\b", b + L"\\dst"});
        WriteFileText(b + L"\\a\\f.txt", "f", 0);
        WriteFileText(b + L"\\a\\b\\g.txt", "g", 0);
    };
    const std::vector<std::wstring> sel{b + L"\\a", b + L"\\a\\f.txt", b + L"\\a\\b"};
    setup();
    {
        // The same source is up to date in one place and missing in the other.
        CopyFileW((b + L"\\a\\f.txt").c_str(), (b + L"\\dst\\f.txt").c_str(), FALSE);
        MakeDirs({b + L"\\dst\\a"});
        auto jobs = PlanJobs(Operation::Copy, b + L"\\dst", sel);
        SetCollectClasses(true);
        ScanResult s = ScanJobs(jobs);
        SetCollectClasses(false);
        SetCarriedClasses(std::move(s.classes));
        Counts c;
        RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
        SetCarriedClasses({});
        check(ReadText(b + L"\\dst\\a\\f.txt") == "f" && c.files == 3 && c.skips == 1,
              "copy: each destination gets its own verdict");
    }
    setup();
    {
        Counts c;
        int rc = RunPlan(Operation::Move, b + L"\\dst", sel, c);
        check(rc == 1 && c.errors == 0 && Exists(b + L"\\dst\\a\\b\\g.txt") &&
                  !Exists(b + L"\\dst\\b") && !Exists(b + L"\\a"),
              "move: the inner items go along with their folder");
    }
    RmTree(b);
}

// A selected item behind a junction inside a folder that is moved with it.
static void TestNestedThroughLink() {
    printf("A folder selected together with a file behind its junction:\n");
    std::wstring b = g_root + L"\\throughlink";
    for (int existing = 0; existing < 2; ++existing) {
        RmTree(b);
        MakeDirs({b, b + L"\\a", b + L"\\t", b + L"\\dst"});
        if (existing) MakeDirs({b + L"\\dst\\a"});
        WriteFileText(b + L"\\t\\f.txt", "f", 0);
        WriteFileText(b + L"\\a\\own.txt", "o", 0);
        Shell(L"mklink /J \"" + b + L"\\a\\link\" \"" + b + L"\\t\"");
        Counts c;
        int rc = RunPlan(Operation::Move, b + L"\\dst",
                         {b + L"\\a", b + L"\\a\\link\\f.txt"}, c);
        check(rc == 1 && c.errors == 0 && ReadText(b + L"\\dst\\f.txt") == "f" &&
                  Exists(b + L"\\dst\\a\\own.txt"),
              existing ? "arrives (folder merged)" : "arrives (folder renamed)");
    }
    RmTree(b);
}

static void TestSelectedLinkWithContents() {
    printf("A junction selected together with what is behind it:\n");
    std::wstring b = g_root + L"\\linkplus";
    const std::wstring a = b + L"\\a", j = a + L"\\j";
    for (int order = 0; order < 5; ++order) {
        RmTree(b);
        MakeDirs({b, a, b + L"\\t", b + L"\\t\\sub", b + L"\\dst"});
        WriteFileText(b + L"\\t\\f.txt", "f", 0);
        WriteFileText(b + L"\\t\\sub\\s.txt", "s", 0);
        Shell(L"mklink /J \"" + j + L"\" \"" + b + L"\\t\"");
        std::vector<std::wstring> sel = {j, j + L"\\f.txt", j + L"\\sub"};
        if (order & 1) sel = {j + L"\\sub", j + L"\\f.txt", j};
        if (order & 2) sel.push_back(a); // the folder holding the link, too
        if (order == 4) // the same, spelled differently
            sel = {j, b + L"\\A\\J\\f.txt", b + L"\\a\\J\\SUB", b + L"\\A\\j"};
        Counts c;
        int rc = RunPlan(Operation::Move, b + L"\\dst", sel, c);
        check(rc == 1 && c.errors == 0 && ReadText(b + L"\\dst\\f.txt") == "f" &&
                  ReadText(b + L"\\dst\\sub\\s.txt") == "s",
              order == 0   ? "everything arrives, link first"
              : order == 1 ? "  link last"
              : order == 2 ? "  link first, with its parent"
              : order == 3 ? "  link last, with its parent"
                           : "  other spellings, the link listed twice");
        Shell(L"rd \"" + b + L"\\dst\\j\"");
        Shell(L"rd \"" + b + L"\\dst\\a\\j\"");
        Shell(L"rd \"" + j + L"\"");
    }
    RmTree(b);
}

// Only the disk can tell whether two spellings are one folder.
static void TestSelectionSpelling() {
    printf("Selected paths spelled in another case:\n");
    std::wstring b = g_root + L"\\spelling", cs = b + L"\\cs";
    RmTree(b);
    MakeDirs({b, b + L"\\Dir", cs, b + L"\\dst"});
    WriteFileText(b + L"\\Dir\\f.txt", "f", 0);
    check(PlanJobs(Operation::Move, b + L"\\dst", {b + L"\\Dir", b + L"\\dir\\F.TXT"})
                  .size() == 1,
          "a folder takes along what is spelled differently");
    Shell(L"fsutil file setCaseSensitiveInfo \"" + cs + L"\" enable");
    MakeDirs({cs + L"\\D", cs + L"\\d"});
    WriteFileText(cs + L"\\d\\f.txt", "f", 0);
    if (Exists(cs + L"\\D\\f.txt")) {
        printf("  [SKIP] this machine cannot make a folder case-sensitive\n");
    } else {
        check(PlanJobs(Operation::Move, b + L"\\dst", {cs + L"\\D", cs + L"\\d\\f.txt"})
                      .size() == 2,
              "  but not from a folder that only looks alike");
    }
    RmTree(b);
}

static void TestSelectedInsideExcluded() {
    printf("Items selected inside a skipped cache folder:\n");
    std::wstring b = g_root + L"\\excluded";
    const std::wstring p = b + L"\\proj";
    RmTree(b);
    MakeDirs({b, p, p + L"\\Saved", p + L"\\Saved\\sub", p + L"\\Content", b + L"\\dst"});
    WriteFileText(p + L"\\Saved\\shot.png", "shot", 0);
    WriteFileText(p + L"\\Saved\\sub\\deep.txt", "deep", 0);
    WriteFileText(p + L"\\Saved\\log.txt", "log", 0);
    WriteFileText(p + L"\\Content\\x.txt", "x", 0);
    const std::vector<std::wstring> sel = {p, p + L"\\Saved\\shot.png",
                                           p + L"\\Saved\\sub",
                                           p + L"\\Content\\x.txt"};
    check(PlanJobs(Operation::Move, b + L"\\dst", sel).size() == 1,
          "without exclusions the folder takes them along");
    SetExcludedDirs({L"Saved"});
    Counts c;
    int rc = RunPlan(Operation::Move, b + L"\\dst", sel, c);
    check(rc == 1 && c.errors == 0 && ReadText(b + L"\\dst\\shot.png") == "shot" &&
              ReadText(b + L"\\dst\\sub\\deep.txt") == "deep",
          "with them they are moved on their own");
    check(Exists(b + L"\\dst\\proj\\Content\\x.txt") && !Exists(b + L"\\dst\\x.txt") &&
              Exists(p + L"\\Saved\\log.txt"),
          "  the rest of the skipped folder stays");
    check(PlanJobs(Operation::Move, b + L"\\dst", {p, p + L"\\Saved"}).size() == 2,
          "  also the skipped folder itself");

    MakeDirs({b + L"\\t"});
    WriteFileText(b + L"\\t\\f.txt", "f", 0);
    MakeDirs({b + L"\\t\\Saved"});
    WriteFileText(b + L"\\t\\Saved\\cache.bin", "cache", 0);
    Shell(L"mklink /J \"" + b + L"\\j\" \"" + b + L"\\t\"");
    Counts l;
    rc = RunPlan(Operation::Move, b + L"\\dst", {b + L"\\j"}, l);
    const DWORD a = GetFileAttributesW((b + L"\\dst\\j").c_str());
    check(rc == 1 && a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT),
          "the engine renames a junction despite exclusions");
    check(l.files == 1, "  and counts what the scan counted");
    SetExcludedDirs({});
    Shell(L"rd \"" + b + L"\\dst\\j\"");
    RmTree(b);
}

// Two links named "A" and "a" in one case-sensitive folder lead elsewhere.
static void TestTwinParentLinks() {
    printf("Two links whose names differ only in case:\n");
    std::wstring b = g_root + L"\\twins";
    const std::wstring P = b + L"\\P";
    RmTree(b);
    MakeDirs({b, P, b + L"\\other", b + L"\\other\\first", b + L"\\x", b + L"\\x\\n",
              b + L"\\x\\n\\sub", b + L"\\x\\n\\sub\\deep"});
    Shell(L"fsutil file setCaseSensitiveInfo \"" + P + L"\" enable");
    Shell(L"mklink /J \"" + P + L"\\A\" \"" + b + L"\\other\"");
    Shell(L"mklink /J \"" + P + L"\\a\" \"" + b + L"\\x\\n\"");
    if (!Exists(P + L"\\A\\first") || !Exists(P + L"\\a\\sub")) {
        printf("  [SKIP] this machine cannot make a folder case-sensitive\n");
    } else {
        auto jobs = PlanJobs(Operation::Copy, b + L"\\x\\n\\sub\\deep",
                             {P + L"\\A\\first", P + L"\\a\\sub"}, L"Copy");
        check(CheckJobs(jobs, false).problem == PlanProblem::TargetInsideSource,
              "the second one is resolved on its own");
    }
    Shell(L"rd \"" + P + L"\\A\"");
    Shell(L"rd \"" + P + L"\\a\"");
    RmTree(b);
}

static void TestUnknownSourceRoot() {
    printf("Move of a folder whose attributes cannot be read:\n");
    std::wstring b = g_root + L"\\unknownroot", p = b + L"\\p", j = p + L"\\j";
    RmTree(b);
    MakeDirs({b, p, b + L"\\t", b + L"\\dst", b + L"\\dst\\j"});
    WriteFileText(b + L"\\t\\f.txt", "f", 0);
    Shell(L"mklink /J \"" + j + L"\" \"" + b + L"\\t\"");
    auto jobs = PlanJobs(Operation::Move, b + L"\\dst", {j}, L"Copy");
    Shell(L"icacls \"" + j + L"\" /L /deny *S-1-1-0:(RA)");
    Shell(L"icacls \"" + p + L"\" /deny *S-1-1-0:(RD)");
    if (GetFileAttributesW(j.c_str()) != INVALID_FILE_ATTRIBUTES ||
        !Exists(j + L"\\f.txt")) {
        printf("  [SKIP] this machine cannot hide the junction's attributes\n");
    } else {
        Counts c;
        int rc = RunNativeJobs(Operation::Move, jobs, Conflict::Replace, c.Sink());
        check(rc == 8 && Exists(b + L"\\t\\f.txt"),
              "is reported, the files behind it stay");
    }
    Shell(L"icacls \"" + p + L"\" /remove:d *S-1-1-0");
    Shell(L"icacls \"" + j + L"\" /L /remove:d *S-1-1-0");
    Shell(L"rd \"" + j + L"\"");
    RmTree(b);
}

// Two files whose names differ only in case, one of them up to date.
static void TestCaseSensitiveFolder() {
    printf("Case-sensitive folders, carried verdicts:\n");
    std::wstring b = g_root + L"\\casesens";
    for (const wchar_t* have : {L"a.txt", L"A.txt"}) {
        RmTree(b);
        MakeDirs({b, b + L"\\src", b + L"\\dst", b + L"\\dst\\src"});
        for (const wchar_t* d : {L"\\src", L"\\dst\\src"})
            Shell(L"fsutil file setCaseSensitiveInfo \"" + b + d + L"\" enable");
        WriteFileText(b + L"\\src\\a.txt", "one", 0);
        WriteFileText(b + L"\\src\\A.txt", "two", 0);
        if (ReadText(b + L"\\src\\a.txt") != "one") {
            printf("  [SKIP] this machine cannot make a folder case-sensitive\n");
            break;
        }
        CopyFileW((b + L"\\src\\" + have).c_str(), (b + L"\\dst\\src\\" + have).c_str(),
                  FALSE);
        auto jobs = PlanJobs(Operation::Copy, b + L"\\dst", {b + L"\\src"});
        SetCollectClasses(true);
        ScanResult s = ScanJobs(jobs);
        SetCollectClasses(false);
        SetCarriedClasses(std::move(s.classes));
        Counts c;
        RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
        SetCarriedClasses({});
        check(c.files == 1 && c.skips == 1 && ReadText(b + L"\\dst\\src\\a.txt") == "one" &&
                  ReadText(b + L"\\dst\\src\\A.txt") == "two",
              "the missing one of the pair is copied");
    }
    RmTree(b);
}

static void TestPathHelpers() {
    printf("Path helpers:\n");
    check(acutil::ExtLongPath(L"X:\\\\a\\\\\\b") == L"\\\\?\\X:\\a\\b" &&
              acutil::ExtLongPath(L"\\\\s\\c$\\\\x") == L"\\\\?\\UNC\\s\\c$\\x" &&
              acutil::ExtLongPath(L"\\\\?\\X:\\\\a") == L"\\\\?\\X:\\a" &&
              acutil::ExtLongPath(L"X:\\") == L"\\\\?\\X:\\",
          "doubled separators collapse behind the prefix");
    check(acutil::LowerCopy(L"\x00C4 Bild.JPG") == acutil::LowerCopy(L"\x00E4 bild.jpg"),
          "umlauts fold like NTFS folds them");
    check(acutil::LowerCopy(L"\x2126") != acutil::LowerCopy(L"\x03C9"),
          "characters NTFS keeps apart stay apart");
}

// ---- folder listings and the shared pool ------------------------------------

// In a case-sensitive folder a listed "Readme" says nothing about "README".
static void TestListingCaseSensitive() {
    printf("Folder listing in a case-sensitive folder:\n");
    std::wstring b = g_root + L"\\listcase";
    RmTree(b);
    MakeDirs({b, b + L"\\src", b + L"\\dst"});
    Shell(L"fsutil file setCaseSensitiveInfo \"" + b + L"\\dst\" enable");
    std::vector<std::wstring> sel;
    for (const wchar_t* n : {L"README", L"b", L"c", L"d"}) {
        sel.push_back(b + L"\\src\\" + n);
        WriteFileText(sel.back(), "text", 0);
    }
    CopyFileW(sel[0].c_str(), (b + L"\\dst\\Readme").c_str(), FALSE);
    if (Exists(b + L"\\dst\\README")) {
        printf("  [SKIP] this machine cannot make a folder case-sensitive\n");
    } else {
        Counts c;
        RunPlan(Operation::Copy, b + L"\\dst", sel, c);
        check(c.files == 4 && c.skips == 0 && Exists(b + L"\\dst\\README") &&
                  Exists(b + L"\\dst\\Readme"),
              "the other spelling is not taken for the file");
    }
    DirListing stop(b + L"\\src", 4, [] { return true; });
    DirListing::Entry e;
    check(!stop.Find(b + L"\\src\\b", e), "a cancelled listing finds nothing");

    MakeDirs({b + L"\\links"});
    for (int i = 0; i < 5; ++i)
        Shell(L"mklink /J \"" + b + L"\\links\\" + std::to_wstring(i) + L"\" \"" + b +
              L"\\src\"");
    int asked = 0; // "." and ".." come first, then the links
    DirListing links(b + L"\\links", 5, [&asked] { return ++asked >= 3; });
    links.Find(b + L"\\links\\0", e);
    check(asked == 3, "  also while it passes over links");
    for (int i = 0; i < 5; ++i)
        Shell(L"rd \"" + b + L"\\links\\" + std::to_wstring(i) + L"\"");
    RmTree(b);
}

static void TestDirListing() {
    printf("Folder listing gives the same verdicts as single queries:\n");
    std::wstring b = g_root + L"\\listing";
    RmTree(b);
    MakeDirs({b, b + L"\\src", b + L"\\dst", b + L"\\dst\\src"});
    const std::wstring S = b + L"\\src\\", D = b + L"\\dst\\src\\";
    const char* text[] = {"a", "bb", "ccc"};
    std::vector<std::wstring> names;
    for (int i = 0; i < 300; ++i) {
        const std::wstring n = L"\x00C4 file " + std::to_wstring(i) + L".TXT";
        names.push_back(n);
        WriteFileText(S + n, text[i % 3], -(i % 5) * 3);
        // Missing, identical, differing in size, older, newer; other case.
        if (i % 4)
            WriteFileText(D + (i % 2 ? n : L"\x00E4 FILE " + std::to_wstring(i) + L".txt"),
                          text[(i / 4) % 3], -((i / 7) % 5) * 3);
    }
    WriteFileText(S + L"folder-there", "x", 0);
    MakeDirs({D + L"folder-there"});
    WriteFileText(S + L"a very long name.dat", "x", 0);
    WriteFileText(D + L"a very long name.dat", "x", 0);
    names.push_back(L"folder-there");
    names.push_back(L"a very long name.dat");
    names.push_back(L"AVERYL~1.DAT"); // short name: never in a listing
    DirListing listing(b + L"\\dst\\src", names.size()), tooFew(b + L"\\dst\\src", 1),
        gone(b + L"\\nothing", 500);
    int differ = 0, hits = 0;
    int seen[4]{};
    for (const auto& n : names) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW((S + n).c_str(), GetFileExInfoStandard, &fa)) continue;
        unsigned long long a = 0, c = 0, d = 0, e = 0;
        DirListing::Entry entry;
        hits += listing.Find(D + n, entry);
        const FileClass want = ClassifyFile(D + n, fa.nFileSizeLow, fa.ftLastWriteTime, a);
        ++seen[(int)want];
        differ += ClassifyFile(&listing, D + n, fa.nFileSizeLow, fa.ftLastWriteTime, c) != want ||
                  a != c;
        differ += ClassifyFile(&tooFew, D + n, fa.nFileSizeLow, fa.ftLastWriteTime, d) != want;
        differ += ClassifyFile(&gone, D + n, fa.nFileSizeLow, fa.ftLastWriteTime, e) != want;
    }
    check(differ == 0, "all four classes, umlauts, a folder, a short name");
    // Other spellings are not answered from the listing: 150 exact names exist.
    check(seen[0] > 20 && seen[1] > 5 && seen[2] > 20 && seen[3] > 20 && hits >= 151,
          "  every class occurs and the listing was used");
    // Files that appear after the listing was read must still be found.
    WriteFileText(D + names[0], text[0], 0);
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    GetFileAttributesExW((S + names[0]).c_str(), GetFileExInfoStandard, &fa);
    unsigned long long ds = 0;
    check(ClassifyFile(&listing, D + names[0], fa.nFileSizeLow, fa.ftLastWriteTime, ds) !=
              FileClass::Lonely,
          "a file missing from the listing is asked for by name");
    RmTree(b);
}

static void TestManyJobs() {
    printf("Many selected items in one run:\n");
    std::wstring b = g_root + L"\\jobs";
    RmTree(b);
    MakeDirs({b, b + L"\\src", b + L"\\dst", b + L"\\dst\\d5"});
    std::vector<std::wstring> sel;
    for (int i = 0; i < 30; ++i) {
        const std::wstring d = b + L"\\src\\d" + std::to_wstring(i);
        MakeDirs({d, d + L"\\sub", d + L"\\empty"});
        for (int f = 0; f < 5; ++f)
            WriteFileText(d + L"\\sub\\" + std::to_wstring(f), "12345", 0);
        sel.push_back(d);
    }
    for (int i = 0; i < 300; ++i) {
        sel.push_back(b + L"\\src\\f" + std::to_wstring(i));
        WriteFileText(sel.back(), "123", 0);
    }
    WriteFilled(b + L"\\src\\big", 40ull << 20, 0x5A, 0);
    sel.push_back(b + L"\\src\\big");
    {
        auto jobs = PlanJobs(Operation::Copy, b + L"\\dst", sel);
        ScanResult s = ScanJobs(jobs);
        Counts c;
        int rc = RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, c.Sink());
        check(rc == 1 && c.errors == 0 && s.lonelyFiles == 451 && c.files == 451 &&
                  s.lonelyBytes == c.bytes,
              "copy: scan and engine agree on files and bytes");
        check(SizeOf(b + L"\\dst\\big") == (40ull << 20) && IsDir(b + L"\\dst\\d29\\empty"),
              "  big file and empty folders included");
        Counts again;
        rc = RunNativeJobs(Operation::Copy, jobs, Conflict::Replace, again.Sink());
        check(rc == 0 && again.skips == 451, "copying again skips everything");
    }
    {
        // Existing targets, so nothing is a plain rename; one file can't go.
        for (int i = 0; i < 30; ++i)
            for (int f = 0; f < 5; ++f)
                WriteFileText(b + L"\\dst\\d" + std::to_wstring(i) + L"\\sub\\" +
                                  std::to_wstring(f), "old", -5);
        HANDLE h = CreateFileW((b + L"\\src\\d7\\sub\\2").c_str(), GENERIC_READ, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        std::vector<std::wstring> folders(sel.begin(), sel.begin() + 30);
        Counts c;
        int rc = RunPlan(Operation::Move, b + L"\\dst", folders, c);
        CloseHandle(h);
        int left = 0;
        for (const auto& d : folders) left += Exists(d);
        check(rc == 8 && c.errors == 1 && c.files == 149, "move: one locked file, one error");
        check(left == 1 && Exists(b + L"\\src\\d7\\sub\\2") &&
                  !Exists(b + L"\\src\\d7\\empty"),
              "  only that file's folder stays behind");
    }
    RmTree(b);
}

static void TestJobOrder() {
    printf("Items that depend on each other keep their order:\n");
    std::wstring b = g_root + L"\\order";
    // x\n becomes "n - Copy" while y\n goes over x\n. The big file would run last
    // in a shared pool, after the small one has already replaced it.
    RmTree(b);
    MakeDirs({b, b + L"\\x", b + L"\\y", b + L"\\x\\n", b + L"\\y\\n"});
    WriteFilled(b + L"\\x\\n\\f", 40ull << 20, 0x5A, -5);
    WriteFileText(b + L"\\y\\n\\f", "newer", 0);
    Counts c;
    bool ok = RunPlan(Operation::Copy, b + L"\\x", {b + L"\\x\\n", b + L"\\y\\n"}, c) == 1 &&
              SizeOf(b + L"\\x\\n - Copy\\f") == (40ull << 20) &&
              ReadText(b + L"\\x\\n\\f") == "newer";
    check(ok, "a folder is copied before another item overwrites it");

    // The same, with the first folder named through a junction.
    RmTree(b);
    MakeDirs({b, b + L"\\x", b + L"\\y", b + L"\\links", b + L"\\x\\n", b + L"\\y\\n"});
    WriteFilled(b + L"\\x\\n\\f", 40ull << 20, 0x5A, -5);
    WriteFileText(b + L"\\y\\n\\f", "newer", 0);
    Shell(L"mklink /J \"" + b + L"\\links\\backup\" \"" + b + L"\\x\\n\"");
    Counts j;
    check(RunPlan(Operation::Copy, b + L"\\x", {b + L"\\links\\backup", b + L"\\y\\n"}, j) == 1 &&
              SizeOf(b + L"\\x\\backup\\f") == (40ull << 20) &&
              ReadText(b + L"\\x\\n\\f") == "newer",
          "  also if a junction names what is overwritten");
    Shell(L"rd \"" + b + L"\\links\\backup\"");

    // And through one of two junctions "A" and "a" in a case-sensitive folder.
    RmTree(b);
    const std::wstring P = b + L"\\P", out = b + L"\\out";
    MakeDirs({b, P, b + L"\\other", b + L"\\other\\first", out, out + L"\\n",
              out + L"\\n\\backup", b + L"\\y", b + L"\\y\\n", b + L"\\y\\n\\backup"});
    Shell(L"fsutil file setCaseSensitiveInfo \"" + P + L"\" enable");
    Shell(L"mklink /J \"" + P + L"\\A\" \"" + b + L"\\other\"");
    Shell(L"mklink /J \"" + P + L"\\a\" \"" + out + L"\\n\"");
    WriteFilled(out + L"\\n\\backup\\f", 40ull << 20, 0x5A, -5);
    WriteFileText(b + L"\\y\\n\\backup\\f", "newer", 0);
    if (!Exists(P + L"\\A\\first") || !Exists(P + L"\\a\\backup")) {
        printf("  [SKIP] this machine cannot make a folder case-sensitive\n");
    } else {
        Counts k;
        check(RunPlan(Operation::Copy, out,
                      {P + L"\\A\\first", P + L"\\a\\backup", b + L"\\y\\n"}, k) == 1 &&
                  SizeOf(out + L"\\backup\\f") == (40ull << 20) &&
                  ReadText(out + L"\\n\\backup\\f") == "newer",
              "  also if two junctions differ only in case");
    }
    Shell(L"rd \"" + P + L"\\A\"");
    Shell(L"rd \"" + P + L"\\a\"");
    RmTree(b);
}

int wmain() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    g_root = std::wstring(tmp) + L"acp_native";
    RmTree(g_root);
    CreateDirectoryW(g_root.c_str(), nullptr);

    RunPolicy(Conflict::Replace, "policy Replace", "SRC-NEW", "SRC-OLD", 1);
    RunPolicy(Conflict::ReplaceIfNewer, "policy ReplaceIfNewer", "SRC-NEW",
              "DEST-NEWER-DATA", 2);
    RunPolicy(Conflict::Skip, "policy Skip", "DEST-OLD-DATA", "DEST-NEWER-DATA", 3);
    TestTreeCopy();
    TestMove();
    TestJunction();
    TestBigFile();
    TestReadonlyDest();
    TestCancel();
    TestSameFolderCopy();
    TestLongPaths();
    TestExcludeDirs();
    TestCarriedClasses();
    TestFileDecisions();
    TestRenamePlanner();
    TestAdjustForDecisions();
    TestConflictItems();
    TestPathHelpers();
    TestNestedSelection();
    TestNestedThroughLink();
    TestSelectedLinkWithContents();
    TestSelectionSpelling();
    TestSelectedInsideExcluded();
    TestTwinParentLinks();
    TestUnknownSourceRoot();
    TestCaseSensitiveFolder();
    TestCheckJobs();
    TestFailuresCount();
    TestSameNames();
    TestDriveRoot();
    TestDeepTree();
    TestStreams();
    TestLinkRoot();
    TestReadonlyDirs();
    TestDirListing();
    TestListingCaseSensitive();
    TestManyJobs();
    TestJobOrder();
    TestLinkRenameWithExclusions();

    RmTree(g_root);
    printf(g_fail ? "\n%d FAILED\n" : "\nALL PASS\n", g_fail);
    return g_fail ? 1 : 0;
}
