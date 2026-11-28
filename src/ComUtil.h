#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// Ensures COM is initialized on the calling thread without disrupting threads
// that already run in STA or MTA apartments.
class ComInitGuard
{
public:
    ComInitGuard()
    {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        shouldUninit_ = (hr == S_OK || hr == S_FALSE);
    }

    ~ComInitGuard()
    {
        if (shouldUninit_)
            CoUninitialize();
    }

    ComInitGuard(const ComInitGuard&) = delete;
    ComInitGuard& operator=(const ComInitGuard&) = delete;

private:
    bool shouldUninit_ = false;
};
