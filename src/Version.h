#pragma once

#ifndef CRM_VER_MAJOR
#define CRM_VER_MAJOR 0
#endif
#ifndef CRM_VER_MINOR
#define CRM_VER_MINOR 1
#endif
#ifndef CRM_VER_PATCH
#define CRM_VER_PATCH 0
#endif

#define CRM_STR_HELPER(x) #x
#define CRM_STR(x) CRM_STR_HELPER(x)
#define CRM_PASTE(a, b) a##b
#define CRM_WIDEN(s) CRM_PASTE(L, s)
#define CRM_WSTR(x) CRM_WIDEN(CRM_STR(x))

#define CRM_VER_STR_A CRM_STR(CRM_VER_MAJOR) "." CRM_STR(CRM_VER_MINOR) "." CRM_STR(CRM_VER_PATCH) ".0"
#define CRM_VER_STR_W CRM_WSTR(CRM_VER_MAJOR) L"." CRM_WSTR(CRM_VER_MINOR) L"." CRM_WSTR(CRM_VER_PATCH) L".0"
