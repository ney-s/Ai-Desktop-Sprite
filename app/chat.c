#include "chat.h"
#include "engine.h"
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <winhttp.h>

void Chat_Clear(History *h)
{
    for (int i = 0; i < h->count; ++i) {
        free(h->user[i]);
        free(h->answer[i]);
    }
    ZeroMemory(h, sizeof(*h));
}

void Chat_Remember(History *h, const wchar_t *q, const wchar_t *a)
{
    wchar_t *user = _wcsdup(q), *answer = _wcsdup(a);
    if (!user || !answer) { free(user); free(answer); return; }
    if (h->count == MAX_ROUNDS) {
        free(h->user[0]);
        free(h->answer[0]);
        --h->count;
        memmove(h->user, h->user + 1, h->count * sizeof(user));
        memmove(h->answer, h->answer + 1, h->count * sizeof(answer));
    }
    h->user[h->count] = user;
    h->answer[h->count++] = answer;
}

static cJSON *add_message(cJSON *messages, const char *role, const char *text)
{
    cJSON *msg = cJSON_CreateObject();
    if (!msg || !cJSON_AddStringToObject(msg, "role", role) ||
        !cJSON_AddStringToObject(msg, "content", text) || !cJSON_AddItemToArray(messages, msg)) {
        cJSON_Delete(msg);
        return NULL;
    }
    return msg;
}

static BOOL add_wide(cJSON *messages, const char *role, const wchar_t *text, BOOL shorten)
{
    wchar_t excerpt[68];
    if (shorten && wcslen(text) > 64) {
        int n = IS_HIGH_SURROGATE(text[63]) ? 63 : 64;
        wcsncpy_s(excerpt, _countof(excerpt), text, n);
        wcscat_s(excerpt, _countof(excerpt), L"…");
        text = excerpt;
    }
    char *bytes = encode_utf8(text);
    BOOL ok = bytes && add_message(messages, role, bytes);
    free(bytes);
    return ok;
}

static cJSON *make_request(const History *h, const wchar_t *question, BOOL web_search)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *messages = cJSON_AddArrayToObject(root, "messages");
    if (!messages || !cJSON_AddStringToObject(root, "model", "deepseek-flash") ||
        !cJSON_AddTrueToObject(root, "stream") || !cJSON_AddNumberToObject(root, "max_tokens", 2048) ||
        !cJSON_AddStringToObject(cJSON_AddObjectToObject(root, "thinking"), "type", "disabled") ||
        !add_message(messages, "system", web_search ?
            "你是桌面精灵小蓝。用中文简洁回答，使用纯文本。用户开启了联网搜索。"
            "请搜索与问题相关的公开资料，优先使用官方网站。引用使用工具自带的来源标注。"
            "未找到可核实的资料时请如实说明，不编造出处。" :
            "你是桌面精灵小蓝。默认用中文简洁回答，使用纯文本。"
            "本机时间需调用工具。只有明确要求打开支持的应用时才调用打开工具。"
            "没有成功的工具结果时不能宣称已执行。其他本机操作请让用户输入 /帮助。")) goto fail;
    if (web_search) {
        cJSON *tools = cJSON_AddArrayToObject(root, "tools");
        cJSON *tool = cJSON_CreateObject();
        if (!tool || !cJSON_AddStringToObject(tool, "type", "deepseek_web_search") ||
            !cJSON_AddItemToArray(tools, tool)) {
            cJSON_Delete(tool);
            goto fail;
        }
    } else {
        cJSON *tools = Engine_Tools();
        if (!tools || !cJSON_AddItemToObject(root, "tools", tools)) {
            cJSON_Delete(tools);
            goto fail;
        }
    }
    size_t chars = 0;
    for (int i = 0; i < h->count; ++i)
        chars += wcslen(h->user[i]) + wcslen(h->answer[i]);
    for (int i = 0; i < h->count; ++i) {
        BOOL shorten = chars > 1800 && i < h->count - 3;
        if (!add_wide(messages, "user", h->user[i], shorten) ||
            !add_wide(messages, "assistant", h->answer[i], shorten)) goto fail;
    }
    if (!add_wide(messages, "user", question, FALSE)) goto fail;
    return root;
fail:
    cJSON_Delete(root);
    return NULL;
}

/* WinHTTP 可能从任意字节处分包。先拼成完整 SSE 行，再解析 JSON 和中文。 */
typedef struct {
    HWND owner;
    cJSON *root;
    char line[256 * 1024];
    size_t used;
    BOOL done, has_text, invalid;
    unsigned long status;
    ToolCall calls[4];
    int count;
    ChatResult result;
} Stream;

static const char *str_field(const cJSON *value, const char *field)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, field));
}

static BOOL append(char *buf, size_t cap, const char *part)
{
    if (!part) return TRUE;
    size_t len = strlen(buf), n = strlen(part);
    if (len + n >= cap) return FALSE;
    memcpy(buf + len, part, n + 1);
    return TRUE;
}

BOOL SearchSource_IsWebUrl(const wchar_t *url)
{
    if (!url || (_wcsnicmp(url,L"https://",8) && _wcsnicmp(url,L"http://",7)))
        return FALSE;
    for (const wchar_t *p = url; *p; ++p)
        if (iswspace(*p) || iswcntrl(*p) || *p == L'"' || *p == L'\\') return FALSE;

    URL_COMPONENTS parts = {0};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = (DWORD)-1;
    return WinHttpCrackUrl(url,0,ICU_REJECT_USERPWD,&parts) &&
        parts.dwHostNameLength > 0 &&
        (parts.nScheme == INTERNET_SCHEME_HTTP || parts.nScheme == INTERNET_SCHEME_HTTPS);
}

static void read_sources(ChatResult *result, const cJSON *annotations)
{
    const cJSON *annotation;
    cJSON_ArrayForEach(annotation, annotations) {
        if (result->source_count == SEARCH_SOURCE_LIMIT) return;
        const cJSON *citation = cJSON_GetObjectItemCaseSensitive(annotation, "url_citation");
        const char *url = str_field(citation, "url");
        wchar_t *wide_url = url ? decode_utf8(url) : NULL;
        if (!SearchSource_IsWebUrl(wide_url)) {
            free(wide_url);
            continue;
        }
        BOOL duplicate = FALSE;
        for (int i = 0; i < result->source_count; ++i)
            if (!wcscmp(result->sources[i].url, wide_url)) duplicate = TRUE;
        if (!duplicate && wcslen(wide_url) < SEARCH_URL_SIZE) {
            SearchSource *source = &result->sources[result->source_count++];
            wcscpy_s(source->url, SEARCH_URL_SIZE, wide_url);
            const char *title = str_field(citation, "title");
            wchar_t *wide_title = title ? decode_utf8(title) : NULL;
            if (wide_title) {
                size_t length = wcscspn(wide_title, L"\r\n");
                if (length >= SEARCH_TITLE_SIZE) length = SEARCH_TITLE_SIZE - 1;
                if (length && IS_HIGH_SURROGATE(wide_title[length - 1])) --length;
                wcsncpy_s(source->title, SEARCH_TITLE_SIZE, wide_title, length);
                free(wide_title);
            }
        }
        free(wide_url);
    }
}

static BOOL read_event(Stream *s)
{
    s->line[s->used] = 0;
    s->used = 0;
    if (strncmp(s->line, "data:", 5)) return TRUE;
    char *p = s->line + 5;
    while (*p == ' ') ++p;
    if (!strcmp(p, "[DONE]")) { s->done = TRUE; return TRUE; }
    cJSON *root = cJSON_ParseWithOpts(p, NULL, 1);
    cJSON *choices = cJSON_GetObjectItemCaseSensitive(root, "choices");
    cJSON *choice = cJSON_GetArrayItem(choices, 0);
    cJSON *delta = cJSON_GetObjectItemCaseSensitive(choice, "delta");
    const char *reason = str_field(choice, "finish_reason");
    const char *text = str_field(delta, "content");
    BOOL ok = cJSON_IsArray(choices) && !cJSON_GetObjectItemCaseSensitive(root, "error");
    if (reason && !strcmp(reason, "length")) {
        wcscpy_s(s->result.error, DS_ERROR_SIZE, L"回复达到长度上限，请缩小问题范围。");
        ok = FALSE;
    }
    if (ok && text && *text) {
        wchar_t *part = decode_utf8(text);
        if (part && s->owner) SendMessageW(s->owner, CHAT_PART, 0, (LPARAM)part);
        ok = part != NULL;
        s->has_text = TRUE;
        free(part);
    }
    if (s->result.web_search) {
        read_sources(&s->result, cJSON_GetObjectItemCaseSensitive(delta, "annotations"));
        cJSON_Delete(root);
        return ok;
    }
    cJSON *piece;
    cJSON_ArrayForEach(piece, cJSON_GetObjectItemCaseSensitive(delta, "tool_calls")) {
        cJSON *idx = cJSON_GetObjectItemCaseSensitive(piece, "index");
        cJSON *fn = cJSON_GetObjectItemCaseSensitive(piece, "function");
        if (!cJSON_IsNumber(idx) || idx->valueint < 0 || idx->valueint >= 4 ||
            idx->valuedouble != idx->valueint) { ok = FALSE; break; }
        int i = idx->valueint;
        if (s->count <= i) s->count = i + 1;
        ToolCall *call = &s->calls[i];
        if (!append(call->id, sizeof(call->id), str_field(piece, "id")) ||
            !append(call->name, sizeof(call->name), str_field(fn, "name")) ||
            !append(call->arguments, sizeof(call->arguments), str_field(fn, "arguments"))) {
            ok = FALSE;
            break;
        }
    }
    cJSON_Delete(root);
    return ok;
}

static int on_chunk(const char *bytes, size_t n, void *ctx)
{
    Stream *s = ctx;
    for (size_t i = 0; i < n; ++i) {
        if (bytes[i] == '\r') continue;
        if (bytes[i] == '\n') {
            if (!read_event(s)) { s->invalid = TRUE; return 0; }
        } else if (s->used + 1 < sizeof(s->line)) {
            s->line[s->used++] = bytes[i];
        } else { s->invalid = TRUE; return 0; }
    }
    return 1;
}

static int on_status(unsigned long status, void *ctx)
{
    ((Stream *)ctx)->status = status;
    return 1;
}

static BOOL fetch(Stream *s)
{
    char *body = cJSON_PrintUnformatted(s->root);
    wchar_t error[DS_ERROR_SIZE] = {0};
    if (!body) return FALSE;
    int ok = deepseek_stream_chat(body, on_status, on_chunk, s, error);
    cJSON_free(body);
    if (s->status && s->status != 200) {
        const wchar_t *tip = s->status == 401 ? L"请检查 API Key。" :
            s->status == 402 ? L"请检查 API 账户余额。" :
            s->status == 429 ? L"请求过于频繁，请稍后重试。" : L"请检查模型服务或稍后重试。";
        swprintf_s(s->result.error, DS_ERROR_SIZE, L"DeepSeek 返回 HTTP %lu。%ls", s->status, tip);
        return FALSE;
    }
    if (!ok || s->invalid) {
        if (!s->result.error[0]) wcscpy_s(s->result.error, DS_ERROR_SIZE,
            s->invalid ? L"收到无法解析的流式数据。" : error);
        return FALSE;
    }
    if (s->used && !read_event(s)) return FALSE;
    return s->done && (s->has_text || s->count > 0);
}

/* 只有第一轮请求携带工具定义。确认与执行都在窗口线程中进行。 */
static BOOL follow_up(Stream *s)
{
    cJSON *messages = cJSON_GetObjectItemCaseSensitive(s->root, "messages");
    cJSON *msg = add_message(messages, "assistant", "");
    cJSON *calls = cJSON_AddArrayToObject(msg, "tool_calls");
    if (!calls) return FALSE;
    for (int i = 0; i < s->count; ++i) {
        ToolCall *call = &s->calls[i];
        if (!call->id[0] || !call->name[0] || !call->arguments[0]) return FALSE;
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", call->id);
        cJSON_AddStringToObject(item, "type", "function");
        cJSON *fn = cJSON_AddObjectToObject(item, "function");
        cJSON_AddStringToObject(fn, "name", call->name);
        cJSON_AddStringToObject(fn, "arguments", call->arguments);
        cJSON_AddItemToArray(calls, item);
    }
    for (int i = 0; i < s->count; ++i) {
        ToolCall *call = &s->calls[i];
        char *out = (char *)SendMessageW(s->owner, CHAT_TOOL, 0, (LPARAM)call);
        if (!out) return FALSE;
        cJSON *tool = add_message(messages, "tool", out);
        free(out);
        if (!tool || !cJSON_AddStringToObject(tool, "tool_call_id", call->id)) return FALSE;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(s->root, "tools");
    s->done = s->has_text = FALSE;
    s->count = 0;
    ZeroMemory(s->calls, sizeof(s->calls));
    s->status = 0;
    return fetch(s) && !s->count;
}

static unsigned __stdcall run_request(void *context)
{
    Stream *s = context;
    BOOL ok = fetch(s);
    if (ok && s->count) ok = follow_up(s);
    if (!ok && !s->result.error[0])
        wcscpy_s(s->result.error, DS_ERROR_SIZE, L"回复不完整，请检查网络并重试。");
    cJSON_Delete(s->root);
    SendMessageW(s->owner, CHAT_DONE, (WPARAM)ok, (LPARAM)&s->result);
    free(s);
    return 0;
}

BOOL Chat_Start(HWND owner, const History *history, const wchar_t *question, BOOL web_search)
{
    Stream *s = calloc(1, sizeof(*s));
    if (!s) return FALSE;
    s->owner = owner;
    s->result.web_search = web_search;
    s->root = make_request(history, question, web_search);
    uintptr_t thread = s->root ? _beginthreadex(NULL, 0, run_request, s, 0, NULL) : 0;
    if (!thread) {
        cJSON_Delete(s->root);
        free(s);
        return FALSE;
    }
    CloseHandle((HANDLE)thread);
    return TRUE;
}

BOOL Chat_TestStream(void)
{
    static const char reply[] =
        ": ping\r\ndata: {\"choices\":[{\"delta\":{\"content\":\"小蓝\"}}]}\r\n"
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"A\","
        "\"function\":{\"name\":\"get_current_time\",\"arguments\":\"{\"}}]}}]}\n"
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,"
        "\"function\":{\"arguments\":\"}\"}}]}}]}\n\ndata: [DONE]\n";
    Stream s = {0};
    for (size_t i = 0; i < sizeof(reply) - 1; ++i)
        if (!on_chunk(reply + i, 1, &s)) return FALSE;
    if (!s.done || !s.has_text || s.count != 1 ||
        strcmp(s.calls[0].arguments, "{}") || strcmp(s.calls[0].name, "get_current_time") ||
        on_chunk("data: ?\n", 8, &s)) return FALSE;

    ZeroMemory(&s, sizeof(s));
    s.result.web_search = TRUE;
    static const char search_reply[] =
        "data: {\"choices\":[{\"delta\":{\"content\":\"查到了\"}}]}\n"
        "data: {\"choices\":[{\"delta\":{\"annotations\":["
        "{\"url_citation\":{\"url\":\"https://example.com/a\",\"title\":\"中文标题\"}},"
        "{\"url_citation\":{\"url\":\"https://example.com/a\"}},"
        "{\"url_citation\":{\"url\":\"file:///C:/a\"}}]},\"finish_reason\":\"stop\"}]}\n"
        "\ndata: [DONE]\n";
    for (size_t i = 0; i < sizeof(search_reply) - 1; ++i)
        if (!on_chunk(search_reply + i, 1, &s)) return FALSE;
    return s.done && s.has_text && s.count == 0 && s.result.source_count == 1 &&
        !wcscmp(s.result.sources[0].title, L"中文标题") &&
        !wcscmp(s.result.sources[0].url, L"https://example.com/a") &&
        SearchSource_IsWebUrl(L"http://example.com/notes?a=1&b=2") &&
        !SearchSource_IsWebUrl(L"file:///C:/a") &&
        !SearchSource_IsWebUrl(L"javascript:alert(1)") &&
        !SearchSource_IsWebUrl(L"https://someone@example.com/") &&
        !SearchSource_IsWebUrl(L"https:///") &&
        !SearchSource_IsWebUrl(L"https://example.com/line\nbreak");
}
