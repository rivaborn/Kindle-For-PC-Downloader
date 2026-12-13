// KindleContent.cpp - see KindleContent.h.

#include "KindleContent.h"

namespace kcontent {

namespace {

const wchar_t* const kPackagePattern = L"\\Packages\\AMZNKindle.AmazonKindleReadingApp_*";
const wchar_t* const kContentSubdir  = L"\\LocalState\\Classic\\Content";

bool IsDirectory(const std::wstring& path)
{
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

} // namespace

bool ContentFolder::Locate(std::wstring* err)
{
    m_path.clear();

    wchar_t base[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
    {
        if (err) *err = L"%LOCALAPPDATA% is not set.";
        return false;
    }

    const std::wstring packages = std::wstring(base) + L"\\Packages\\";
    const std::wstring pattern  = std::wstring(base) + kPackagePattern;

    // Normally exactly one package folder. If there are several (an old one left
    // behind by a reinstall), prefer the one that already has a Content folder.
    std::wstring fallback;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd,
                                FindExSearchLimitToDirectories, nullptr, 0);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;

            const std::wstring content = packages + fd.cFileName + kContentSubdir;
            if (IsDirectory(content)) { m_path = content; break; }
            if (fallback.empty()) fallback = content;
        }
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    if (m_path.empty()) m_path = fallback;
    if (m_path.empty())
    {
        if (err) *err = L"The Kindle app's data folder was not found under " + packages;
        return false;
    }
    return true;
}

bool ContentFolder::Has(const std::wstring& asin) const
{
    if (m_path.empty() || asin.empty()) return false;

    const std::wstring pattern = m_path + L"\\" + asin + L"_*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd,
                                FindExSearchLimitToDirectories, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return false;

    bool found = false;
    do
    {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { found = true; break; }
    }
    while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

} // namespace kcontent
