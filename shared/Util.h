#pragma once
#include <windows.h>
#include <string>

// Header-only helpers shared by the DLL, the runner and the agent. Header-only
// on purpose: the unit tests compile single runner .cpp files against this
// without any build-script or link change, and the DLL gains no dependency.
namespace acutil {

// THE canonical \\?\ long-path form (CLAUDE.md load-bearing invariant: every
// walk must use it for enumeration AND stat, not just I/O). Already-prefixed
// paths pass through; UNC becomes \\?\UNC\server\share. Per-file wrappers
// (Ext/ExtPath/ExtP) forward here so the rule lives in exactly one place —
// the copies had already drifted once (the agent's inline version lacked the
// already-prefixed check).
//
// Doubled separators are collapsed here as well. Behind the prefix Windows no
// longer does that itself: "\\?\X:\\a.txt" is an invalid name, and a volume
// root ("X:\") plus L"\\" + name produces exactly that.
inline std::wstring ExtLongPath(const std::wstring& p) {
    std::wstring x;
    if (p.size() >= 4 && p.compare(0, 4, L"\\\\?\\") == 0) x = p;
    else if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\')
        x = L"\\\\?\\UNC\\" + p.substr(2);
    else x = L"\\\\?\\" + p;
    for (size_t i = x.find(L"\\\\", 3); i != std::wstring::npos;
         i = x.find(L"\\\\", i))
        x.erase(i, 1);
    return x;
}

// `dir` + separator + `name`, without doubling the separator of a volume root.
inline std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (!dir.empty() && dir.back() == L'\\') return dir + name;
    return dir + L"\\" + name;
}

// "98 KB" / "1.5 GB": one decimal below 10 units, none above.
inline std::wstring HumanBytes(unsigned long long b) {
    const wchar_t* u[] = {L"B", L"KB", L"MB", L"GB", L"TB"};
    double v = (double)b;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    wchar_t out[64];
    swprintf_s(out, 64, (v < 10 && i > 0) ? L"%.1f %s" : L"%.0f %s", v, u[i]);
    return out;
}

// Always two decimals (except plain bytes, which are exact): "11.23 TB".
// The properties dialog uses this — "11 TB" hides ~250 GB of rounding.
inline std::wstring HumanBytes2(unsigned long long b) {
    const wchar_t* u[] = {L"B", L"KB", L"MB", L"GB", L"TB"};
    double v = (double)b;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    wchar_t out[64];
    swprintf_s(out, 64, i > 0 ? L"%.2f %s" : L"%.0f %s", v, u[i]);
    return out;
}

// Key for case-insensitive path comparison; never for display. SkipSetFor
// matching and the exclusion set both depend on this exact transform — keep it
// single. ASCII is lowercased (so keys compare with lowercase literals).
// Everything else is UPPERCASED by the OS table, because that is how NTFS folds
// names: towlower in the C locale leaves "\u00C4" and "\u00E4" different although
// NTFS treats them as the same name, and lowercasing would merge names NTFS
// keeps apart (Ohm sign and Omega).
inline std::wstring LowerCopy(std::wstring s) {
    bool ascii = true;
    for (wchar_t c : s) if (c >= 0x80) { ascii = false; break; }
    if (!ascii) {
        std::wstring up(s.size(), L'\0');
        if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, s.c_str(),
                          (int)s.size(), &up[0], (int)up.size(), nullptr,
                          nullptr, 0) == (int)s.size())
            s = std::move(up);
    }
    for (auto& c : s) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + 32);
    return s;
}

// The name of an entry as the disk stores it, empty if it cannot be read.
inline std::wstring StoredName(const std::wstring& path) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(ExtLongPath(path).c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return {};
    FindClose(h);
    return fd.cFileName;
}

// Do two paths that differ only in case name the same entry? In a
// case-sensitive folder they do not, and only the disk knows: compare the names
// it stores for the parts that differ. Equal spellings cost no query.
inline bool SameEntry(const std::wstring& a, const std::wstring& b) {
    const bool unc = a.rfind(L"\\\\", 0) == 0;
    size_t from = 0, part = 0;
    for (size_t end; from < a.size(); from = end + 1, ++part) {
        end = a.find(L'\\', from);
        if (end == std::wstring::npos) end = a.size();
        if (a.compare(from, end - from, b, from, end - from) == 0) continue;
        if (unc ? part < 4 : part == 0) continue; // server, share, drive letter
        const std::wstring name = StoredName(a.substr(0, end));
        if (name.empty() || name != StoredName(b.substr(0, end))) return false;
    }
    return true;
}

// The OS's localized message for a Win32 error, trailing CR/LF/space trimmed.
inline std::wstring WinErrText(DWORD err) {
    wchar_t* msg = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                                 FORMAT_MESSAGE_FROM_SYSTEM |
                                 FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, err, 0, (LPWSTR)&msg, 0, nullptr);
    std::wstring out = (n && msg) ? std::wstring(msg, n) : L"";
    if (msg) LocalFree(msg);
    while (!out.empty() &&
           (out.back() == L'\r' || out.back() == L'\n' || out.back() == L' '))
        out.pop_back();
    return out;
}

} // namespace acutil
