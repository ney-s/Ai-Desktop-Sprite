#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdarg.h>
#include <windows.h>

#include "core/log.h"

#define LOG_FILE "spirit.log"

void Log_Write(const char *level, const char *fmt, ...)
{
    FILE *fp;
    SYSTEMTIME st;
    va_list ap;

    fp = fopen(LOG_FILE, "a");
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