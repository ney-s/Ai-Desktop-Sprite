#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdarg.h>
#include <windows.h>

#include "core/log.h"

#include <wchar.h>

void Log_Write(const char *level, const char *fmt, ...)
{
    FILE *fp;
    SYSTEMTIME st;
    va_list ap;

    wchar_t path[MAX_PATH];
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", path, MAX_PATH);
    if (!len || len > MAX_PATH - 24) return;
    wcscat_s(path, MAX_PATH, L"\\AISprite");
    CreateDirectoryW(path, NULL);
    if (GetFileAttributesW(path) & FILE_ATTRIBUTE_REPARSE_POINT) return;
    wcscat_s(path, MAX_PATH, L"\\spirit.log");
    fp = _wfopen(path, L"a");
    if (!fp) {
        return;
    }

    GetLocalTime(&st);
    fprintf(fp, "[%04d-%02d-%02d %02d:%02d:%02d] [%s] ",
            st.wYear, st.wMonth, st.wDay,
            st.wHour, st.wMinute, st.wSecond,
            level ? level : "INFO");

    va_start(ap, fmt);
    vfprintf(fp, fmt, ap);
    va_end(ap);

    fputc('\n', fp);
    fclose(fp);
}
