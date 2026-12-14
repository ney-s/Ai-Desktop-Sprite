#pragma once
#include <windows.h>

#define START_APP_RESULT_SIZE 256

/* False means there was no matching application. Other outcomes return a local message. */
BOOL StartApps_Open(const wchar_t *name, wchar_t result[START_APP_RESULT_SIZE]);
BOOL StartApps_Test(void);
