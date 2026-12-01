#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

HRESULT RegisterCrmVideoDecoder(HMODULE moduleHandle, HKEY regRoot);
HRESULT UnregisterCrmVideoDecoder(HKEY regRoot);
