#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

HRESULT RegisterCRMCodec(HMODULE moduleHandle, HKEY regRoot);
HRESULT UnregisterCRMCodec(HKEY regRoot);
