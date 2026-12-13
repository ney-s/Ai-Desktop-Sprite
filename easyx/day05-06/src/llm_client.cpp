﻿/* ============================================================
 * AI 桌面精灵 —— 第 5~6 天：大模型对话模块实现
 * ============================================================ */

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

/* 让源码里的中文字符串按 UTF-8 编码，配合 SetConsoleOutputCP(CP_UTF8) 使用 */
#pragma execution_character_set("utf-8")

#include <windows.h>
#include <winhttp.h>

#include <cstdlib>
#include <fstream>
#include <sstream>

#include "llm_client.h"
#include "thirdparty/cJSON.h"

#pragma comment(lib, "winhttp.lib")

/* ============================================================
 * 一、小工具
 * ============================================================ */

/* UTF-8 字符串转宽字符，WinHTTP 的网址和请求头需要宽字符 */
static std::wstring Utf8ToWide(const std::string& text)
{
    int len;
    std::wstring result;

    if (text.empty()) {
        return L"";
    }

    len = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(), NULL, 0);
    if (len <= 0) {
        return L"";
    }

    result.resize(len);
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(),
                        &result[0], len);
    return result;
}

/* 从 JSON 对象里安全地取一个字符串字段 */
static std::string GetJsonString(cJSON* object, const char* key,
                                 const std::string& default_value = "")
{
    cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key);

    if (cJSON_IsString(item) && item->valuestring != NULL) {
        return item->valuestring;
    }
    return default_value;
}

/* 判断 API Key 是否还是占位符 */
static bool IsPlaceholderKey(const std::string& key)
{
    if (key.empty()) {
        return true;
    }
    if (key == "YOUR_API_KEY_HERE" || key == "YOUR_API_KEY") {
        return true;
    }
    if (key.find("在这里") != std::string::npos) {
        return true;
    }
    return false;
}

/* ============================================================
 * 二、读取配置
 * ============================================================ */

bool LLM_LoadConfig(const std::string& path, LLMConfig& cfg, std::string& err)
{
    std::ifstream file(path.c_str(), std::ios::binary);
    std::ostringstream buffer;
    std::string text;
    cJSON* root;
    cJSON* mock_item;
    cJSON* rounds_item;

    if (!file.is_open()) {
        err = "找不到配置文件：" + path;
        return false;
    }

    buffer << file.rdbuf();
    text = buffer.str();

    /* 如果文件带 UTF-8 BOM，先去掉，否则 cJSON 解析失败 */
    if (text.size() >= 3 &&
        (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF) {
        text.erase(0, 3);
    }

    root = cJSON_Parse(text.c_str());
    if (root == NULL) {
        err = "config.json 不是合法的 JSON";
        return false;
    }

    cfg.api_url       = GetJsonString(root, "api_url",
                                      "https://api.deepseek.com/v1/chat/completions");
    cfg.api_key       = GetJsonString(root, "api_key", "");
    cfg.model         = GetJsonString(root, "model", "deepseek-chat");
    cfg.system_prompt = GetJsonString(root, "system_prompt",
                                      "你是用户的桌面精灵小蓝，回答要简洁、友好，使用中文。");

    rounds_item = cJSON_GetObjectItemCaseSensitive(root, "max_rounds");
    cfg.max_rounds = cJSON_IsNumber(rounds_item) ? rounds_item->valueint : 10;
    if (cfg.max_rounds < 1) {
        cfg.max_rounds = 1;
    }
    if (cfg.max_rounds > 50) {
        cfg.max_rounds = 50;
    }

    cfg.mock = false;
    mock_item = cJSON_GetObjectItemCaseSensitive(root, "mock");
    if (cJSON_IsBool(mock_item) && cJSON_IsTrue(mock_item)) {
        cfg.mock = true;
    }

    /* 没填 Key 时自动进入本地模拟模式，方便先把对话流程跑通 */
    if (IsPlaceholderKey(cfg.api_key)) {
        cfg.mock = true;
    }

    cJSON_Delete(root);

    if (!cfg.mock && cfg.api_url.empty()) {
        err = "config.json 里缺少 api_url";
        return false;
    }

    return true;
}

/* ============================================================
 * 三、HTTP 请求
 * ============================================================ */

/* 把 https://host:port/path 拆成 WinHTTP 需要的主机、端口和路径 */
static bool ParseUrl(const std::string& url,
                     std::wstring& host,
                     INTERNET_PORT& port,
                     std::wstring& path,
                     bool& use_https)
{
    std::string rest;
    std::string host_port;
    std::string path_part;
    std::string port_text;
    size_t slash_pos;
    size_t colon_pos;

    if (url.compare(0, 8, "https://") == 0) {
        use_https = true;
        rest = url.substr(8);
        port = 443;
    } else if (url.compare(0, 7, "http://") == 0) {
        use_https = false;
        rest = url.substr(7);
        port = 80;
    } else {
        return false;
    }

    slash_pos = rest.find('/');
    if (slash_pos == std::string::npos) {
        host_port = rest;
        path_part = "/";
    } else {
        host_port = rest.substr(0, slash_pos);
        path_part = rest.substr(slash_pos);
    }

    colon_pos = host_port.find(':');
    if (colon_pos != std::string::npos) {
        port_text = host_port.substr(colon_pos + 1);
        port = (INTERNET_PORT)atoi(port_text.c_str());
        host_port = host_port.substr(0, colon_pos);
    }

    host = Utf8ToWide(host_port);
    path = Utf8ToWide(path_part);

    return !host.empty() && !path.empty();
}

/*
 * 发送 POST 请求，返回响应正文。
 * 返回 true 只代表 HTTP 通信成功，业务状态码由 http_status 带出。
 */
static bool HttpPostJson(const std::string& url,
                         const std::string& api_key,
                         const std::string& body,
                         std::string& response,
                         DWORD& http_status,
                         std::string& err)
{
    HINTERNET session = NULL;
    HINTERNET connection = NULL;
    HINTERNET request = NULL;
    std::wstring host;
    std::wstring path;
    std::wstring request_headers;
    INTERNET_PORT port = 0;
    bool use_https = false;
    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    DWORD available = 0;

    response.clear();
    http_status = 0;

    auto cleanup = [&]() {
        if (request != NULL) {
            WinHttpCloseHandle(request);
            request = NULL;
        }
        if (connection != NULL) {
            WinHttpCloseHandle(connection);
            connection = NULL;
        }
        if (session != NULL) {
            WinHttpCloseHandle(session);
            session = NULL;
        }
    };

    if (!ParseUrl(url, host, port, path, use_https)) {
        err = "接口地址格式不正确：" + url;
        return false;
    }

    session = WinHttpOpen(L"AI-Desktop-Sprite/1.0",
                          WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                          WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS,
                          0);
    if (session == NULL) {
        err = "WinHttpOpen 失败，错误码 " + std::to_string(GetLastError());
        cleanup();
        return false;
    }

    /* 解析 15 秒、连接 15 秒、发送 30 秒、接收 60 秒 */
    WinHttpSetTimeouts(session, 15000, 15000, 30000, 60000);

    connection = WinHttpConnect(session, host.c_str(), port, 0);
    if (connection == NULL) {
        err = "无法连接服务器，请检查网络或 api_url";
        cleanup();
        return false;
    }

    request = WinHttpOpenRequest(connection,
                                 L"POST",
                                 path.c_str(),
                                 NULL,
                                 WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 use_https ? WINHTTP_FLAG_SECURE : 0);
    if (request == NULL) {
        err = "创建 HTTPS 请求失败，错误码 " + std::to_string(GetLastError());
        cleanup();
        return false;
    }

    request_headers = L"Content-Type: application/json\r\n";
    request_headers += L"Authorization: Bearer ";
    request_headers += Utf8ToWide(api_key);
    request_headers += L"\r\n";

    if (!WinHttpAddRequestHeaders(request,
                                  request_headers.c_str(),
                                  (DWORD)-1L,
                                  WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
        err = "设置请求头失败，错误码 " + std::to_string(GetLastError());
        cleanup();
        return false;
    }

    if (!WinHttpSendRequest(request,
                            WINHTTP_NO_ADDITIONAL_HEADERS,
                            0,
                            (LPVOID)body.data(),
                            (DWORD)body.size(),
                            (DWORD)body.size(),
                            0)) {
        err = "发送请求失败，错误码 " + std::to_string(GetLastError());
        cleanup();
        return false;
    }

    if (!WinHttpReceiveResponse(request, NULL)) {
        err = "接收响应失败，错误码 " + std::to_string(GetLastError());
        cleanup();
        return false;
    }

    if (!WinHttpQueryHeaders(request,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX,
                             &status_code,
                             &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
        status_code = 0;
    }
    http_status = status_code;

    for (;;) {
        std::string chunk;
        DWORD read_size = 0;

        if (!WinHttpQueryDataAvailable(request, &available)) {
            err = "读取响应长度失败，错误码 " + std::to_string(GetLastError());
            cleanup();
            return false;
        }
        if (available == 0) {
            break;
        }

        chunk.resize(available);
        if (!WinHttpReadData(request, &chunk[0], available, &read_size)) {
            err = "读取响应内容失败，错误码 " + std::to_string(GetLastError());
            cleanup();
            return false;
        }
        if (read_size == 0) {
            break;
        }
        response.append(chunk.data(), read_size);
    }

    cleanup();
    return true;
}

/* ============================================================
 * 四、对外接口
 * ============================================================ */

bool LLM_Request(const LLMConfig& cfg,
                 const std::vector<ChatMessage>& messages,
                 std::string& reply,
                 std::string& err)
{
    cJSON* root = NULL;
    cJSON* message_array = NULL;
    char* body_text = NULL;
    std::string body;
    std::string response;
    DWORD http_status = 0;

    reply.clear();
    err.clear();

    /* --- 本地模拟模式：不需要网络，方便先测通整个对话流程 --- */
    if (cfg.mock) {
        std::string user_text;

        for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
            if (it->role == "user") {
                user_text = it->content;
                break;
            }
        }

        reply = "（本地模拟回复）我听到你说：“" + user_text + "”。\n"
                "现在还没有配置真实 API Key，打开 config.json 填好 Key 就能联网对话了。";
        return true;
    }

    /* --- 1. 用 cJSON 组装请求 --- */
    root = cJSON_CreateObject();
    if (root == NULL) {
        err = "创建 JSON 失败";
        return false;
    }

    cJSON_AddStringToObject(root, "model", cfg.model.c_str());
    cJSON_AddBoolToObject(root, "stream", false);
    cJSON_AddNumberToObject(root, "temperature", 0.7);

    message_array = cJSON_AddArrayToObject(root, "messages");
    for (const ChatMessage& msg : messages) {
        cJSON* item = cJSON_CreateObject();

        cJSON_AddStringToObject(item, "role", msg.role.c_str());
        cJSON_AddStringToObject(item, "content", msg.content.c_str());
        cJSON_AddItemToArray(message_array, item);
    }

    body_text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    if (body_text == NULL) {
        err = "生成请求 JSON 失败";
        return false;
    }
    body = body_text;
    cJSON_free(body_text);

    /* --- 2. 发送 HTTPS 请求 --- */
    if (!HttpPostJson(cfg.api_url, cfg.api_key, body,
                      response, http_status, err)) {
        return false;
    }

    /* --- 3. HTTP 状态码不是 200，尝试把服务端错误信息取出来 --- */
    if (http_status != 200) {
        std::string detail = response;
        cJSON* error_root = cJSON_Parse(response.c_str());

        if (error_root != NULL) {
            cJSON* error_obj = cJSON_GetObjectItemCaseSensitive(error_root, "error");
            if (error_obj != NULL) {
                std::string message = GetJsonString(error_obj, "message", "");
                if (!message.empty()) {
                    detail = message;
                }
            }
            cJSON_Delete(error_root);
        }

        err = "HTTP " + std::to_string((int)http_status) + "：" + detail;
        return false;
    }

    /* --- 4. 解析 choices[0].message.content --- */
    {
        cJSON* response_root = cJSON_Parse(response.c_str());
        cJSON* choices;
        cJSON* first_choice;
        cJSON* message;
        cJSON* content;

        if (response_root == NULL) {
            err = "模型返回的不是合法 JSON：" + response;
            return false;
        }

        choices = cJSON_GetObjectItemCaseSensitive(response_root, "choices");
        if (!cJSON_IsArray(choices) || cJSON_GetArraySize(choices) == 0) {
            cJSON_Delete(response_root);
            err = "模型返回里没有 choices：" + response;
            return false;
        }

        first_choice = cJSON_GetArrayItem(choices, 0);
        message = cJSON_GetObjectItemCaseSensitive(first_choice, "message");
        content = cJSON_GetObjectItemCaseSensitive(message, "content");

        if (!cJSON_IsString(content) || content->valuestring == NULL) {
            cJSON_Delete(response_root);
            err = "模型返回里没有文本内容：" + response;
            return false;
        }

        reply = content->valuestring;
        cJSON_Delete(response_root);
    }

    return true;
}
