#include "InstallCore.h"
#include <compressapi.h>
#include <cstdio>
#include <cstring>

namespace
{
void ReportQuietError(const std::wstring& msg)
{
    HANDLE hErr = GetStdHandle(STD_ERROR_HANDLE);
    if (!hErr || hErr == INVALID_HANDLE_VALUE || GetFileType(hErr) == FILE_TYPE_UNKNOWN)
    {
        if (AttachConsole(ATTACH_PARENT_PROCESS))
        {
            FILE* err = nullptr;
            freopen_s(&err, "CONOUT$", "w", stderr);
        }
        std::fwprintf(stderr, L"%ls\n", msg.c_str());
        return;
    }

    int utf8Len = WideCharToMultiByte(CP_UTF8, 0, msg.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (utf8Len > 1)
    {
        std::string utf8(static_cast<size_t>(utf8Len - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, msg.c_str(), -1, utf8.data(), utf8Len, nullptr, nullptr);
        utf8.push_back('\n');
        DWORD written = 0;
        WriteFile(hErr, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    }
}

uint32_t ReadU32(const BYTE* p)
{
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

uint64_t ReadU64(const BYTE* p)
{
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

bool IsSafeRelativePayloadPath(const std::wstring& relPath)
{
    if (relPath.empty() || relPath.front() == L'\\' || relPath.front() == L'/' || relPath.find(L':') != std::wstring::npos)
        return false;

    size_t start = 0;
    while (start <= relPath.size())
    {
        const size_t sep = relPath.find_first_of(L"\\/", start);
        const std::wstring segment = (sep == std::wstring::npos) ? relPath.substr(start) : relPath.substr(start, sep - start);
        if (segment.empty() || segment == L"." || segment == L"..")
            return false;
        if (sep == std::wstring::npos)
            break;
        start = sep + 1;
    }
    return true;
}

bool ExtractEmbeddedPayload(
    HINSTANCE hInstance,
    const std::wstring& targetDir,
    const crmsetup::ProgressReporter* progress,
    uint64_t& outWrittenBytes,
    std::wstring& outErrMsg)
{
    HRSRC resInfo = FindResourceW(hInstance, MAKEINTRESOURCEW(101), RT_RCDATA);
    if (!resInfo)
    {
        outErrMsg = L"Embedded payload resource missing.";
        return false;
    }

    const DWORD resSize = SizeofResource(hInstance, resInfo);
    HGLOBAL resHandle = LoadResource(hInstance, resInfo);
    const BYTE* resBytes = resHandle ? static_cast<const BYTE*>(LockResource(resHandle)) : nullptr;
    if (!resBytes || resSize < 20 || std::memcmp(resBytes, "CRMZ", 4) != 0)
    {
        outErrMsg = L"Embedded payload header is invalid.";
        return false;
    }

    const uint64_t rawSize64 = ReadU64(resBytes + 4);
    const uint64_t compSize64 = ReadU64(resBytes + 12);
    if (rawSize64 == 0 || rawSize64 > 256ULL * 1024ULL * 1024ULL ||
        compSize64 == 0 || 20ULL + compSize64 > resSize)
    {
        outErrMsg = L"Embedded payload size is out of range.";
        return false;
    }

    DECOMPRESSOR_HANDLE decomp = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &decomp))
    {
        outErrMsg = std::wstring(L"CreateDecompressor failed: ") + crmsetup::FormatWin32Error(GetLastError());
        return false;
    }

    std::vector<BYTE> rawBuf(static_cast<size_t>(rawSize64));
    SIZE_T decompSize = 0;
    const BOOL ok = Decompress(
        decomp,
        resBytes + 20,
        static_cast<SIZE_T>(compSize64),
        rawBuf.data(),
        rawBuf.size(),
        &decompSize);
    const DWORD decompErr = GetLastError();
    CloseDecompressor(decomp);

    if (!ok || decompSize < 8 || std::memcmp(rawBuf.data(), "CRMP", 4) != 0)
    {
        outErrMsg = std::wstring(L"Payload decompression failed (res=") + std::to_wstring(resSize) +
                    L", comp=" + std::to_wstring(compSize64) +
                    L", raw=" + std::to_wstring(rawSize64) + L"): " +
                    crmsetup::FormatWin32Error(decompErr);
        return false;
    }

    size_t pos = 4;
    const uint32_t fileCount = ReadU32(rawBuf.data() + pos);
    pos += 4;
    outWrittenBytes = 0;

    for (uint32_t i = 0; i < fileCount; ++i)
    {
        if (pos + 4 > decompSize)
        {
            outErrMsg = L"Truncated payload entry header.";
            return false;
        }
        const uint32_t nameChars = ReadU32(rawBuf.data() + pos);
        pos += 4;
        const size_t nameBytes = static_cast<size_t>(nameChars) * sizeof(wchar_t);
        if (nameChars == 0 || pos + nameBytes + 4 > decompSize)
        {
            outErrMsg = L"Invalid payload filename record.";
            return false;
        }

        std::wstring relPath(reinterpret_cast<const wchar_t*>(rawBuf.data() + pos), nameChars);
        pos += nameBytes;
        if (!IsSafeRelativePayloadPath(relPath))
        {
            outErrMsg = L"Unsafe payload path entry.";
            return false;
        }

        const uint32_t dataSize = ReadU32(rawBuf.data() + pos);
        pos += 4;
        if (pos + dataSize > decompSize)
        {
            outErrMsg = L"Truncated payload file data.";
            return false;
        }

        const std::wstring dstPath = targetDir + L"\\" + relPath;
        const size_t lastSlash = dstPath.find_last_of(L"\\/");
        if (lastSlash != std::wstring::npos)
            crmsetup::EnsureDirRecursive(dstPath.substr(0, lastSlash));

        DWORD writeErr = ERROR_SUCCESS;
        if (!crmsetup::WriteBytesLockSafe(rawBuf.data() + pos, dataSize, dstPath, writeErr))
        {
            std::wstring hint;
            if (writeErr == ERROR_SHARING_VIOLATION || writeErr == ERROR_ACCESS_DENIED)
            {
                hint = crmsetup::L(
                    L"\n\nHint: The file may currently be locked by Windows Explorer. "
                    L"Please close Explorer windows (or sign out briefly) and try again.",
                    L"\n\nHinweis: Die Datei ist eventuell noch vom Windows Explorer gesperrt. "
                    L"Bitte Explorer-Fenster schließen (oder kurz abmelden) und erneut versuchen.");
            }
            outErrMsg =
                std::wstring(crmsetup::L(L"Failed to write:\n", L"Fehler beim Schreiben von:\n")) +
                dstPath + L"\n\n" + crmsetup::FormatWin32Error(writeErr) + hint;
            return false;
        }

        outWrittenBytes += dataSize;
        pos += dataSize;
        if (progress && fileCount > 0)
        {
            const int pct = 44 + static_cast<int>(((i + 1) * 38u) / fileCount);
            progress->Report(
                pct,
                std::wstring(crmsetup::L(L"Extracting ", L"Entpacke ")) + relPath + L"...");
        }
    }

    return true;
}
} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    const std::wstring selfPath = crmsetup::GetExecutablePath();
    const int exitCode = crmsetup::RunCodecSetupApp(
        hInstance,
        {},
        [&](const std::wstring& targetDir,
            const crmsetup::ProgressReporter* progress,
            uint64_t& outWrittenBytes,
            std::wstring& outErr) {
            if (progress)
                progress->Report(40, crmsetup::L(L"Cleaning target folder...", L"Zielordner wird bereinigt..."));
            crmsetup::CleanInstallDirectoryLockSafe(targetDir, selfPath);
            return ExtractEmbeddedPayload(hInstance, targetDir, progress, outWrittenBytes, outErr);
        },
        ReportQuietError);

    CoUninitialize();
    return exitCode;
}
