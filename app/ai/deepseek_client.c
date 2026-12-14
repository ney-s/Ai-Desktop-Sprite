#include "deepseek_client.h"
#include "cJSON.h"
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "winhttp.lib")

char *encode_utf8(const wchar_t *s)
{
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, NULL, 0, NULL, NULL);
    char *p = size ? malloc((size_t)size) : NULL;
    if (p && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, p, size, NULL, NULL)) {
        free(p);
        return NULL;
    }
    return p;
}

wchar_t *decode_utf8(const char *s)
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

static BOOL is_cancelled(HANDLE cancel)
{
    return cancel && WaitForSingleObject(cancel,0) == WAIT_OBJECT_0;
}

static char *read_buffer(HINTERNET request, size_t limit, HANDLE cancel,
                         size_t *length, wchar_t *error)
{
    char chunk[8192];
    size_t size = 0, capacity = sizeof(chunk);
    char *data = malloc(capacity);
    if (!data) goto memory_error;
    for (;;) {
        if (is_cancelled(cancel)) break;
        DWORD count;
        if (!WinHttpReadData(request, chunk, sizeof(chunk), &count)) {
            swprintf_s(error, DS_ERROR_SIZE, L"读取回复失败（Windows %lu）。", GetLastError());
            break;
        }
        if (!count) {
            data[size] = '\0';
            if (length) *length = size;
            return data;
        }
        if (size + count > limit) {
            wcscpy_s(error, DS_ERROR_SIZE, L"服务器返回的数据超过大小上限。");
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

typedef int (*ResponseReader)(HINTERNET request, DWORD status, void *context, wchar_t *error);

static int post_request(const wchar_t *path, const wchar_t *content_type,
                        const void *body, size_t size, HANDLE cancel,
                        ResponseReader consume, void *context, wchar_t *error)
{
    HINTERNET session = NULL, host = NULL, request = NULL;
    wchar_t key[512] = {0}, headers[768] = {0};
    DWORD status = 0, status_size = sizeof(status);
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    int result = 0;
    error[0] = L'\0';
    if (is_cancelled(cancel)) goto done;
    DWORD n = GetEnvironmentVariableW(L"DEEPSEEK_API_KEY", key, _countof(key));
    if (!n || n >= _countof(key) || wcspbrk(key, L"\r\n")) {
        wcscpy_s(error, DS_ERROR_SIZE, L"请检查 DEEPSEEK_API_KEY 并重启程序。");
        goto done;
    }
    if (!body || !size || size > MAXDWORD ||
        swprintf_s(headers, _countof(headers),
            L"Content-Type: %ls\r\nAuthorization: Bearer %ls\r\n",content_type,key) < 0) {
        wcscpy_s(error,DS_ERROR_SIZE,L"请求内容无效。");
        goto done;
    }
    session = WinHttpOpen(L"AI-Sprite/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session || !WinHttpSetTimeouts(session,10000,15000,30000,cancel ? 30000 : 90000))
        goto net_error;
    host = WinHttpConnect(session, L"api.deepseek.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!host) goto net_error;
    request = WinHttpOpenRequest(host, L"POST", path, NULL,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request || !WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY,
        &redirect, sizeof(redirect))) goto net_error;
    if (is_cancelled(cancel)) goto done;
    DWORD length = (DWORD)size;
    if (!WinHttpSendRequest(request, headers, (DWORD)wcslen(headers), (LPVOID)body, length, length, 0)
        || !WinHttpReceiveResponse(request, NULL)
        || !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX)) goto net_error;
    if (!is_cancelled(cancel)) result = consume(request,status,context,error);
    goto done;
net_error:
    swprintf_s(error, DS_ERROR_SIZE, L"HTTPS 请求失败（Windows %lu），请检查网络后重试。", GetLastError());
done:
    if (request) WinHttpCloseHandle(request);
    if (host) WinHttpCloseHandle(host);
    if (session) WinHttpCloseHandle(session);
    SecureZeroMemory(key, sizeof(key));
    SecureZeroMemory(headers, sizeof(headers));
    return result;
}

static int request_completion(const char *body, ResponseReader consume,
                              void *context, wchar_t *error)
{
    return post_request(L"/chat/completions",L"application/json",body,
        body ? strlen(body) : 0,NULL,consume,context,error);
}

static int read_reply(HINTERNET request, DWORD status, void *context, wchar_t *error)
{
    wchar_t **reply = context;
    if (status != 200) {
        swprintf_s(error, DS_ERROR_SIZE, L"DeepSeek returned HTTP %lu.", status);
        return 0;
    }
    char *data = read_buffer(request,8u*1024*1024,NULL,NULL,error);
    if (!data) return 0;
    cJSON *json = cJSON_Parse(data);
    const cJSON *choices = cJSON_GetObjectItemCaseSensitive(json, "choices");
    const cJSON *first = cJSON_IsArray(choices) ? cJSON_GetArrayItem(choices, 0) : NULL;
    const cJSON *message = cJSON_GetObjectItemCaseSensitive(first, "message");
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(message, "content"));
    if (!text || !*text || !(*reply = decode_utf8(text)))
        wcscpy_s(error, DS_ERROR_SIZE, L"Response contains no readable reply.");
    cJSON_Delete(json);
    free(data);
    return *reply != NULL;
}

int deepseek_chat(const wchar_t *question, wchar_t **reply, wchar_t error[DS_ERROR_SIZE])
{
    if (!reply || !error) return 0;
    *reply = NULL;
    if (!question || !*question) {
        wcscpy_s(error, DS_ERROR_SIZE, L"Enter a question.");
        return 0;
    }
    char *body = build_body(question);
    if (!body) {
        wcscpy_s(error, DS_ERROR_SIZE, L"Could not encode question.");
        return 0;
    }
    int result = request_completion(body, read_reply, reply, error);
    cJSON_free(body);
    return result;
}

typedef struct StreamReader {
    DeepSeekStatusSink on_status;
    DeepSeekChunkSink on_chunk;
    void *context;
} StreamReader;

static int read_stream(HINTERNET request, DWORD status, void *context, wchar_t *error)
{
    StreamReader *reader = context;
    char chunk[8192];
    DWORD count;
    if (!reader->on_status(status, reader->context)) {
        wcscpy_s(error, DS_ERROR_SIZE, L"Could not write response status.");
        return 0;
    }
    if (status != 200) return 1;
    for (;;) {
        if (!WinHttpReadData(request, chunk, sizeof(chunk), &count)) {
            swprintf_s(error, DS_ERROR_SIZE, L"读取回复失败（Windows %lu）。", GetLastError());
            return 0;
        }
        if (!count) return 1;
        if (!reader->on_chunk(chunk, count, reader->context)) {
            wcscpy_s(error, DS_ERROR_SIZE, L"Could not write response data.");
            return 0;
        }
    }
}

int deepseek_stream_chat(const char *request_json,
                         DeepSeekStatusSink on_status, DeepSeekChunkSink on_chunk,
                         void *context, wchar_t error[DS_ERROR_SIZE])
{
    StreamReader reader = {on_status, on_chunk, context};
    if (!error) return 0;
    if (!request_json || !*request_json || !on_status || !on_chunk) {
        wcscpy_s(error, DS_ERROR_SIZE, L"Invalid streaming request.");
        return 0;
    }
    return request_completion(request_json, read_stream, &reader, error);
}

static BOOL voice_status(DWORD status, wchar_t *error)
{
    if (status == 200) return TRUE;
    const wchar_t *detail = L"请稍后再试。";
    switch (status) {
    case 400: detail = L"服务无法处理这次语音内容。"; break;
    case 401: detail = L"请检查 DEEPSEEK_API_KEY。"; break;
    case 402: detail = L"请检查 DeepSeek 账户余额。"; break;
    case 413: detail = L"录音过大，请缩短录音。"; break;
    case 429: detail = L"请求太频繁，请稍后再试。"; break;
    case 504: detail = L"语音服务处理超时。"; break;
    }
    swprintf_s(error,DS_ERROR_SIZE,L"DeepSeek 语音请求失败（HTTP %lu）。%ls",status,detail);
    return FALSE;
}

static char *build_voice_form(const void *wav, size_t size, const char *boundary,
                              size_t *form_size)
{
    if (!wav || size < 44 || size > 8u*1024*1024) return NULL;
    char first[180], last[85];
    int a = sprintf_s(first,sizeof(first),
        "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\n"
        "Content-Type: audio/wav\r\n\r\n",boundary);
    int b = sprintf_s(last,sizeof(last),"\r\n--%s--\r\n",boundary);
    if (a < 0 || b < 0) return NULL;
    *form_size = (size_t)a + size + (size_t)b;
    char *form = malloc(*form_size);
    if (!form) return NULL;
    memcpy(form,first,(size_t)a);
    memcpy(form+a,wav,size);
    memcpy(form+a+size,last,(size_t)b);
    return form;
}

static wchar_t *parse_transcript(const char *json)
{
    cJSON *root = cJSON_ParseWithOpts(json,NULL,1);
    const char *raw = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root,"text"));
    wchar_t *text = raw ? decode_utf8(raw) : NULL;
    cJSON_Delete(root);
    if (!text) return NULL;
    const wchar_t *start = text;
    while (iswspace(*start)) ++start;
    size_t length = wcslen(start);
    while (length && iswspace(start[length-1])) --length;
    if (!length) { free(text); return NULL; }
    memmove(text,start,length*sizeof(*text));
    text[length] = 0;
    return text;
}

typedef struct {
    HANDLE cancel;
    wchar_t **text;
    char **pcm;
    size_t *size;
} VoiceResponse;

static int read_transcript(HINTERNET request, DWORD status, void *context, wchar_t *error)
{
    VoiceResponse *response = context;
    if (!voice_status(status,error)) return 0;
    char *json = read_buffer(request,128u*1024,response->cancel,NULL,error);
    if (!json) return 0;
    *response->text = parse_transcript(json);
    free(json);
    if (!*response->text)
        wcscpy_s(error,DS_ERROR_SIZE,L"没有识别到语音，请靠近麦克风再试。");
    return *response->text != NULL;
}

int deepseek_transcribe_wav(const void *wav, size_t size, HANDLE cancel,
                            wchar_t **text, wchar_t error[DS_ERROR_SIZE])
{
    *text = NULL;
    error[0] = 0;
    unsigned char salt[16];
    char boundary[48] = "AISpriteVoice";
    if (BCryptGenRandom(NULL,salt,sizeof(salt),BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        wcscpy_s(error,DS_ERROR_SIZE,L"无法准备语音上传。");
        return 0;
    }
    size_t prefix = strlen(boundary);
    for (size_t i=0;i<sizeof(salt);++i)
        sprintf_s(boundary+prefix+i*2,sizeof(boundary)-prefix-i*2,"%02x",(unsigned)salt[i]);
    size_t form_size;
    char *form = build_voice_form(wav,size,boundary,&form_size);
    if (!form) {
        wcscpy_s(error,DS_ERROR_SIZE,L"无法准备录音数据。");
        return 0;
    }
    wchar_t format[96];
    swprintf_s(format,_countof(format),L"multipart/form-data; boundary=%hs",boundary);
    VoiceResponse response = {0};
    response.cancel = cancel;
    response.text = text;
    int ok = post_request(L"/v1/tools/asr",format,form,form_size,cancel,read_transcript,&response,error);
    SecureZeroMemory(form,form_size);
    free(form);
    return ok;
}

static char *build_speech_body(const wchar_t *text)
{
    char *utf8 = encode_utf8(text);
    cJSON *root = cJSON_CreateObject();
    char *body = NULL;
    if (utf8 && *utf8 && root &&
        cJSON_AddStringToObject(root,"text",utf8) &&
        cJSON_AddStringToObject(root,"voice_id","stella") &&
        cJSON_AddStringToObject(root,"format","pcm") &&
        cJSON_AddTrueToObject(root,"filter_markdown"))
        body = cJSON_PrintUnformatted(root);
    free(utf8);
    cJSON_Delete(root);
    return body;
}

static int read_pcm(HINTERNET request, DWORD status, void *context, wchar_t *error)
{
    VoiceResponse *response = context;
    if (!voice_status(status,error)) return 0;
    wchar_t type[96] = {0};
    DWORD bytes = sizeof(type);
    if (!WinHttpQueryHeaders(request,WINHTTP_QUERY_CONTENT_TYPE,WINHTTP_HEADER_NAME_BY_INDEX,
            type,&bytes,WINHTTP_NO_HEADER_INDEX) ||
        (_wcsnicmp(type,L"audio/pcm",9) || (type[9] && type[9] != L';'))) {
        wcscpy_s(error,DS_ERROR_SIZE,L"播报服务返回的音频格式无效。");
        return 0;
    }
    size_t size = 0;
    char *audio = read_buffer(request,32u*1024*1024,response->cancel,&size,error);
    if (!audio) return 0;

    DWORD advertised = 0, field_size = sizeof(advertised);
    BOOL length_known = WinHttpQueryHeaders(request,WINHTTP_QUERY_CONTENT_LENGTH|WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,&advertised,&field_size,WINHTTP_NO_HEADER_INDEX);
    if (!size || (size%2) || (length_known && size != advertised)) {
        free(audio);
        wcscpy_s(error,DS_ERROR_SIZE,L"播报音频为空或不完整。");
        return 0;
    }
    *response->pcm = audio;
    *response->size = size;
    return 1;
}

int deepseek_synthesize_pcm(const wchar_t *text, HANDLE cancel,
                            char **pcm, size_t *size, wchar_t error[DS_ERROR_SIZE])
{
    *pcm = NULL;
    *size = 0;
    error[0] = 0;
    char *body = build_speech_body(text);
    if (!body || strlen(body) > 64u*1024) {
        cJSON_free(body);
        wcscpy_s(error,DS_ERROR_SIZE,L"没有可播报的内容，或文字超过长度限制。");
        return 0;
    }
    VoiceResponse response = {0};
    response.cancel = cancel;
    response.pcm = pcm;
    response.size = size;
    int ok = post_request(L"/v1/tools/tts",L"application/json",body,strlen(body),
        cancel,read_pcm,&response,error);
    cJSON_free(body);
    return ok;
}

int deepseek_test_voice(void)
{
    unsigned char wav[46] = { 'R','I','F','F' };
    wav[45] = 255;
    size_t size = 0;
    char *body = build_voice_form(wav,sizeof(wav),"testBoundary",&size);
    static const char suffix[] = "\r\n--testBoundary--\r\n";
    BOOL ok = body && size > sizeof(wav)+sizeof(suffix)-1 &&
        !memcmp(body+size-(sizeof(suffix)-1),suffix,sizeof(suffix)-1) &&
        !memcmp(body+size-(sizeof(suffix)-1)-sizeof(wav),wav,sizeof(wav));
    free(body);
    wchar_t *text = parse_transcript("{\"text\":\"  你好，小蓝  \"}");
    ok = ok && text && !wcscmp(text,L"你好，小蓝");
    free(text);
    text = parse_transcript("{\"text\":\"   \"}");
    ok = ok && !text;
    free(text);

    body = build_speech_body(L"小蓝");
    cJSON *json = body ? cJSON_Parse(body) : NULL;
    const char *voice = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json,"voice_id"));
    const char *format = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json,"format"));
    wchar_t error[DS_ERROR_SIZE];
    ok = ok && voice && !strcmp(voice,"stella") && format && !strcmp(format,"pcm") &&
        !voice_status(402,error) && wcsstr(error,L"余额") != NULL;
    cJSON_Delete(json);
    cJSON_free(body);
    return ok;
}

void deepseek_free_reply(wchar_t *reply)
{
    free(reply);
}
