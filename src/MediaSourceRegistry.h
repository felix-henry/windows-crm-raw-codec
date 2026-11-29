#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

HRESULT RegisterCrmMediaSource(HMODULE moduleHandle, HKEY regRoot);
HRESULT UnregisterCrmMediaSource(HKEY regRoot);
