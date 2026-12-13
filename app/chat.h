#pragma once
#include <windows.h>
#include "deepseek_client.h"

#define CHAT_PART (WM_APP + 1)
#define CHAT_TOOL (WM_APP + 2)
#define CHAT_DONE (WM_APP + 3)
#define MAX_ROUNDS 10
#define SEARCH_SOURCE_LIMIT 4
#define SEARCH_URL_SIZE 1024
#define SEARCH_TITLE_SIZE 160

typedef struct {
    wchar_t url[SEARCH_URL_SIZE];
    wchar_t title[SEARCH_TITLE_SIZE];
} SearchSource;

typedef struct {
    wchar_t error[DS_ERROR_SIZE];
    SearchSource sources[SEARCH_SOURCE_LIMIT];
    int source_count;
    BOOL web_search;
} ChatResult;

typedef struct {
    wchar_t *user[MAX_ROUNDS], *answer[MAX_ROUNDS];
    int count;
} History;

typedef struct {
    char id[160], name[80], arguments[2048];
} ToolCall;

void Chat_Clear(History *history);
void Chat_Remember(History *history, const wchar_t *question, const wchar_t *answer);
BOOL Chat_Start(HWND owner, const History *history, const wchar_t *question, BOOL web_search);
BOOL Chat_TestStream(void);
int RunChecks(void);
