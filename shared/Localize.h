#pragma once
#include <windows.h>

// Shared by AngelCopyShell.dll and AngelCopyRunner.exe. Language is picked once
// from the system UI language: German if that is German, English otherwise.
//
// Rule for translators/maintainers: for a given id, EVERY language must consume
// the SAME format arguments in the SAME order. Word order may differ, argument
// order may not.

namespace loc {

enum class S {
    // ---- shell menu entries ----
    // Pattern: "<verb> FAST (AngelCOPY)". Verb first, because the shell's own
    // items lead with the verb too ("Hierher kopieren") — that is what the eye
    // scans. FAST also keeps us distinguishable from the native entry sitting
    // right below.
    MenuCopyHere, MenuMoveHere, MenuDelete,
    HelpCopyHere, HelpMoveHere, HelpDelete,

    // ---- progress dialog ----
    CapCopying, CapMoving, CapDeleting,
    HeadCopying, HeadMoving, HeadDeleting,
    StatsDone,         // pct, total, rate, totalFiles, noun, duration
    TitleDone,
    TitleDoneSkipped,  // count, noun
    TitleErrors, TitleCancelled, TitleCancelling,
    BtnClose, BtnCancel,
    HdrErrors,         // count, noun
    HdrSkipped,        // count, noun
    SkipIdentical,     // count, noun, bytes
    SkipPolicy,        // count, noun, bytes, reason
    WhySkipExisting, WhyOnlyNewer,
    NoErrorLines, ErrorsLabel,

    // ---- conflict dialog ----
    ConflictCaption,
    // Singular and plural are separate strings, not a noun swap: the verb has to
    // agree with the count in both languages ("1 file differs" / "2 files
    // differ", "1 Datei unterscheidet sich" / "2 Dateien unterscheiden sich").
    ConflictHeadOne,   // count
    ConflictHeadMany,  // count
    ConflictSubCopy, ConflictSubMove,
    ConflictMore,      // count
    BtnReplaceAll, BtnOnlyNewer, BtnSkipExisting,

    // ---- delete confirmation ----
    DeleteCaption,
    DeleteHead,        // files, nounFile, bytes, dirs, nounFolder
    DeleteWarn, BtnDeletePerm,

    // ---- chart layout ----
    // Appended at the end on purpose: the tables are positional, and inserting
    // in the middle silently shifts every following string.
    HeadPercent,       // pct
    ChartSpeed,        // rate
    LineName,          // path
    LineEta,           // eta
    LineRemaining,     // count, noun, bytes
    EtaCalculating,

    // ---- mirror ("Spiegeln": one-way sync, source wins, extras deleted) ----
    // Appended at the end (positional tables). One/Many pairs are separate
    // strings because the verb must agree with the count in both languages.
    MenuSyncHere, HelpSyncHere,
    CapSyncing, HeadSyncing,
    SyncCaption,
    SyncCopyOne,  SyncCopyMany,  // count, bytes
    SyncDelOne,   SyncDelMany,   // count, bytes
    SyncDelNone,
    SyncWarn,
    BtnSync,

    // ---- low-disk-space warning ----
    SpaceCaption,
    SpaceHead,         // needed, free  (both %s, pre-formatted)
    SpaceShort,        // shortfall %s
    SpaceHint,
    BtnProceedAnyway,

    // ---- pre-transfer scan ("Preparing") window ----
    // Appended at the end (positional tables). Shown immediately while the
    // destination comparison walks a huge tree — before it existed the user
    // saw nothing at all for seconds on a 500k-file folder.
    CapPreparing,
    HeadPreparing,
    ScanFound,         // count, nounFile

    // ---- Ctrl+V agent (tray) ----
    TrayTooltip,
    TrayEnabled,       // checkable menu item
    TrayExit,

    // ---- same-folder copy ----
    // The word Windows inserts for a copy-into-the-same-folder: "x - Kopie" /
    // "x - Copy". Just the word; the " - " and " (2)" are added in code.
    CopyWord,

    // ---- completion balloon (agent tray) ----
    NotifyDoneBody,    // bytes, time  ("Done — 99 GB in 4:12")

    // ---- delete: rate in items/sec, not bytes/sec ----
    ChartSpeedItems,   // count        (live speed label, delete/purge)
    StatsDoneItems,    // pct, count, noun, rate, duration (final summary, delete/purge)

    // ---- keep-open checkbox (progress dialog, persisted in HKCU) ----
    ChkKeepOpen,

    // ---- mirror completion summary ----
    SyncStatsDone,     // pct, bytes, rate, files, noun, deletedItems, duration

    // ---- volume queue (serialize transfers on a shared drive) ----
    HeadWaiting,       // heading while queued behind another transfer
    BtnStartAnyway,    // "run in parallel this once"

    // ---- Unreal preset (skip regenerable cache folders) ----
    UnrealCaption,
    UnrealHead,
    UnrealChk,         // checkbox: skip the cache folders (names appended in code)
    UnrealBody,
    BtnContinue,

    // ---- properties dialog (Alt+Enter / "Properties FAST") ----
    // Appended at the end (positional tables).
    MenuProps, HelpProps,
    PropsCaption,
    PropsMultiName,    // count ("%llu items selected")
    PropsLineContent,  // files, nounFile, dirs, nounFolders
    PropsLineSize,     // human bytes, exact bytes
    PropsLineCreated,  // formatted datetime
    PropsLineModified, // formatted datetime
    PropsLineAttrs,    // comma-joined attribute words
    BtnWinProps,       // opens the native Windows properties dialog
    AttrDirectory, AttrReadonly, AttrHidden, AttrSystem, AttrArchive,
    AttrCompressed,

    // ---- tray: open the quick guide ----
    TrayGuide,

    // ---- image compare dialog (per-file conflict decisions) ----
    // Appended at the end (positional tables).
    BtnDecideEach,     // conflict prompt: open the per-image compare dialog
    CmpCaption,
    CmpHead,           // index, total  ("Image 3 of 17 already exists")
    CmpNew, CmpExisting,
    CmpSize,           // human bytes, marker
    CmpDims,           // width, height, marker
    CmpDimsUnknown,
    CmpModified,       // datetime, marker
    CmpMarkNewer, CmpMarkLarger, CmpMarkMorePixels,
    CmpNoPreview,
    CmpClickHint,
    // One/Many pair: the count meets a verb/article in both languages.
    CmpAllOne,         // (no count: exactly one more)
    CmpAllMany,        // count
    BtnOverwrite, BtnSkipOne, BtnKeepBoth,
    WhyChosen,         // skip-report reason after per-file decisions
    CmpKeepThis,       // band over the hovered thumbnail
    CmpRenameTo,       // new name for "Keep both" (%s)
    // Refused before anything is touched; the path follows on its own line.
    PlanTargetInSource, PlanSourceInTarget, PlanSameTarget,
    PlanTargetOverSource,
    MirrorKept,        // appended to the path of the set-aside old entry

    COUNT
};

// Localized string for `id`.
const wchar_t* T(S id);

// Correctly inflected nouns for the %s slots above.
const wchar_t* NounFile(unsigned long long n);
const wchar_t* NounError(unsigned long long n);

// Specifically the noun in the "in %llu <folders>" slot of DeleteHead. German
// needs the dative plural there ("in 2 Ordnern", not "in 2 Ordner"), so this
// cannot be a generic folder noun — do not reuse it elsewhere.
const wchar_t* NounFoldersIn(unsigned long long n);

// Nominative folder noun ("2 Ordner" / "2 folders") — the properties dialog's
// content line. Distinct from NounFoldersIn (dative).
const wchar_t* NounFolders(unsigned long long n);

} // namespace loc
