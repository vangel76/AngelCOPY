#pragma once
#include "Robocopy.h"
#include <functional>

namespace angelcopy {

// The steps of a mirror that differ between console, dialog and tests.
struct MirrorSteps {
    std::function<int()> copy; // RunNativeJobs convention: >= 8 = failed
    std::function<int(const std::vector<std::wstring>&)> purge;
    std::function<bool()> cancelled;
    // An old entry moved out of the way could not be put back.
    std::function<void(const std::wstring& path)> onKept;
};

// THE mirror: copy, then delete `extras` (the confirmed list from ScanExtras).
// Order and checks are load-bearing:
//  - Copy first. Nothing is deleted if the copy failed or was cancelled.
//  - A destination entry of the wrong type (a file where the source has a
//    folder, or the reverse) blocks the copy. It is renamed aside, deleted
//    with the extras after a clean copy and renamed back otherwise.
//  - Every extra is checked against the source again right before the purge;
//    the scan may be minutes old. Only entries that are still provably absent
//    are deleted, and nothing outside the confirmed list ever is.
int RunMirror(const std::vector<RoboJob>& jobs,
              const std::vector<std::wstring>& extras, const MirrorSteps& steps);

} // namespace angelcopy
