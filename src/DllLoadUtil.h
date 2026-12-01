#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <mutex>
#include <string>

namespace crm::dll
{

inline std::wstring GetModuleDir(HMODULE moduleHandle)
{
    if (!moduleHandle)
        return {};

    std::wstring path(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD len = GetModuleFileNameW(moduleHandle, path.data(), static_cast<DWORD>(path.size()));
        if (len == 0)
            return {};
        if (len < path.size() - 1)
        {
            path.resize(len);
            break;
        }
        if (path.size() >= 32768)
            return {};
        path.resize(path.size() * 2);
    }

    const size_t slash = path.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? std::wstring{} : path.substr(0, slash + 1);
}

class SiblingLibRawLoader
{
public:
    bool EnsureLoaded(HMODULE ownerModule)
    {
        if (librawHandle_.load(std::memory_order_acquire) != nullptr)
            return true;

        std::lock_guard<std::mutex> lock(mutex_);
        if (librawHandle_.load(std::memory_order_relaxed) != nullptr)
            return true;

        const std::wstring dir = GetModuleDir(ownerModule);
        if (!dir.empty())
        {
            constexpr DWORD kSafeLoadFlags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
            if (!vcompHandle_)
            {
                const std::wstring vcompPath = dir + L"vcomp140.dll";
                vcompHandle_ = LoadLibraryExW(vcompPath.c_str(), nullptr, kSafeLoadFlags);
            }

            const std::wstring librawPath = dir + L"libraw.dll";
            HMODULE mod = LoadLibraryExW(librawPath.c_str(), nullptr, kSafeLoadFlags);
            if (mod)
            {
                librawHandle_.store(mod, std::memory_order_release);
                return true;
            }
        }
        return false;
    }

private:
    std::mutex mutex_;
    HMODULE vcompHandle_ = nullptr;
    std::atomic<HMODULE> librawHandle_{nullptr};
};

} // namespace crm::dll
