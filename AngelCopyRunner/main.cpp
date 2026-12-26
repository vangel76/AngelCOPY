// AngelCopyRunner.exe
//
// The worker process AngelCOPY spawns to perform a transfer with
// robocopy /MT:64. Kept separate from the shell-extension DLL so a hang or
// crash here never destabilizes Explorer.
//
// Usage:
//   AngelCopyRunner.exe [--console] <copy|move|sync> <destDir> <src1> [src2 ...]
//   AngelCopyRunner.exe [--console] <copy|move|sync> <destDir> @<listFile>
//   AngelCopyRunner.exe [--console] delete <src...|@listFile>
//
// sync = mirror: copy source folders onto the destination, then permanently
// delete everything under the mirrored trees that does not exist in the
// source. Prompts first (GUI) / requires ANGELCOPY_CONFIRM_DELETE=1 (console).
//
// Default: shows a native progress dialog (percentage, speed, ETA, cancel).
// --console: plain text output, no window (used by automated tests).
//
// <listFile> is a UTF-16LE (BOM) text file, one source path per line. The DLL
// writes one to avoid the command-line length limit when many items are moved.

#include "Robocopy.h"
#include "NativeCopy.h"
#include "Mirror.h"
#include "ProgressUI.h"
#include "ConflictUI.h"
#include "CompareUI.h"
#include "ConfirmUI.h"
#include "Delete.h"
#include "PropsUI.h"
#include "../shared/Localize.h"
#include "../shared/Util.h"

#include <windows.h>
#include <algorithm>
#include <string>
#include <vector>
#include <cstdio>

using namespace angelcopy;

namespace {

std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Read a UTF-16LE source list (one path per line). Returns false on I/O error.
bool ReadListFile(const std::wstring& path, std::vector<std::wstring>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    std::wstring text;
    char buf[4096];
    DWORD read = 0;
    std::string raw;
    while (ReadFile(h, buf, sizeof(buf), &read, nullptr) && read > 0)
        raw.append(buf, read);
    CloseHandle(h);

    // Interpret as UTF-16LE; skip a leading BOM if present.
    const wchar_t* w = reinterpret_cast<const wchar_t*>(raw.data());
    size_t wlen = raw.size() / sizeof(wchar_t);
    size_t start = (wlen && w[0] == 0xFEFF) ? 1 : 0;
    text.assign(w + start, wlen - start);

    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find(L'\n', pos);
        std::wstring line =
            Trim(text.substr(pos, nl == std::wstring::npos ? std::wstring::npos
                                                           : nl - pos));
        if (!line.empty()) out.push_back(line);
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }
    return true;
}

// Free space available to this caller on the volume holding `dir` (quota-aware:
// uses FreeBytesAvailableToCaller, not the volume total). Returns false if the
// query fails — a network share that reports nothing must not block the copy.
bool FreeSpaceAt(const std::wstring& dir, unsigned long long& freeBytes) {
    ULARGE_INTEGER avail{};
    if (!GetDiskFreeSpaceExW(dir.c_str(), &avail, nullptr, nullptr)) return false;
    freeBytes = avail.QuadPart;
    return true;
}

// Warn (GUI) if the destination looks too small for `need` bytes (what the
// chosen policy/decisions will write — NeededSpaceFor + AdjustForDecisions).
// Advisory: returns false only if the user cancels at the warning. A failed or
// unavailable free-space query, or a copy that fits, returns true silently.
bool SpaceOkOrConfirmed(const std::wstring& dest, unsigned long long need) {
    if (need == 0) return true;
    unsigned long long freeBytes = 0;
    if (!FreeSpaceAt(dest, freeBytes)) return true; // can't tell -> don't block
    if (need <= freeBytes) return true;
    return AskSpaceWarning(need, freeBytes);
}

int Usage() {
    fwprintf(stderr,
             L"Usage: AngelCopyRunner [--console] <copy|move|sync> <destDir> "
             L"<src...|@listfile>\n"
             L"       AngelCopyRunner [--console] delete <src...|@listfile>\n"
             L"       AngelCopyRunner [--console] props <src...|@listfile>\n");
    return 2;
}

// Per-image compare flow, entered from the conflict prompt's "Compare images
// one by one" button. Image conflicts are decided one at a time; whatever is
// left undecided (non-image conflicts, when "do the same for all" was never
// ticked) gets the ordinary all-at-once prompt for just that rest. On success
// the decisions are installed for the engine and `policy` covers every
// conflict without a decision. Returns false when the user cancelled.
bool DecideEachImage(Operation op, const std::vector<RoboJob>& jobs,
                     const ScanResult& scan, Conflict& policy) {
    RenamePlanner renamer(jobs);
    std::unordered_map<std::wstring, FileDecision> decisions;
    CompareOutcome o = AskCompareImages(scan.conflictItems, renamer, decisions);
    if (o.cancelled) return false;
    // Everything decided: Replace only reaches files that started to
    // conflict after the scan — the same default as "no conflicts found".
    policy = o.restDecided ? o.restPolicy : Conflict::Replace;
    if (!o.restDecided) {
        unsigned long long restCount = 0;
        std::vector<std::wstring> rest;
        for (const ConflictItem& c : scan.conflictItems) {
            if (decisions.count(c.dst)) continue;
            ++restCount;
            if (rest.size() < 500) rest.push_back(c.dst);
        }
        if (restCount) {
            bool cancelled = false;
            policy = AskConflict(op, restCount, rest, cancelled);
            if (cancelled) return false;
        }
    }
    SetFileDecisions(std::move(decisions));
    return true;
}

// Collect sources from either an @listfile or the remaining argv entries.
bool CollectSources(int argc, wchar_t** argv, int first,
                    std::vector<std::wstring>& sources) {
    if (argv[first][0] == L'@') {
        const wchar_t* listPath = argv[first] + 1;
        if (!ReadListFile(listPath, sources)) {
            fwprintf(stderr, L"[AngelCOPY] cannot read list file: %s\n", listPath);
            return false;
        }
        DeleteFileW(listPath); // consume the temp list written by the shell ext
    } else {
        for (int i = first; i < argc; ++i) sources.push_back(argv[i]);
    }
    return true;
}

// Collect + reject an empty set — every op needs at least one item.
bool CollectOrFail(int argc, wchar_t** argv, int first,
                   std::vector<std::wstring>& sources) {
    if (!CollectSources(argc, argv, first, sources)) return false;
    if (sources.empty()) {
        fwprintf(stderr, L"[AngelCOPY] no items\n");
        return false;
    }
    return true;
}

// THE console-mode opt-in for anything irreversible (delete, mirror purge):
// headless runs cannot prompt, so they must not destroy without this.
bool ConsoleDeleteOptIn() {
    return GetEnvironmentVariableW(L"ANGELCOPY_CONFIRM_DELETE", nullptr, 0) != 0;
}

// Refuse a plan that would destroy data or never end (see CheckJobs).
bool PlanOk(const std::vector<RoboJob>& jobs, bool mirror, bool consoleMode) {
    const PlanIssue issue = CheckJobs(jobs, mirror);
    loc::S id;
    switch (issue.problem) {
    case PlanProblem::TargetInsideSource: id = loc::S::PlanTargetInSource; break;
    case PlanProblem::TargetOverSource:   id = loc::S::PlanTargetOverSource; break;
    case PlanProblem::SourceInsideTarget: id = loc::S::PlanSourceInTarget; break;
    case PlanProblem::SameTarget:         id = loc::S::PlanSameTarget; break;
    default: return true;
    }
    const std::wstring text = std::wstring(loc::T(id)) + L"\n\n" + issue.path;
    if (consoleMode)
        fwprintf(stderr, L"[AngelCOPY] %s\n", text.c_str());
    else
        MessageBoxW(nullptr, text.c_str(), L"AngelCOPY",
                    MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
    return false;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    // Optional leading --console flag selects headless text mode.
    bool consoleMode = false;
    int base = 1;
    if (argc > 1 && _wcsicmp(argv[1], L"--console") == 0) {
        consoleMode = true;
        base = 2;
    }
    if (argc - base < 2) return Usage();

    // ---- delete: no destination argument ----
    if (_wcsicmp(argv[base], L"delete") == 0) {
        std::vector<std::wstring> targets;
        if (!CollectOrFail(argc, argv, base + 1, targets)) return 3;

        if (consoleMode) {
            DeleteScan scan = ScanDelete(targets);
            // Headless: no prompt is possible, and this is irreversible — so
            // require an explicit opt-in rather than silently deleting.
            if (!ConsoleDeleteOptIn()) {
                fwprintf(stderr,
                         L"[AngelCOPY] refusing to delete %llu files without a "
                         L"prompt.\n           Set ANGELCOPY_CONFIRM_DELETE=1 to "
                         L"confirm in --console mode.\n",
                         scan.files);
                return 3;
            }
            DeleteSink sink;
            sink.onError = [](const std::wstring& m) {
                fwprintf(stderr, L"[AngelCOPY] %s\n", m.c_str());
            };
            int rc = DeleteTargets(targets, sink);
            return rc >= 8 ? rc : 0;
        }

        // GUI: the pre-delete count of a huge tree takes seconds — run it
        // behind the "Preparing" window so the user sees life immediately.
        ScanProgress prog;
        DeleteScan scan;
        if (!RunScanWithUI(prog, [&] { scan = ScanDelete(targets, &prog); }))
            return 0; // cancelled during the count: nothing touched

        if (!AskDeleteConfirm(scan)) return 0; // nothing touched
        int code = RunDeleteWithUI(targets, scan.bytes, scan.files);
        return (code >= 8) ? code : 0;
    }

    // ---- props: fast properties (count/size), read-only ----
    if (_wcsicmp(argv[base], L"props") == 0) {
        std::vector<std::wstring> targets;
        if (!CollectOrFail(argc, argv, base + 1, targets)) return 3;
        if (consoleMode) {
            DeleteScan scan = ScanDelete(targets);
            wprintf(L"files=%llu dirs=%llu bytes=%llu\n", scan.files, scan.dirs,
                    scan.bytes);
            return 0;
        }
        ShowProps(targets);
        return 0;
    }

    // ---- copy / move ----
    if (argc - base < 3) return Usage();

    Operation op;
    bool sync = false;
    if (_wcsicmp(argv[base], L"copy") == 0)
        op = Operation::Copy;
    else if (_wcsicmp(argv[base], L"move") == 0)
        op = Operation::Move;
    else if (_wcsicmp(argv[base], L"sync") == 0) {
        op = Operation::Copy; // mirror = copy phase + purge phase
        sync = true;
    } else
        return Usage();

    std::wstring dest = argv[base + 1];

    std::vector<std::wstring> sources;
    if (!CollectOrFail(argc, argv, base + 2, sources)) return 3;

    auto plan = [&] {
        std::vector<RoboJob> planned =
            PlanJobs(op, dest, sources, loc::T(loc::S::CopyWord));
        // A mirror keeps the source's names, so it refuses equal ones instead.
        if (!sync) KeepSameNamesApart(planned);
        return planned;
    };
    std::vector<RoboJob> jobs = plan();
    // Nothing moves before the plan is accepted. Selected links are judged
    // later: renaming one is safe wherever it goes, even into the folder it
    // points at, which PlanOk would refuse for copying its contents.
    auto isLink = [op](const RoboJob& j) {
        if (op != Operation::Move || !j.files.empty()) return false;
        const DWORD a = GetFileAttributesW(acutil::ExtLongPath(j.srcDir).c_str());
        return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
    };
    {
        std::vector<RoboJob> others;
        for (const RoboJob& j : jobs)
            if (!isLink(j)) others.push_back(j);
        if (!PlanOk(others, sync, consoleMode)) return 3; // nothing touched
    }
    // GUI runs collect the scan's per-file verdicts, so the copy phase
    // consumes them (SetCarriedClasses below) rather than paying a SECOND
    // round of destination stats. Console runs scan nothing first.
    SetCollectClasses(!consoleMode);
    // The compare dialog needs the full conflict list (GUI copy/move only —
    // a mirror never prompts per file, see SetFileDecisions).
    SetCollectConflicts(!consoleMode && !sync);

    // Unreal preset (GUI only): a .uproject in a whole-tree source → offer to
    // skip the regenerable cache folders. Decided BEFORE the scan so totals,
    // conflicts and space all reflect the exclusion; SetExcludedDirs is then
    // read by both engines' walks (copy AND mirror-purge). Console runs never
    // prompt and never exclude — scripts manage their own filtering.
    if (!consoleMode) {
        bool unreal = false;
        for (const auto& j : jobs)
            if (j.files.empty() && IsUnrealProject(j.srcDir)) { unreal = true; break; }
        if (unreal) {
            UnrealChoice uc = AskUnrealPreset();
            if (uc.cancelled) return 0; // aborted before anything was touched
            if (uc.skipCaches) {
                SetExcludedDirs(UnrealExcludeNames());
                // Planned again: what was selected inside a skipped folder is
                // no longer taken along and needs its own job.
                jobs = plan();
            }
        }
    }

    // Some items have to run first, so then nothing may be renamed ahead.
    const bool ordered = std::any_of(jobs.begin(), jobs.end(),
                                     [](const RoboJob& j) { return j.runsFirst; });
    // Past the last question that calls the whole move off: rename the links.
    if (op == Operation::Move && !ordered) {
        std::vector<RoboJob> rest, renamed;
        for (const RoboJob& j : jobs)
            (isLink(j) && TryQuickRenameMove(j) ? renamed : rest).push_back(j);
        jobs = std::move(rest);
        if (CheckJobs(jobs, sync).problem != PlanProblem::None)
            for (const RoboJob& j : renamed)
                MoveFileExW(acutil::ExtLongPath(j.dstDir).c_str(),
                            acutil::ExtLongPath(j.srcDir).c_str(), 0);
    }
    if (!PlanOk(jobs, sync, consoleMode)) return 3; // nothing touched

    // ---- sync (mirror): confirmed copy + purge ----
    if (sync) {
        if (consoleMode) {
            std::vector<std::wstring> extras = ScanExtras(jobs);
            DeleteScan delScan = ScanDelete(extras);
            // Headless mirror deletes without a prompt — same explicit opt-in
            // as headless delete.
            if (!extras.empty() && !ConsoleDeleteOptIn()) {
                fwprintf(stderr,
                         L"[AngelCOPY] mirror would delete %llu items at the "
                         L"destination; refusing without a prompt.\n           Set "
                         L"ANGELCOPY_CONFIRM_DELETE=1 to confirm in --console mode.\n",
                         delScan.files + delScan.dirs);
                return 3;
            }
            MirrorSteps steps;
            steps.copy = [&] { return RunJobsConsole(op, jobs, Conflict::Replace); };
            steps.purge = [](const std::vector<std::wstring>& targets) {
                DeleteSink sink;
                sink.onError = [](const std::wstring& m) {
                    fwprintf(stderr, L"[AngelCOPY] %s\n", m.c_str());
                };
                return DeleteTargets(targets, sink);
            };
            steps.onKept = [](const std::wstring& p) {
                fwprintf(stderr, L"[AngelCOPY] %s%s\n", p.c_str(),
                         loc::T(loc::S::MirrorKept));
            };
            int worst = RunMirror(jobs, extras, steps);
            return worst >= 8 ? worst : 0;
        }

        // GUI: all three pre-scans (source classify, destination extras,
        // delete count) behind the "Preparing" window.
        ScanProgress prog;
        ScanResult scan;
        std::vector<std::wstring> extras;
        DeleteScan delScan;
        if (!RunScanWithUI(prog, [&] {
                scan = ScanJobs(jobs, &prog);
                if (!prog.cancel) extras = ScanExtras(jobs, &prog);
                if (!prog.cancel) delScan = ScanDelete(extras, &prog);
            }))
            return 0; // cancelled during the scan: nothing touched

        unsigned long long bytes = 0, files = 0;
        // A mirror overwrites whatever differs — Replace, no conflict prompt;
        // the confirmation below states it instead.
        ExpectedFor(scan, Conflict::Replace, bytes, files);
        SkipInfo skipped = SkippedFor(scan, Conflict::Replace);

        if (!AskSyncConfirm(files, bytes, delScan)) return 0; // nothing touched
        // Space check after confirmation: the purge frees space but runs after
        // the copy, so it can't be counted against the copy's need.
        if (!SpaceOkOrConfirmed(dest, NeededSpaceFor(scan, Conflict::Replace)))
            return 0;
        // Hand the scan's verdicts to the engine: the copy phase then skips
        // its second round of destination stats (see SetCarriedClasses).
        SetCarriedClasses(std::move(scan.classes));
        int code = RunSyncWithUI(jobs, bytes, files, skipped, extras);
        return (code >= 8) ? code : 0;
    }

    if (consoleMode) {
        // Headless: no prompt possible, so use the Replace default.
        int worst = RunJobsConsole(op, jobs, Conflict::Replace);
        if (worst >= 8) {
            fwprintf(stderr,
                     L"\n[AngelCOPY] finished with errors (code %d).\n",
                     worst);
            return worst;
        }
        return 0;
    }

    // Same-volume whole-tree moves with absent destinations complete as a
    // single rename BEFORE any scan or window: no conflict is possible there,
    // and walking 500k files first would be pure ceremony. Cross-volume or
    // existing destinations fall through to the normal flow.
    if (op == Operation::Move && !ordered) {
        jobs.erase(std::remove_if(jobs.begin(), jobs.end(), TryQuickRenameMove),
                   jobs.end());
        if (jobs.empty()) return 0; // everything moved by rename — done
    }

    // GUI mode: pre-scan classifies every file against the destination,
    // behind the "Preparing" window (a huge tree takes seconds to walk).
    ScanProgress prog;
    ScanResult scan;
    if (!RunScanWithUI(prog, [&] { scan = ScanJobs(jobs, &prog); }))
        return 0; // cancelled during the scan: nothing touched

    // Only prompt when files would actually be overwritten. Identical files are
    // skipped by robocopy and are not conflicts.
    Conflict policy = Conflict::Replace;
    if (scan.conflicts > 0) {
        // "Compare images one by one" needs the COMPLETE conflict list (a
        // capped one would leave files nobody decided) and an image in it.
        const bool offerEach =
            scan.conflictItemsComplete() &&
            std::any_of(scan.conflictItems.begin(), scan.conflictItems.end(),
                        [](const ConflictItem& c) { return IsImageFile(c.dst); });
        bool cancelled = false, each = false;
        policy = AskConflict(op, scan.conflicts, scan.conflictSample, cancelled,
                             offerEach, &each);
        if (cancelled) return 0; // user aborted before anything was touched
        if (each && !DecideEachImage(op, jobs, scan, policy)) return 0;
    }

    unsigned long long bytes = 0, files = 0;
    ExpectedFor(scan, policy, bytes, files);
    SkipInfo skipped = SkippedFor(scan, policy);
    unsigned long long need = NeededSpaceFor(scan, policy);
    AdjustForDecisions(scan.conflictItems, policy, bytes, files, skipped, need);

    // Space check runs AFTER the conflict prompt: the chosen policy (and the
    // per-file picks) decide how much is written ("Skip existing" needs far
    // less than "Replace", a "Keep both" costs the file's full size).
    if (!SpaceOkOrConfirmed(dest, need)) return 0;

    // Hand the scan's verdicts to the engine: the copy phase then skips its
    // second round of destination stats (see SetCarriedClasses).
    SetCarriedClasses(std::move(scan.classes));
    int code = RunJobsWithUI(op, jobs, bytes, files, policy, skipped);
    return (code >= 8) ? code : 0;
}
