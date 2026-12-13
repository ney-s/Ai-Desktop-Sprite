/* ============================================================
 * AI 桌面精灵 —— 第 5~6 天：大模型对话模块实现（纯 C）
 * ============================================================ */

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <winhttp.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "llm_client.h"
#include "thirdparty/cJSON.h"

#pragma comment(lib, "winhttp.lib")

/* ============================================================
 * 一、字符串小工具
 * ============================================================ */

static void CopyStr(char* dst, size_t size, const char* src)
{
    if (dst == NULL || size == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    _snprintf(dst, size, "%s", src);
    dst[size - 1] = '\0';
}

/* UTF-8 转宽字符，返回输出缓冲区；失败返回空串 */
static const wchar_t* Utf8ToWide(const char* text, wchar_t* out, int cap)
{
    int len;

    if (out == NULL || cap <= 0) {
        return L"";
    }
    out[0] = L'\0';
    if (text == NULL || text[0] == '\0') {
        return out;
    }

    len = MultiByteToWideChar(CP_UTF8, 0, text, -1, out, cap);
    if (len <= 0) {
        out[0] = L'\0';
    }
    return out;
}

/* 宽字符转 UTF-8 */
static void WideToUtf8(const wchar_t* text, char* out, int cap)
{
    if (out == NULL || cap <= 0) {
        return;
    }
    out[0] = '\0';
    if (text == NULL) {
        return;
    }
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out, cap, NULL, NULL);
    out[cap - 1] = '\0';
}

/* 从 JSON 对象里安全地取一个字符串字段 */
static void GetJsonString(cJSON* object, const char* key,
                          const char* default_value, char* out, size_t size)
{
    cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);

    if (cJSON_IsString(item) && item->valuestring != NULL) {
        CopyStr(out, size, item->valuestring);
    } else {
        CopyStr(out, size, default_value);
    }
}

/* 判断 API Key 是否还是占位符 */
int LLM_IsPlaceholderKey(const char* key)
{
    if (key == NULL || key[0] == '\0') {
        return 1;
    }
    if (strcmp(key, "YOUR_API_KEY_HERE") == 0 || strcmp(key, "YOUR_API_KEY") == 0) {
        return 1;
    }
    if (strstr(key, "在这里") != NULL) {
        return 1;
    }
    return 0;
}

/* ============================================================
 * 二、读取配置
 * ============================================================ */

int LLM_LoadConfig(const wchar_t* path, LLMConfig* cfg, char* err, size_t err_size)
{
    FILE* file;
    long file_size;
    char* text;
    size_t read_size;
    cJSON* root;
    cJSON* mock_item;
    cJSON* rounds_item;

    if (cfg == NULL) {
        CopyStr(err, err_size, "内部错误：配置指针为空");
        return 0;
    }
    memset(cfg, 0, sizeof(*cfg));

    file = _wfopen(path, L"rb");
    if (file == NULL) {
        _snprintf(err, err_size, "找不到配置文件，请把 config.json 放在程序目录");
        err[err_size - 1] = '\0';
        return 0;
    }

    fseek(file, 0, SEEK_END);
    file_size = ftell(file);
    fseek(file, 0, SEEK_SET);
    if (file_size < 0) {
        fclose(file);
        CopyStr(err, err_size, "config.json 读取失败");
        return 0;
    }

    text = (char*)malloc((size_t)file_size + 1);
    if (text == NULL) {
        fclose(file);
        CopyStr(err, err_size, "内存不足");
        return 0;
    }

    read_size = fread(text, 1, (size_t)file_size, file);
    fclose(file);
    text[read_size] = '\0';

    /* 去掉 UTF-8 BOM，否则 cJSON 解析失败 */
    if (read_size >= 3 &&
        (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF) {
        memmove(text, text + 3, read_size - 3 + 1);
    }

    root = cJSON_Parse(text);
    free(text);
    if (root == NULL) {
        CopyStr(err, err_size, "config.json 不是合法的 JSON");
        return 0;
    }

    GetJsonString(root, "api_url",
                  "https://api.deepseek.com/v1/chat/completions",
                  cfg->api_url, sizeof(cfg->api_url));
    GetJsonString(root, "api_key", "", cfg->api_key, sizeof(cfg->api_key));
    GetJsonString(root, "model", "deepseek-chat", cfg->model, sizeof(cfg->model));
    GetJsonString(root, "system_prompt",
                  "你是用户的桌面精灵小蓝，回答要简洁、友好，使用中文。",
                  cfg->system_prompt, sizeof(cfg->system_prompt));

    rounds_item = cJSON_GetObjectItemCaseSensitive(root, "max_rounds");
    cfg->max_rounds = cJSON_IsNumber(rounds_item) ? rounds_item->valueint : 10;
    if (cfg->max_rounds < 1) {
        cfg->max_rounds = 1;
    }
    if (cfg->max_rounds > 50) {
        cfg->max_rounds = 50;
    }

    cfg->mock = 0;
    mock_item = cJSON_GetObjectItemCaseSensitive(root, "mock");
    if (cJSON_IsBool(mock_item) && cJSON_IsTrue(mock_item)) {
        cfg->mock = 1;
    }

    /* 没填 Key 时自动进入本地模拟模式，方便先把对话流程跑通 */
    if (LLM_IsPlaceholderKey(cfg->api_key)) {
        cfg->mock = 1;
    }

    cJSON_Delete(root);

    if (!cfg->mock && cfg->api_url[0] == '\0') {
        CopyStr(err, err_size, "config.json 里缺少 api_url");
        return 0;
    }

    return 1;
}

/* ============================================================
 * 三、HTTP 请求
 * ============================================================ */

/* 把 https://host:port/path 拆成 WinHTTP 需要的主机、端口和路径 */
static int ParseUrl(const char* url, wchar_t* host, int host_cap,
                    INTERNET_PORT* port, wchar_t* path, int path_cap,
                    int* use_https)
{
    const char* rest;
    const char* slash;
    const char* colon;
    char host_port[256];
    size_t host_len;
    size_t path_len;

    *use_https = 1;
    if (strncmp(url, "https://", 8) == 0) {
        rest = url + 8;
        *port = 443;
    } else if (strncmp(url, "http://", 7) == 0) {
        rest = url + 7;
        *port = 80;
        *use_https = 0;
    } else {
        return 0;
    }

    slash = strchr(rest, '/');
    if (slash == NULL) {
        host_len = strlen(rest);
        path_len = 1;
    } else {
        host_len = (size_t)(slash - rest);
        path_len = strlen(slash);
    }

    if (host_len == 0 || host_len >= sizeof(host_port)) {
        return 0;
    }

    memcpy(host_port, rest, host_len);
    host_port[host_len] = '\0';

    colon = strchr(host_port, ':');
    if (colon != NULL) {
        int value = atoi(colon + 1);

        if (value > 0 && value < 65536) {
            *port = (INTERNET_PORT)value;
        }
        host_port[colon - host_port] = '\0';
    }

    Utf8ToWide(host_port, host, host_cap);
    if (slash == NULL) {
        Utf8ToWide("/", path, path_cap);
    } else {
        char path_text[1024];

        if (path_len >= sizeof(path_text)) {
            return 0;
        }
        memcpy(path_text, slash, path_len);
        path_text[path_len] = '\0';
        Utf8ToWide(path_text, path, path_cap);
    }

    return host[0] != L'\0' && path[0] != L'\0';
}

/* 追加一段文本到动态缓冲区 */
static int AppendText(char** buffer, size_t* length, size_t* capacity,
                      const char* text, DWORD size)
{
    size_t need = *length + size + 1;
    char* grown;

    if (need > *capacity) {
        size_t new_capacity = *capacity == 0 ? 4096 : *capacity;

        while (new_capacity < need) {
            new_capacity *= 2;
        }
        grown = (char*)realloc(*buffer, new_capacity);
        if (grown == NULL) {
            return 0;
        }
        *buffer = grown;
        *capacity = new_capacity;
    }

    memcpy(*buffer + *length, text, size);
    *length += size;
    (*buffer)[*length] = '\0';
    return 1;
}

/*
 * 发送 POST 请求，返回响应正文。
 * 返回 1 只代表 HTTP 通信成功，业务状态码由 http_status 带出。
 */
static int HttpPostJson(const char* url, const char* api_key, const char* body,
                        char** response, DWORD* http_status,
                        char* err, size_t err_size)
{
    HINTERNET session = NULL;
    HINTERNET connection = NULL;
    HINTERNET request = NULL;
    wchar_t host[256];
    wchar_t path[1024];
    wchar_t wide_key[LLM_KEY_MAX * 2];
    wchar_t headers[LLM_KEY_MAX * 2 + 128];
    INTERNET_PORT port = 0;
    int use_https = 0;
    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    DWORD available = 0;
    size_t length = 0;
    size_t capacity = 0;
    int ok = 0;

    *response = NULL;
    *http_status = 0;

    if (!ParseUrl(url, host, 256, &port, path, 1024, &use_https)) {
        _snprintf(err, err_size, "接口地址格式不正确：%s", url);
        err[err_size - 1] = '\0';
        return 0;
    }

    session = WinHttpOpen(L"AI-Desktop-Sprite/1.0",
                          WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                          WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS,
                          0);
    if (session == NULL) {
        _snprintf(err, err_size, "WinHttpOpen 失败，错误码 %lu", (unsigned long)GetLastError());
        return 0;
    }

    /* 解析 15 秒、连接 15 秒、发送 30 秒、接收 60 秒 */
    WinHttpSetTimeouts(session, 15000, 15000, 30000, 60000);

    connection = WinHttpConnect(session, host, port, 0);
    if (connection == NULL) {
        CopyStr(err, err_size, "无法连接服务器，请检查网络或 api_url");
        goto cleanup;
    }

    request = WinHttpOpenRequest(connection, L"POST", path, NULL,
                                 WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 use_https ? WINHTTP_FLAG_SECURE : 0);
    if (request == NULL) {
        _snprintf(err, err_size, "创建 HTTPS 请求失败，错误码 %lu", (unsigned long)GetLastError());
        goto cleanup;
    }

    Utf8ToWide(api_key, wide_key, (int)(sizeof(wide_key) / sizeof(wide_key[0])));
    _snwprintf(headers, sizeof(headers) / sizeof(headers[0]),
               L"Content-Type: application/json\r\n"
               L"Authorization: Bearer %s\r\n", wide_key);

    if (!WinHttpAddRequestHeaders(request, headers, (DWORD)-1L,
                                  WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
        _snprintf(err, err_size, "设置请求头失败，错误码 %lu", (unsigned long)GetLastError());
        goto cleanup;
    }

    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            (LPVOID)body, (DWORD)strlen(body),
                            (DWORD)strlen(body), 0)) {
        _snprintf(err, err_size, "发送请求失败，错误码 %lu", (unsigned long)GetLastError());
        goto cleanup;
    }

    if (!WinHttpReceiveResponse(request, NULL)) {
        _snprintf(err, err_size, "接收响应失败，错误码 %lu", (unsigned long)GetLastError());
        goto cleanup;
    }

    if (!WinHttpQueryHeaders(request,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX,
                             &status_code, &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
        status_code = 0;
    }
    *http_status = status_code;

    for (;;) {
        DWORD read_size = 0;
        char chunk[8192];

        if (!WinHttpQueryDataAvailable(request, &available)) {
            _snprintf(err, err_size, "读取响应长度失败，错误码 %lu", (unsigned long)GetLastError());
            goto cleanup;
        }
        if (available == 0) {
            break;
        }
        if (available > sizeof(chunk)) {
            available = (DWORD)sizeof(chunk);
        }

        if (!WinHttpReadData(request, chunk, available, &read_size)) {
            _snprintf(err, err_size, "读取响应内容失败，错误码 %lu", (unsigned long)GetLastError());
            goto cleanup;
        }
        if (read_size == 0) {
            break;
        }
        if (!AppendText(response, &length, &capacity, chunk, read_size)) {
            CopyStr(err, err_size, "内存不足，无法保存响应");
            goto cleanup;
        }
    }

    if (*response == NULL) {
        *response = (char*)malloc(1);
        if (*response == NULL) {
            CopyStr(err, err_size, "内存不足");
            goto cleanup;
        }
        (*response)[0] = '\0';
    }

    ok = 1;

cleanup:
    if (request != NULL) {
        WinHttpCloseHandle(request);
    }
    if (connection != NULL) {
        WinHttpCloseHandle(connection);
    }
    if (session != NULL) {
        WinHttpCloseHandle(session);
    }
    return ok;
}

/* ============================================================
 * 四、对外接口
 * ============================================================ */

int LLM_Request(const LLMConfig* cfg, const ChatMessage* messages, int count,
                char* reply, size_t reply_size, char* err, size_t err_size)
{
    cJSON* root = NULL;
    cJSON* message_array = NULL;
    char* body_text = NULL;
    char* response = NULL;
    DWORD http_status = 0;
    int i;

    if (reply != NULL && reply_size > 0) {
        reply[0] = '\0';
    }
    if (err != NULL && err_size > 0) {
        err[0] = '\0';
    }
    if (cfg == NULL || reply == NULL || reply_size == 0) {
        CopyStr(err, err_size, "内部错误：参数为空");
        return 0;
    }

    /* --- 本地模拟模式：不需要网络，方便先测通整个对话流程 --- */
    if (cfg->mock) {
        const char* user_text = "";

        for (i = count - 1; i >= 0; i--) {
            if (strcmp(messages[i].role, "user") == 0) {
                user_text = messages[i].content;
                break;
            }
        }

        _snprintf(reply, reply_size,
                  "（本地模拟回复）我听到你说：“%s”。\n"
                  "现在还没有配置真实 API Key，打开 config.json 填好 Key 就能联网对话了。",
                  user_text);
        reply[reply_size - 1] = '\0';
        return 1;
    }

    /* --- 1. 用 cJSON 组装请求 --- */
    root = cJSON_CreateObject();
    if (root == NULL) {
        CopyStr(err, err_size, "创建 JSON 失败");
        return 0;
    }

    cJSON_AddStringToObject(root, "model", cfg->model);
    cJSON_AddBoolToObject(root, "stream", 0);
    cJSON_AddNumberToObject(root, "temperature", 0.7);

    message_array = cJSON_AddArrayToObject(root, "messages");
    for (i = 0; i < count; i++) {
        cJSON* item = cJSON_CreateObject();

        if (item == NULL) {
            continue;
        }
        cJSON_AddStringToObject(item, "role", messages[i].role);
        cJSON_AddStringToObject(item, "content", messages[i].content);
        cJSON_AddItemToArray(message_array, item);
    }

    body_text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    if (body_text == NULL) {
        CopyStr(err, err_size, "生成请求 JSON 失败");
        return 0;
    }

    /* --- 2. 发送 HTTPS 请求 --- */
    if (!HttpPostJson(cfg->api_url, cfg->api_key, body_text,
                      &response, &http_status, err, err_size)) {
        cJSON_free(body_text);
        if (response != NULL) {
            free(response);
        }
        return 0;
    }
    cJSON_free(body_text);

    /* --- 3. HTTP 状态码不是 200，尽量把服务端错误信息取出来 --- */
    if (http_status != 200) {
        const char* detail = response;
        cJSON* error_root = cJSON_Parse(response);

        if (error_root != NULL) {
            cJSON* error_obj = cJSON_GetObjectItemCaseSensitive(error_root, "error");

            if (error_obj != NULL) {
                cJSON* message = cJSON_GetObjectItemCaseSensitive(error_obj, "message");

                if (cJSON_IsString(message) && message->valuestring != NULL &&
                    message->valuestring[0] != '\0') {
                    detail = message->valuestring;
                }
            }
        }

        _snprintf(err, err_size, "HTTP %lu：%s", (unsigned long)http_status, detail);
        err[err_size - 1] = '\0';

        if (error_root != NULL) {
            cJSON_Delete(error_root);
        }
        free(response);
        return 0;
    }

    /* --- 4. 解析 choices[0].message.content --- */
    {
        cJSON* response_root = cJSON_Parse(response);
        cJSON* choices;
        cJSON* first_choice;
        cJSON* message;
        cJSON* content;

        if (response_root == NULL) {
            _snprintf(err, err_size, "模型返回的不是合法 JSON：%s", response);
            err[err_size - 1] = '\0';
            free(response);
            return 0;
        }

        choices = cJSON_GetObjectItemCaseSensitive(response_root, "choices");
        if (!cJSON_IsArray(choices) || cJSON_GetArraySize(choices) == 0) {
            cJSON_Delete(response_root);
            _snprintf(err, err_size, "模型返回里没有 choices：%s", response);
            err[err_size - 1] = '\0';
            free(response);
            return 0;
        }

        first_choice = cJSON_GetArrayItem(choices, 0);
        message = cJSON_GetObjectItemCaseSensitive(first_choice, "message");
        content = cJSON_GetObjectItemCaseSensitive(message, "content");

        if (!cJSON_IsString(content) || content->valuestring == NULL) {
            cJSON_Delete(response_root);
            _snprintf(err, err_size, "模型返回里没有文本内容：%s", response);
            err[err_size - 1] = '\0';
            free(response);
            return 0;
        }

        CopyStr(reply, reply_size, content->valuestring);
        cJSON_Delete(response_root);
    }

    free(response);
    return 1;
}
