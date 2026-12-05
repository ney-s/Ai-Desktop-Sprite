#include "deepseek_client.h"
#include "cJSON.h"
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#pragma comment(lib, "winhttp.lib")

static char *encode_utf8(const wchar_t *s)
{
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, NULL, 0, NULL, NULL);
    char *p = size ? malloc((size_t)size) : NULL;
    if (p && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, p, size, NULL, NULL)) {
        free(p);
        return NULL;
    }
    return p;
}

static wchar_t *decode_utf8(const char *s)
{
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *p = size ? calloc((size_t)size, sizeof(*p)) : NULL;
    if (p && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, p, size)) {
        free(p);
        return NULL;
    }
    return p;
}

static char *build_body(const wchar_t *question)
{
    char *utf8 = encode_utf8(question);
    cJSON *root = cJSON_CreateObject();
    cJSON *messages = NULL, *message = NULL;
    char *body = NULL;
    if (!utf8 || !root || !cJSON_AddStringToObject(root, "model", "deepseek-flash")
        || !cJSON_AddFalseToObject(root, "stream")) goto done;
    messages = cJSON_AddArrayToObject(root, "messages");
    message = cJSON_CreateObject();
    if (messages && message && cJSON_AddItemToArray(messages, message)) {
        if (cJSON_AddStringToObject(message, "role", "user")
            && cJSON_AddStringToObject(message, "content", utf8))
            body = cJSON_PrintUnformatted(root);
    } else {
        cJSON_Delete(message);
    }
done:
    cJSON_Delete(root);
    free(utf8);
    return body;
}

static char *read_body(HINTERNET request, wchar_t *error)
{
    const size_t limit = 8 * 1024 * 1024;
    char chunk[8192];
    size_t size = 0, capacity = sizeof(chunk);
    char *data = malloc(capacity);
    if (!data) goto memory_error;
    for (;;) {
        DWORD count;
        if (!WinHttpReadData(request, chunk, sizeof(chunk), &count)) {
            swprintf_s(error, DS_ERROR_SIZE, L"Read response failed (Windows %lu).", GetLastError());
            break;
        }
        if (!count) {
            data[size] = '\0';
            return data;
        }
        if (size + count > limit) {
            wcscpy_s(error, DS_ERROR_SIZE, L"Response exceeds 8 MiB.");
            break;
        }
        if (size + count + 1 > capacity) {
            size_t next = capacity * 2;
            if (next < size + count + 1) next = size + count + 1;
            char *grown = realloc(data, next);
            if (!grown) goto memory_error;
            capacity = next;
            data = grown;
        }
        memcpy(data + size, chunk, count);
        size += count;
    }
    free(data);
    return NULL;
memory_error:
    free(data);
    wcscpy_s(error, DS_ERROR_SIZE, L"Out of memory.");
    return NULL;
}

int deepseek_chat(const wchar_t *question, wchar_t **reply, wchar_t error[DS_ERROR_SIZE])
{
    HINTERNET session = NULL, host = NULL, request = NULL;
    wchar_t key[512] = {0}, headers[600] = {0};
    char *body = NULL, *data = NULL;
    cJSON *json = NULL;
    DWORD status = 0, status_size = sizeof(status);
    if (!reply || !error) return 0;
    *reply = NULL;
    error[0] = L'\0';
    if (!question || !*question) {
        wcscpy_s(error, DS_ERROR_SIZE, L"Enter a question.");
        return 0;
    }
    DWORD n = GetEnvironmentVariableW(L"DEEPSEEK_API_KEY", key, _countof(key));
    if (!n || n >= _countof(key) || wcspbrk(key, L"\r\n")) {
        wcscpy_s(error, DS_ERROR_SIZE, L"Check DEEPSEEK_API_KEY and restart Visual Studio.");
        goto done;
    }
    swprintf_s(headers, _countof(headers),
        L"Content-Type: application/json\r\nAuthorization: Bearer %ls\r\n", key);
    body = build_body(question);
    if (!body || strlen(body) > MAXDWORD) {
        wcscpy_s(error, DS_ERROR_SIZE, L"Could not encode question.");
        goto done;
    }
    session = WinHttpOpen(L"AI-Sprite/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session || !WinHttpSetTimeouts(session, 10000, 15000, 30000, 90000)) goto net_error;
    host = WinHttpConnect(session, L"api.deepseek.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!host) goto net_error;
    request = WinHttpOpenRequest(host, L"POST", L"/chat/completions", NULL,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request) goto net_error;
    DWORD length = (DWORD)strlen(body);
    if (!WinHttpSendRequest(request, headers, (DWORD)wcslen(headers), body, length, length, 0)
        || !WinHttpReceiveResponse(request, NULL)
        || !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX)) goto net_error;
    if (status != 200) {
        swprintf_s(error, DS_ERROR_SIZE, L"DeepSeek returned HTTP %lu.", status);
        goto done;
    }
    data = read_body(request, error);
    if (!data) goto done;
    json = cJSON_Parse(data);
    const cJSON *choices = cJSON_GetObjectItemCaseSensitive(json, "choices");
    const cJSON *first = cJSON_IsArray(choices) ? cJSON_GetArrayItem(choices, 0) : NULL;
    const cJSON *message = cJSON_GetObjectItemCaseSensitive(first, "message");
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(message, "content"));
    if (!text || !*text || !(*reply = decode_utf8(text)))
        wcscpy_s(error, DS_ERROR_SIZE, L"Response contains no readable reply.");
    goto done;
net_error:
    swprintf_s(error, DS_ERROR_SIZE, L"HTTPS request failed (Windows %lu).", GetLastError());
done:
    cJSON_Delete(json);
    free(data);
    cJSON_free(body);
    if (request) WinHttpCloseHandle(request);
    if (host) WinHttpCloseHandle(host);
    if (session) WinHttpCloseHandle(session);
    SecureZeroMemory(key, sizeof(key));
    SecureZeroMemory(headers, sizeof(headers));
    return *reply != NULL;
}

void deepseek_free_reply(wchar_t *reply)
{
    free(reply);
}
