#pragma once
#include <windows.h>

#define SEARCH_SOURCE_LIMIT 4
#define SEARCH_URL_SIZE 1024
#define SEARCH_TITLE_SIZE 160
#define SEARCH_SNIPPET_SIZE 361

typedef struct {
    wchar_t url[SEARCH_URL_SIZE];
    wchar_t title[SEARCH_TITLE_SIZE];
    wchar_t snippet[SEARCH_SNIPPET_SIZE];
} SearchSource;

BOOL SearchSource_IsWebUrl(const wchar_t *url);
