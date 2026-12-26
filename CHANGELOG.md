# Changelog

All notable changes to AngelCOPY are documented here.
Format follows [Keep a Changelog](https://keepachangelog.com/en/1.0.0/); this
project aims to follow [Semantic Versioning](https://semver.org/).

## [1.7.0] — 2026-12-26

### Changed
- **Checking what is already there is 3 to 15 times as fast.** Repeating a copy
  or mirror reads each destination folder once instead of asking for every file.
- **Copying many selected folders is about 3 times as fast.** They share one
  pool of threads instead of starting one each.
- **Deleting many selected files or folders is 2 to 5 times as fast.**

### Fixed
- **A mirror no longer deletes backups of files it could not read.** An
  unreadable source folder, a folder that could not be created or a dropped
  connection left the copy incomplete without counting as a failure, so the
  deletion ran anyway. All of these are reported now and stop the deletion.
  Entries that appeared in the source while the mirror was running are kept.
- **A mirror gets past a file where the source has a folder** (and the
  reverse). The old entry is set aside, deleted after a complete copy and put
  back otherwise. Before, such a mirror failed every time.
- **Items of the same name from different folders no longer overwrite each
  other.** The later one becomes "name (2)". Moving them used to lose one. A
  mirror refuses such a selection.
- **Drive roots work** as source and as destination, including subst and
  network drives. Files from or to "X:\" were not copied, partly without an
  error. A whole drive is copied into a folder named after its letter, without
  "System Volume Information", the recycle bin and the page file.
- **Copying a folder into itself is refused** instead of nesting copies until
  the program crashed. So is a mirror whose source lies in the folder it would
  clean up.
- **Files of 32 MiB and more keep their named streams** (for example the
  "downloaded from the internet" mark).
- **A selected junction is copied as a folder with its contents.** The copy
  used to be a link back to the original. Moving one to another drive leaves
  the files it points at alone.
- **Moving to another drive removes emptied read-only folders** instead of
  leaving them behind.
- **Closing the progress window cancels the transfer.** The window used to
  disappear while the work carried on unseen.
- Speed, remaining time and duration no longer include the time spent waiting
  for another transfer on the same drive.
- A selected file that is gone by the time it is copied is reported.
- Folders nested deeper than 512 levels are reported as an error (the previous
  limit of 900 crashed before it was reached).

## [1.6.0] — 2026-10-03

### Added
- **Compare images one by one.** When a copy or move hits existing files and
  at least one of them is an image, the conflict prompt offers "Compare
  images one by one…". Each image conflict is shown with source and
  destination side by side as thumbnails, plus size, dimensions and date
  (the larger/newer side is marked). Click the image you want to keep —
  the new one or the existing one (right-click opens it full size) — or
  Keep both, which stores the incoming file as "name (2).ext" (the name is
  shown before you choose) and never overwrites anything. "Do the same for all
  remaining conflicts" applies the choice to every remaining conflict;
  non-image conflicts left undecided get the usual all-at-once prompt.
  Progress totals, the skip report and the free-space check follow the
  per-file choices. Mirror never offers it (the purge would delete a kept
  copy).

### Changed
- **Skips chosen in the compare dialog no longer keep the progress window
  open** — they are the user's own answers. Other skips still do.

## [1.5.3] — 2026-09-30

### Fixed
- **Transient "path not found" on destination folders no longer drops their
  subtree.** A mirror to an SMB share reported ~30 existing destination
  folders as `(0x00000003)` and left them out of the transfer. Destination
  folder creation now retries like a file (/R:2 /W:2) and treats a folder
  that exists after all as existing instead of reporting it.

## [1.5.2] — 2026-09-23

### Removed
- **The robocopy execution path.** The engine has been the default since
  July 2026 and was declared done; the A/B fallback
  (`ANGELCOPY_ENGINE=robocopy`), its pipe parser, IO-counter progress detour,
  skip-set line matching and the `/XD`/flag builder are gone (~600 lines).
  The planning/scan layer (PlanJobs/ScanJobs/ClassifyFile — historic file
  name `Robocopy.cpp`) is unchanged, `bench\bench.cpp` still benchmarks
  against robocopy.exe directly, and the conflict-policy semantics stay
  verified by the test suites (on-disk outcomes via the native policy
  matrix).

## [1.5.1] — 2026-09-23

### Changed
- **The copy phase of a mirror/re-copy no longer re-checks every file.** The
  "Preparing" scan already classified everything, but the engine then paid a
  SECOND round of destination checks during the copy — on a mostly-unchanged
  mirror over a slow target that second round was the entire copy phase. The
  scan's per-file verdicts are now handed to the engine and consumed
  directly; only files that appeared or changed since the scan are re-checked
  for real. Memory-capped (~400k files, above that the old behavior);
  covered by an adversarial regression test.
- **AngelCOPY windows remember their position.** Transfer, Preparing and
  Properties windows reopen at the spot they were last closed (shared,
  per-user; falls back to centered when the saved spot is no longer on a
  live monitor). Confirmation dialogs stay centered on purpose.

## [1.5.0] — 2026-09-10

### Removed
- **"Compute size on disk" button** in the fast properties dialog, on
  request — the on-disk figure added nothing over the plain size. The
  dialog is a row shorter; `--console props` prints files/dirs/bytes only.

### Changed
- **The classic-menu choice is now two clickable pictures:** the installer's
  task page shows both menus side by side (default Windows 11 with AngelCOPY
  hidden behind "Show more options" vs classic with the entries directly
  visible), titled "Unchecked: default" / "Checked: classic" in the wizard's
  language. Clicking a picture selects that option, the selected one carries
  an orange frame, and the checkbox and frames stay in sync both ways.
  The page opens preselected to what Windows is actually set to, and the
  choice now works in BOTH directions: picking the default Windows 11 menu
  removes the classic-menu key even if it was set long before the install
  (previously deselecting silently changed nothing).
- **AngelCOPY dialogs are instantly recognizable:** the title bar is now
  brand-orange with white text (Windows 11 caption coloring; both themes) and
  carries the AC icon — previously every dialog showed the broken generic
  document glyph (the window classes had no icon set).
- **Properties size always shows two decimals** ("11.23 TB" instead of
  "11 TB", which hid ~250 GB of rounding). Exact byte count stays in
  parentheses; other dialogs keep the compact format.

### Added
- **The installer restores your Explorer windows.** Installing has to close
  Explorer (it locks the shell DLL); setup now remembers every open Explorer
  window's folder beforehand (via `Shell.Application`, virtual locations like
  This PC included), tells you what will happen ("your N windows will be
  reopened"), and reopens them all when the installation finishes. Strictly
  fail-open: if the enumeration fails, the install proceeds as before.

### Fixed
- **A move of an Unreal project with "skip caches" checked no longer moves
  the caches anyway.** Both whole-tree rename fast paths (`TryQuickRenameMove`,
  `TryRenameTree`) renamed the entire tree — caches included — silently
  ignoring the checkbox; with exclusions active they now fall through to the
  per-file path, the only one that can honor them.
- **The scan pool could degenerate to one worker on a flat directory.** The
  parallel destination classification pushed one batch per directory with no
  size cap; a flat 100k-file folder landed on ONE of the 8 workers while the
  other 7 idled. Batches now split at 256 files, like the copy and delete
  pools always did.

### Changed
- **Codebase-wide simplification pass** (4-angle review: reuse,
  simplification, efficiency, altitude). No behavior change beyond the two
  fixes above; all test suites pass, both engines smoke-tested.
  - One canonical `\\?\` long-path helper (`shared\Util.h`,
    `acutil::ExtLongPath`) replaces five independent copies — one of which
    had already drifted (the agent's lacked the already-prefixed check).
    `HumanBytes` (3 copies), `LowerCopy` (2), the FormatMessage error-text
    helper (2, drifted trim) consolidated the same way.
  - One `BatchQueue<T>` template replaces the three byte-identical
    producer→pool queues in the copy walk, scan and deleter.
  - The hostile-HGLOBAL guards in the shell DLL (undersized CF_HDROP /
    effect blocks) now live in exactly one place each.
  - Dead code removed: three never-called shell helpers, two orphaned
    Localize strings, an unused dialog member, unused struct fields, dead
    locals, a leftover ICC_PROGRESS_CLASS init.
  - Native runs no longer collect per-file skip-path lists the robocopy
    fallback alone consumes (~1M string allocations pinned per 500k-file
    re-mirror); the fallback still gets them.
  - Hot-path efficiency: `\\?\` prefixes computed once per file instead of
    2-6×; the big-file ring reuses its 64 MiB of buffers across files
    instead of re-allocating per file; the fresh-destination scan fast path
    builds no per-file path strings; exclusion checks no longer allocate
    when no exclusions are set (the common case).
  - Robocopy `/XD` now emits the actual exclusion set, not the Unreal
    constant, so the fallback cannot diverge from the native walks.
  - **One policy predicate.** Which file classes a conflict policy copies was
    encoded in five hand-mirrored switch tables (engine + four scan
    aggregates), kept aligned only by comments; now all derive from a single
    `PolicyCopies` — the drift-prone shape behind earlier scan/engine
    divergence bugs is gone. Verified by the conflict test suite.
  - **Dialog boilerplate consolidated** (~250 lines): font pair, centered
    window creation and the modal loop now live once in `shared\Theme`; all
    eight dialogs use them. Layouts unchanged, both themes
    screenshot-verified.
  - **Progress counters are lock-free** (atomics; the critical section now
    guards only the current-file string, errors and the IO-counter handle,
    and the current-file label updates at most every 50 ms instead of per
    file). Measured honestly: no wall-clock change (6964 vs 6957 ms median
    on a 30k-file copy) — the lock was never the bottleneck; kept for the
    clearer ownership and the saved per-file string copies.

## [1.4.0] — 2026-09-10

### Added
- **Fast properties (Alt+Enter / "Properties FAST").** Explorer's properties
  dialog counts a folder's contents serially through shell items; AngelCOPY's
  replacement opens instantly and counts on the same 8-worker parallel scan as
  the delete prompt — files, folders and size tick live. Alt+Enter in Explorer
  now opens it for folders and multi-selections (single files deliberately
  keep the native sheet — it is instant and has all the tabs); right-click
  offers "Properties FAST" under the same rule. "Compute size on disk" is a
  button (cluster-rounded, true allocation for compressed/sparse files —
  Explorer's figure), not always-on, because it can cost an extra round-trip
  per file. "Windows properties…" opens the original sheet for everything not
  rebuilt on purpose: Security, Sharing, Previous Versions, Details.
  Console: `AngelCopyRunner --console props <targets>` prints
  files/dirs/bytes/alloc. The tray toggle now reads "Ctrl+V, Shift+Del and
  Alt+Enter".
- **App icon.** White "AC" on orange (`assets\AngelCOPY.ico`, resource id 1
  via `shared\AppIcon.rc`) — the tray icon is no longer the blank stock one,
  and the runner/agent exes, the taskbar and the installer carry it too.

### Fixed
- **Tray icon vanished after an Explorer restart** — including the restart
  the installer itself performs right after starting the agent, so a fresh
  install often showed no icon at all (the hooks kept working). Explorer
  discards all tray icons when it rebuilds the taskbar and broadcasts
  `TaskbarCreated`; the agent now re-adds its icon on that message.
- **Guide: "What is AngelCOPY" intro + tray access.** The quick guide now
  opens with a plain-language overview of what AngelCOPY does, and the tray
  menu gained "Open guide" (Anleitung öffnen) — the guide is always two
  clicks away, alongside the existing Start-menu shortcut and the
  post-install page.

## [1.3.2] — 2026-08-27

### Fixed
- **Ctrl+V / Shift+Del silently reverting to native after long uptime.**
  Windows removes a low-level keyboard hook whose callback once exceeds the
  system timeout (one slow tick — a disk waking, load spike — in days of
  uptime suffices); the agent looked alive (tray, balloons) but intercepted
  nothing. There is no API to detect the removal, so the agent re-registers
  its hook every 30 seconds (the PowerToys approach) — worst-case dead window
  is now the interval, not "until the next reboot".
- **The delete confirmation count no longer crawls on big trees.** The
  pre-delete scan walked directories serially — one FindFirstFile round-trip
  at a time, latency-bound on network/USB exactly like deletion itself. It now
  runs on the same 8-worker directory queue as the deleter (counts verified
  identical; 10000 files in 15 ms locally).

## [1.3.1] — 2026-08-26

### Fixed
- **Skip-heavy mirrors no longer crawl.** Re-mirroring a mostly-unchanged tree
  (e.g. a huge Unreal project with 100 changed files) spent its entire runtime
  doing one destination stat per file — serially, on the walk thread, while all
  16 copy workers idled. Classification of small files is now deferred into the
  copy pool, so skip decisions run 16-wide like everything else (measured:
  20000 all-skip files in 0.16 s locally).
- **"Restdauer: --:--" during skip phases.** The ETA was computed from copied
  bytes only, on the assumption that skips cost no time — false on skip-heavy
  runs, where it showed no estimate for minutes. The ETA is now the larger of
  the byte-based and the file-based projection: all-skip runs get a real
  countdown, mixed runs can't underestimate their skip tail, and a single huge
  file still gets the byte estimate.

## [1.3.0] — 2026-08-18

### Changed
- **"Preparing" is dramatically faster.** The pre-transfer scan's cost was one
  destination stat per source file — a latency-bound round-trip that dominated
  on USB/network targets while the source walk itself is cheap. Three fixes,
  all measured with 10000 files against an SMB target:
  - **Fresh destination = no stats at all.** If the destination folder doesn't
    exist, every file is provably new — the scan collapses to a source-only
    walk: **10.5 s → 0.01 s**. A fresh backup now starts copying about as fast
    as bare robocopy, with the full progress bar intact.
  - Per-directory existence check replaces per-file stats: a subtree missing at
    the destination is skipped statlessly.
  - Where stats are still needed (re-copy/re-mirror over existing data), they
    now fan out to an 8-thread pool: **10.5 s → 1.9-2.2 s (5x)**. Same
    dir-sharded pattern and thread count as the deleter, same latency-bound
    reasoning; classification results verified identical.
  - The native engine's own walk got the matching shortcut: a destination
    directory it just created cannot contain conflicts, so per-file
    classification is skipped there too.

### Added
- **Unreal Engine preset — skip regenerable cache folders.** When a source
  folder holds a `.uproject`, copy and mirror offer to skip `DerivedDataCache`,
  `Intermediate`, `Saved` and `Binaries` (the folders from a hand-run
  `robocopy /XD` line) — usually the bulk of a project's files. Auto-detected,
  shown as a checkbox (default on) before the transfer; the choice is not
  persisted. Excluded folders are skipped in the copy AND in the mirror-purge:
  an excluded folder present at the destination is never deleted, exactly like
  robocopy `/XD`. Console runs never prompt and never exclude (scripts filter
  themselves). Covered by `tests\test_sync.cpp` (purge-safety, adversarially
  validated) and `tests\test_native.cpp` (the copy walk skips the whole
  subtree).

## [1.2.0] — 2026-07-20

### Added
- **Transfers on the same drive are serialized (volume queue).** Two AngelCOPY
  copies onto the same slow disk don't go twice as fast — they fight over the
  same write ceiling and each shows a wrong ETA. A job now waits for any
  running job that shares a source or destination volume with it; the progress
  dialog shows "Waiting for another AngelCOPY transfer on the same drive…" with
  a working Cancel. Unrelated drives still run in parallel.
  - **"Start anyway (run in parallel)"** button in the waiting state forces this
    one transfer to run concurrently anyway. One-shot, never remembered. (A
    `ANGELCOPY_NO_QUEUE=1` env var disables queueing globally, e.g. for scripts;
    `--console` runs are never queued.)
  - One named mutex per drive letter, held for the whole transfer (both phases
    of a mirror). A mutex, not a lock file, so a crashed or killed runner
    releases it automatically (`WAIT_ABANDONED`) instead of wedging the queue.
    Deadlock-free by construction: volumes are always acquired in sorted order.
    Verified with `tests\test_vlock.cpp` plus a two-process abandoned-recovery
    test.

## [1.1.0] — 2026-07-20

Mirror ("Spiegeln"), a keep-open option with full completion statistics, a
quick guide, and two rounds of security hardening — including two bugs that
could lose data (a mirror purging files that still existed in the source, and
long paths being silently skipped). Also: the Ctrl+V agent no longer runs
elevated.

### Security / hardening (second pass — installer, privileges, audit of the audit)
- **The installer left the agent running elevated.** `[Run]` entries inherit
  Setup's admin token, so `AngelCopyAgent.exe` ran at HIGH integrity for the
  whole session (measured on a live machine: agent HIGH, Explorer MEDIUM).
  Every copy/delete it launched via Ctrl+V / Shift+Del inherited admin rights
  and bypassed file ACLs, and UIPI blocked the runner's "done" balloon to the
  now-higher-integrity agent window (verified: `WM_COPYDATA` MEDIUM→HIGH fails
  with ACCESS_DENIED). Both `[Run]` entries now use `runasoriginaluser`.
- **Mirror traversed SOURCE-side junctions.** `FindExtras` only checked whether
  the *destination* entry was a reparse point. Since the copy phase skips
  source junctions entirely, descending into one compared the destination
  against the link target's contents and purged everything the target lacked —
  destination data loss. Now both sides are checked. Regression test added and
  validated to fail without the fix.
- **Long-path gaps left by the first pass.** `IsDirectory` (a >MAX_PATH source
  folder read as a file and was planned as a loose-file job that copied
  nothing), `Exists` (`UniqueCopyName` overwrote an existing "… - Kopie"), the
  loose-file stat in the native engine (counted by the scan, dropped by the
  engine), and the whole-tree rename probes. Regression test added covering
  both a deep tree and a long source root; validated to fail without the fix.
- **CF_HDROP reads now validate the medium and block size** in both the
  IDataObject and the clipboard path — a crafted short block made
  `DragQueryFileW` read past the allocation inside Explorer.
- **Installer rejects a user-writable install directory** (checked by SID, not
  by localized group name — `icacls` prints "VORDEFINIERT\Benutzer" on German).
  Installing to such a path would let any standard user replace the DLL loaded
  into every user's Explorer.
- Smaller: the temp file-list is removed when the open fails (`GetTempFileNameW`
  had already created it); the Ctrl+V/Shift+Del held-key flags are cleared
  outside the enabled-gate, so toggling the agent off mid-press no longer
  swallows the next keystroke silently.

### Security / hardening (full audit, July 2026)
- **Mirror could delete a destination file that still existed in the source
  (long paths).** The scan/enumeration walkers (`ScanTree`, `FindExtras`,
  `ClassifyFile`, native `WalkStream`) enumerated and stat'd WITHOUT the `\\?\`
  prefix while the copy I/O used it. For a source path past `MAX_PATH` this made
  an existing source read as "missing" → its destination twin was purged, and
  made a plain copy silently omit those files while reporting success. Every
  walker is now `\\?\`-prefixed like the deleter already was.
- **Drive-root destinations corrupted the runner command line.** A copy/paste
  into `D:\` produced `"D:\"`, whose `\"` is an escaped quote — the destination
  swallowed the file-list argument and the transfer misfired. All arguments are
  now quoted with a helper that doubles trailing backslashes (verified to
  round-trip through `CommandLineToArgvW`).
- **Recursion is depth-capped** in every tree walk (copy, scan, mirror-extras,
  delete): a hand-crafted very deep tree can no longer overflow the stack and
  crash mid-operation.
- **Ctrl+V / Shift+Del auto-repeat no longer multi-launches.** Holding the keys
  down spawned a copy process / delete dialog per repeat; the hook now fires
  once per physical press.
- **Ctrl+V fails safe when focus can't be determined** (`GetGUIThreadInfo`
  failure now passes the key through to native text paste instead of swallowing
  it).
- Smaller fixes: registry read no longer over-reads a non-NUL-terminated value;
  clipboard `DropEffect` reads check the block is ≥4 bytes; `GetModuleFileName`
  truncation is treated as failure; the temp file-list is deleted if the runner
  fails to launch and rejected if a short write truncated it; `IsRemotePath`'s
  per-drive cache is atomic; the progress dialog runs the worker inline if the
  engine thread can't spawn (instead of reporting a phantom success);
  `CoUninitialize` is balanced only when init succeeded; the agent's
  single-instance handle is closed on the early-exit path.

### Added
- **"Keep window open when done" checkbox** in the progress dialog (copy, move,
  mirror, delete — it is one dialog). Default off; when checked, a clean run
  ends with "Done" and a Close button instead of auto-closing after 700 ms, so
  the final numbers are readable. The choice is global and persists across
  transfers (`HKCU\Software\AngelCOPY`, saved on every toggle, not on close).
  Error/skip/cancel cases keep their existing stay-open behavior regardless.
- **Total duration in the completion summary** — the summary line now always
  ends with the transfer's wall-clock time (e.g. "… • 300 files • 4:12"),
  in both the bytes and the items/sec (delete) variants.
- **Quick guide (DE/EN).** Shown as the installer's finish page (language
  follows the setup language) and installed with a Start-menu shortcut
  (Startmenü → AngelCOPY → Anleitung/Guide). Covers copy/paste, right-drag,
  mirror, delete, the progress dialog and the Win11 "Show more options" note.
  Deliberately NOT in the dialogs themselves: the progress dialog is transient,
  and the confirm dialogs must be read, not clicked away toward a help file.
- **Mirror gets its own completion summary**: copied volume with the copy-phase
  average (purge seconds excluded from the rate — they move no bytes), file
  count, number of items deleted at the destination, and the total wall-clock
  time ("100% • 19 MB • 310 MB/s average • 300 files • 51 deleted • 0:08").
- **The final statistics are no longer lost when a report opens.** The
  skip/error report's header line used to overwrite the summary; it now goes
  into the (empty at completion) ETA line, so volume/average/duration stay
  visible above the report box.
- **A cancelled transfer keeps its honest percentage.** Completion used to
  force the band and the summary to 100% — on a cancel the statistics claimed
  a finished transfer. Cancelled runs now show the percentage actually
  reached; only genuinely complete runs snap to 100%.

### Fixed
- **Big files with a remote (SMB) end no longer use the unbuffered ring.**
  Measured against \\mp-fileserver with a 2 GiB file: share→share the ring
  dragged every byte over the wire twice (6–7 s) where `CopyFileExW` triggers
  SMB server-side copy offload (~0.2 s, ~30x); share→local its unbuffered
  reads bypassed the redirector's read-ahead (4.9–5.1 s vs 2.0–2.7 s buffered,
  ~2x slower than robocopy). The ring now runs only when source AND destination
  are local (`IsRemotePath`: UNC or `DRIVE_REMOTE`, cached per drive letter);
  any remote end goes through `CopyFileExW`. Verified after the fix: download
  1.9–2.0 s, share→share 227–231 ms. Local→share loses the ring's former ~6%
  edge — accepted, a third code path isn't worth it.
- SMB context from the same session (documented in CLAUDE.md): small-file
  transfers and deletes on a share are latency-bound — all engines land at
  31–38 MB/s for 10k×64 KiB; the parallel deleter's 8 threads buy 3.5x there
  (16 would add ~15% more but is not worth a per-path thread count); same-share
  moves are a ~5 ms rename where robocopy copies+deletes for seconds.

## [1.0.0] — 2026-07-18

First real release. The headline change since the early internal build (0.1.0)
is a **native Win32 copy engine that replaces robocopy**, plus deep Explorer
integration (Ctrl+V / Shift+Delete). The robocopy-era entries further down
describe the fallback engine, still selectable with `ANGELCOPY_ENGINE=robocopy`.

### Added
- **Native copy engine (`NativeCopy.cpp`) — replaces robocopy execution.** All
  tuning constants are measured (`bench\bench.cpp`, NVMe); re-run it before
  changing any of them.
  - Small files: `CopyFileExW` thread pool, **one thread per directory in
    256-file chunks, 16 threads** — measured **+33%** vs `robocopy /MT:64` on a
    nested 10k×64 KiB tree, parity on a single flat directory. More threads
    collapse on NTFS same-directory create contention (64 thr: 130 MB/s vs 16
    thr sharded: 428 MB/s).
  - Big files (≥ 32 MiB): **unbuffered overlapped ring, QD8 × 8 MiB over an
    IOCP** — measured **+32%** (3200 vs 2430 MB/s on a cold 8 GiB file). This is
    robocopy's one structural weakness gone: it never splits a single file.
  - Moves: **attempt `MoveFileExW` first** — a same-volume move is a rename
    (**~1500×**: 0.7 ms vs ~1 s for 2 GiB), whole-tree when the destination is
    absent; copy+delete only on `ERROR_NOT_SAME_DEVICE`. The filesystem decides
    same-volume, no path heuristics.
  - The walk **streams** into the copy pool (`WalkStream` + `ChunkQueue`):
    copying starts on the first directory while the rest is still being
    enumerated. A 500k-file folder no longer sits at 0% during a second walk.
  - Progress, skips and errors come from real `CopySink` callbacks — no child
    process, no pipe parsing, no `GetProcessIoCounters` detour, exact skips.
  - Full semantics parity with the old flags (/E, /COPY:DAT, /R:2 /W:2, /XJ),
    `\\?\` long paths, read-only overwrite, clean cancel (partials removed).
  - `ANGELCOPY_ENGINE=robocopy` selects the old path (A/B); `ANGELCOPY_THREADS`
    overrides the pool size (for a future SMB measurement).
- **Ctrl+V acceleration in Explorer (`AngelCopyAgent.exe`).** A tray agent with
  a low-level keyboard hook routes Ctrl+V through AngelCOPY: Ctrl+C → copy,
  Ctrl+X → move (per the clipboard's drop effect). **Fail-open** throughout —
  virtual folders, edit-control focus (address bar / search / F2-rename) and a
  missing agent all fall back to native Ctrl+V; the hook ignores its own
  injected replay so it can't loop. Windows offers no supported Ctrl+V shell
  hook, so this is the only clean route.
- **Shift+Delete acceleration.** The agent also intercepts Shift+Delete →
  permanent delete of the Explorer **selection** through our engine
  (confirmation + parallel delete). Same edit-focus/empty-selection
  passthrough.
- **Parallel delete.** The deleter now streams into a dir-sharded 8-thread pool
  — measured **3.9×** over the previous single-threaded recursion (10k files:
  ~1400 ms → ~350 ms). An earlier note that parallelism buys "~20% at best"
  measured *naive* parallelism; per-directory sharding is the real win, same as
  the copy pool. Junctions are still removed as links, never recursed into.
- **Same-folder copy makes "&lt;name&gt; - Kopie".** Pasting an item into the
  folder it already lives in produces a renamed copy (`… - Kopie` / `… - Copy`,
  bumped to ` (2)`, ` (3)`), exactly like Explorer, instead of doing nothing.
- **"Preparing" window** during the pre-transfer scan: a huge tree takes
  seconds to classify, and there was previously no feedback at all. Shows a
  live file counter, only appears after ~300 ms (small transfers never flash
  it), and cancelling there touches nothing.
- **Instant whole-tree rename move.** A same-volume move whose destination
  doesn't exist completes as one rename **before any scan or window** — an
  Explorer-style instant move of a 500k-file folder.
- **Colored taskbar-button progress** (`ITaskbarList3`): the transfer dialog's
  taskbar button fills green, turns red on error — visible when the dialog is
  minimized or covered.
- **Completion balloon.** A clean transfer that took ≥ 3 s pops a tray balloon
  ("Done — 99 GB in 4:12") via the agent, so you can click away and still be
  told when it finishes.
- **Windows 11 classic-menu installer option (default OFF).** Optionally
  restores the full right-click menu so our classic entries sit on the first
  level instead of under "Show more options". Ownership-safe: if the key
  already exists it is never touched, on install or uninstall.

### Changed
- **The paste context-menu entry now names the verb** — "Copy here FAST" after
  Ctrl+C, "Move here FAST" after Ctrl+X — instead of a generic "Paste".
- **Delete (and the mirror purge phase) show items/sec, not bytes/sec.**
  Deletion is NTFS-metadata bound; a byte rate read "12 GB/s" one tick and 0
  the next. The rate, ETA, chart curve and final summary all run on files/sec
  there.
- Menu and help text no longer say "robocopy /MT:64" (the engine is native now).

---

The entries below were developed before the native engine, against the
robocopy-based path (now the `ANGELCOPY_ENGINE=robocopy` fallback):

### Removed
- **The invisible drag & drop interception never worked and has been removed.**
  It was built on a false premise: that Explorer honours a DropHandler
  registered under `Directory\shellex\DropHandler`. It does not — the shell
  serves folder drops from its own internal `IDropTarget` and never asked our
  handler anything (proven by the new `tests\test_droptarget.cpp`). Stock
  Windows registers a DropHandler only for `exefile`, `lnkfile` and
  `CompressedFolder`, never for folders; and `{BB2E617C-...}`, which the code
  chained to as "the stock handler", does not exist on Windows at all.
- Uninstall no longer writes that non-existent CLSID into
  `Directory\shellex\DropHandler` as a bogus "restore". Installing or
  uninstalling now cleans those stale keys off machines that have them: the key
  is deleted (it never existed before AngelCOPY), unless some other product
  genuinely owned it, in which case the real value is restored.

### Added
- **Low-disk-space warning before a copy/move/mirror starts.** The pre-scan now
  also computes how much space the transfer will actually consume and compares
  it to the destination volume's free space; if it looks too small, a dialog
  says how much is needed, how much is free, and the shortfall, before anything
  is written.
  - Counts **overwrite growth, not full source size**: robocopy overwrites
    in-place (measured — a 2 GB source over a 500 MB destination uses ~1.5 GB,
    with no temporary sidecar), so re-copying an existing tree no longer
    false-alarms. Shrinking files count as zero, never as freed space.
  - Runs **after** the conflict prompt, because the chosen policy decides how
    much is written ("Skip existing" needs far less than "Replace all").
  - **Advisory, not a hard block**: compression, deduplication or quota can beat
    the estimate, so "Try anyway" is offered with Cancel as the default. If the
    free-space query fails (e.g. a network share that reports nothing), the copy
    proceeds — the warning never blocks on uncertainty.
- **Mirror ("Spiegeln here FAST").** One-way sync: the destination is made an
  exact copy of the source — files are copied/overwritten, and anything at the
  destination that is not in the source is permanently deleted. On the
  right-drag menu (next to Copy/Move here, only when a folder is dragged) and in
  the context menu next to Paste FAST (only when the clipboard holds a folder).
  - **Copy phase, then purge phase, in that order — and the purge is skipped
    entirely if the copy failed** (robocopy code >= 8). A failed copy must never
    lead to deleting the destination's only copy of something. A cancel between
    the phases leaves a superset of the source: always safe.
  - **Mandatory confirmation** listing what will be copied *and* what will be
    permanently deleted, Cancel as the default button — same contract as the
    delete prompt. Headless (`--console sync`) refuses to delete extras without
    `ANGELCOPY_CONFIRM_DELETE=1`.
  - The purge reuses the existing recursive deleter: junctions/symlinks at the
    destination are removed as links, never recursed into (verified end-to-end —
    the link's target survives untouched), and it bypasses the Recycle Bin.
  - Not robocopy `/MIR`: deletion there is unparallelizable and needs the same
    care as our deleter anyway, and doing the purge ourselves keeps the junction
    safety and the progress reporting identical to Delete FAST.
- **Throughput chart in the progress dialog**, built like Windows' own copy
  dialog: progress and speed share **one** control — a solid band grows
  left→right for percent, the speed curve is drawn over it. The progress bar is
  gone; below the chart are the familiar `Name:` / `Time remaining:` /
  `Items remaining:` lines. The X axis is **progress**, not time: each sample is
  stored in the bucket for the percentage reached at that moment, so the curve
  ends exactly at the progress position and the axis is fixed at 0..100% of the
  transfer — it never scrolls or compresses. Drawing costs nothing measurable:
  robocopy runs in a separate process and the dialog's UI thread is otherwise
  idle.
- **Light/dark theme following the Windows setting.** Dark title bar via
  `DwmSetWindowAttribute`, control backgrounds via `WM_CTLCOLOR*`. Push buttons
  needed owner-drawing: measured, a `BS_PUSHBUTTON` stays RGB(240,240,240) in
  dark mode even after `SetWindowTheme(L"DarkMode_Explorer")`, and the usual
  workaround (undocumented uxtheme ordinal 135) was rejected. `ANGELCOPY_THEME=
  light|dark` forces a theme for testing.
- **Localization (German / English)**, picked from the system UI language
  (`shared\Localize.*`, shared by the DLL and the runner). Menus and all three
  dialogs follow it. Requires `/utf-8` when compiling — without it MSVC reads the
  sources in the ANSI codepage and mangles the umlauts.
- Menu entries now read **"<verb> FAST (AngelCOPY)"** — verb first, matching the
  shell's own items ("Hierher kopieren"), which is what the eye scans. FAST also
  keeps our entry distinguishable from the native one right below it.
  mouse button onto a folder or drive → "Fast Copy here" / "Fast Move here".
  This is the extension point the shell actually honours for drag & drop — the
  same one 7-Zip and WinMerge use. A left drag stays with Explorer; intercepting
  it invisibly would require hooking `IFileOperation` inside explorer.exe.
  (Menu text is localized, see above.)
- The installer now closes Explorer *before* copying files, so upgrading over a
  running install can actually replace the loaded DLL.
- **Fast Delete** (context menu, permanent only). Measured ~3.2x faster than
  Explorer on 5000 files (580 ms vs 1836 ms).
  - **Not robocopy.** The popular `robocopy /MIR` "fast delete" trick was
    measured and rejected: `/MT:64` and `/MT:1` are identical (908 vs 919 ms —
    robocopy does not parallelize its purge), and a plain single-threaded delete
    beats it. Deletion is NTFS-metadata bound; threads buy ~20% at best. The
    entire win comes from skipping Explorer's per-item shell overhead.
  - **No Recycle Bin option**, deliberately: the bin requires
    `IFileOperation` — the same engine Explorer uses (2473 ms measured), so
    there is no speed to win there. Offering it would be a misleading option.
  - Mandatory confirmation dialog (count, size, "cannot be restored"), with
    Cancel as the default button so Enter/Esc/closing never deletes.
  - Junctions and symlinks are removed, never followed into (verified: the
    link's target survives intact).
  - Read-only files are cleared and deleted; long paths use the `\\?\` form, so
    trees Explorer refuses to delete still work.
  - `--console delete` refuses to run without `ANGELCOPY_CONFIRM_DELETE=1`,
    since a headless irreversible delete must not be a silent default.
- **Conflict dialog.** A pre-scan classifies every source file against the
  destination; if files would actually be overwritten, a prompt lists them and
  offers **Replace all** / **Only if newer** (`/XO`) / **Skip existing**
  (`/XC /XN /XO`) / **Cancel** before anything is written. Previously robocopy
  silently overwrote — including letting an *older* source overwrite a *newer*
  destination.
  - Identical files (same size + mtime within 2s) are not conflicts: robocopy
    skips them anyway, so re-copying an unchanged tree still prompts nothing.
  - The progress bar is scaled to the volume the chosen policy will actually
    copy (`ExpectedFor`), so it still reaches 100% when files are skipped.
- **Skip reporting.** When files are skipped — identical (already up to date) or
  excluded by the chosen conflict policy — the dialog says so ("Done — N files
  skipped", with a per-reason breakdown and byte counts) and **stays open with a
  Close button**, like the error case. It only auto-closes when nothing was
  skipped and nothing failed.
- Progress dialog now lists robocopy's error lines in a scrollable box (window
  grows to fit) instead of a generic "see the destination" message. Shown
  whenever robocopy reports failures, even if the copy otherwise continued.

### Removed
- **"Copy FAST" context-menu entry.** It only put the selection on the
  clipboard — byte-identical to what Ctrl+C already does (CF_HDROP +
  PreferredDropEffect) — so it offered no speed and only lengthened the menu.
  The workflow is native Ctrl+C (or Ctrl+X for a move) followed by
  **Paste FAST** on the target; the paste is where robocopy happens.

### Changed
- **Skipped files are now part of the picture — as green, not as speed.** When
  part of a transfer already exists at the destination, the bar previously
  covered only the bytes actually being copied: a half-existing tree raced
  through a tiny remainder at cache speed and the graph read absurdly fast.
  Now the bar spans the full source volume; stretches robocopy skipped
  (identical files, or files excluded by the chosen conflict policy) are
  painted **green** with no throughput curve over them, while copied stretches
  keep the blue band + curve. Speed and ETA are computed from copied bytes
  only — a skipped file moves no data. An all-skip re-copy shows a fully green
  bar at 0 B/s.
  - Requires robocopy's `/V`: skipped files are not listed otherwise. Measured
    ~0.17 ms per skipped file (linear; 12000 all-skip: 116 ms → 2155 ms), paid
    only by skips.
  - A skip line is textually identical to a copy line under `/NC` (and the
    class word is localized — "Gleich"/"Älter" on German), so lines are
    classified by path against the pre-scan's skip set instead.
  - Side fix: robocopy also lists files that exist only at the destination
    ("extras") in the same line shape, with destination paths — these inflated
    the live file counter before. They are filtered out now.
- Parseable robocopy output now uses `/NP`, and the read pipe uses a 256 KB
  buffer, so robocopy's copy threads are no longer throttled by output the UI
  has to drain. Fixes the transfer slowdown under the progress dialog.

### Fixed
- **A single large file showed 0% / 0 B/s for the entire copy.** robocopy's
  stdout is a pipe, so its CRT buffers in 4 KB blocks — one huge file emits only
  ~100 bytes of text, which never reaches us until the process exits (verified
  with an 8 GB file). Byte progress now comes from the robocopy process's own IO
  counters (`GetProcessIoCounters`), which are live regardless of buffering, so
  the bar, rate and ETA work for single large files. Polling the destination file
  size would not have worked: robocopy pre-allocates it to full size at once.
  File count and current file name still come from the parsed output.
- German said "1 Dateien" — the file noun in the completion line was hardcoded
  plural.
- Report box overlapped the Close button: the layout mixed window and client
  coordinates (the title bar and borders were never accounted for). Layout is
  now defined in client coordinates and the window size derived via
  `AdjustWindowRectEx`.
- ETA is computed from the overall average (bytes copied / time elapsed so far),
  not the sliding window — a short window reacts to every `/MT` burst and made
  the estimate jump around uselessly. It now counts down monotonically.
- Transfer rate is now measured over a sliding ~3s window, and the whole-transfer
  average (labelled "average") is shown once finished. Two earlier attempts were
  both wrong: a per-tick rate spiked to absurd figures ("4.8 GB/s") because
  robocopy prints a file's line when it *starts* the file and `/MT:64` announces
  many at once, so the byte counter advances in bursts; the running average since
  start then read roughly half of the true rate, because it included robocopy's
  startup and directory enumeration, seconds in which no bytes flow. Measured
  against real destination byte growth, the window now tracks actual throughput.
- Progress showed "0%" next to "Done" when every file was skipped (nothing to
  copy means complete, not zero).
- Error detection is locale-independent: it matches the `(0xNNNNNNNN)` Win32
  error-code marker instead of the word "ERROR", so errors are captured on
  localized Windows (e.g. German robocopy prints "FEHLER").

## [0.1.0] — 2026-07-15

First internal build (robocopy-based, with the since-removed drop handler).
Superseded by 1.0.0; kept for history.

### Added
- **AngelCopyRunner.exe** — worker process wrapping `robocopy /MT:64`
  (`/E /COPY:DAT /R:2 /W:2 /XJ`, `/MOVE` for moves). Runs in its own process so
  a hang or crash never destabilizes Explorer.
  - `PlanJobs`: directories become whole-tree jobs; loose files are grouped by
    parent directory into a single robocopy call.
  - `@listfile` input (UTF-16LE), consumed and deleted after reading, to dodge
    the command-line length limit.
  - `--console` flag for headless text mode (used by tests); GUI dialog is the
    default.
- **AngelCopyShell.dll** — x64 in-proc COM shell extension (raw COM, no ATL).
  - Drop handler (`IDropTarget`) registered for Directory, Directory\Background
    and Drive; intercepts plain file/folder copy+move and delegates everything
    else (links, non-file data, exe-drops) back to the stock Windows handler.
  - Classic context-menu handler (`IContextMenu`): **Fast Copy** on a selection,
    **Fast Paste** on a folder / folder background.
  - `DllRegisterServer`/`Unregister` that backs up and restores the original
    drop-handler CLSID.
- **Native progress dialog** — percentage bar, transfer speed, ETA, current
  file, and a Cancel button (cancel kills the running robocopy). Auto-closes on
  success; stays open on error/cancel with a Close button.
- **Installer** (`AngelCOPY.iss`, Inno Setup) — machine-wide install,
  self-registration, Explorer restart, clean uninstall that restores stock
  behavior. Plus `scripts\install-dev.bat` / `uninstall-dev.bat` for quick dev
  iteration.
- **build.bat** — one-command build of both artifacts.
- **tests\test_load.cpp** — COM smoke test that validates the DLL without
  touching the registry or Explorer.

### Fixed
- Progress dialog did not auto-close on success — the `WM_TIMER` handler
  returned for every timer and swallowed the auto-close timer, leaving the
  window open until closed manually. Timer handling now branches on timer id.

### Known limitations
- `robocopy /MT` parallelizes per-file, so a single large file sees no speedup;
  the win is on many-file transfers.
- **Move + identical destination file:** robocopy only deletes source files it
  actually copied, so a file already present identically at the destination is
  neither copied nor removed from the source — a "move" can leave part of the
  source tree behind. Adding `/IS` would fix it at the cost of re-copying
  identical data.
- On Windows 11 the Fast Copy / Fast Paste entries appear under *Show more
  options*, not the main context-menu flyout.
- x64 only. Unsigned — SmartScreen/Defender may warn on the installer.
