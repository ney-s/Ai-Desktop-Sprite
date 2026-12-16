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

static char *build_body(const AiConnection *connection)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *messages = NULL, *message = NULL;
    char *body = NULL;
    if (!root || !cJSON_AddStringToObject(root, "model", Ai_Model(connection->provider))
        || !cJSON_AddFalseToObject(root, "stream") ||
        !cJSON_AddNumberToObject(root,"max_tokens",32) ||
        !cJSON_AddStringToObject(cJSON_AddObjectToObject(root,"thinking"),"type","disabled")) goto done;
    messages = cJSON_AddArrayToObject(root, "messages");
    message = cJSON_CreateObject();
    if (messages && message && cJSON_AddItemToArray(messages, message)) {
        if (cJSON_AddStringToObject(message, "role", "user")
            && cJSON_AddStringToObject(message, "content", "你好，请回复 OK。"))
            body = cJSON_PrintUnformatted(root);
    } else {
        cJSON_Delete(message);
    }
done:
    cJSON_Delete(root);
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

static int post_request(const AiConnection *connection, const wchar_t *path, const wchar_t *content_type,
                        const void *body, size_t size, HANDLE cancel,
                        ResponseReader consume, void *context, wchar_t *error)
{
    HINTERNET session = NULL, host = NULL, request = NULL;
    wchar_t headers[768] = {0};
    DWORD status = 0, status_size = sizeof(status);
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    int result = 0;
    error[0] = L'\0';
    if (is_cancelled(cancel)) goto done;
    if (!Ai_ValidKey(connection->key)) {
        wcscpy_s(error, DS_ERROR_SIZE, L"请在 AI 设置中填写该服务商的 API Key。");
        goto done;
    }
    if (!body || !size || size > MAXDWORD ||
        swprintf_s(headers, _countof(headers),
            L"Content-Type: %ls\r\nAuthorization: Bearer %ls\r\n",content_type,connection->key) < 0) {
        wcscpy_s(error,DS_ERROR_SIZE,L"请求内容无效。");
        goto done;
    }
    session = WinHttpOpen(L"AI-Sprite/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session || !WinHttpSetTimeouts(session,10000,15000,30000,30000))
        goto net_error;
    host = WinHttpConnect(session, Ai_Host(connection->provider), INTERNET_DEFAULT_HTTPS_PORT, 0);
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
    SecureZeroMemory(headers, sizeof(headers));
    return result;
}

static void status_error(HINTERNET request, DWORD status, HANDLE cancel, wchar_t *error)
{
    const wchar_t *detail = L"请检查服务权限或稍后重试。";
    char *data = read_buffer(request, 8192, cancel, NULL, error);
    cJSON *json = data ? cJSON_Parse(data) : NULL;
    const char *code = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(json,"error"),"code"));
    if (status == 402 || (code && !strcmp(code,"1113")))
        detail = L"账户余额或可用额度不足。";
    else if (status == 401) detail = L"请检查当前服务商的 API Key。";
    else if (status == 403) detail = L"账号没有此接口的权限，或请求被服务商拒绝。";
    else if (status == 429) detail = L"请求太频繁，请稍后重试。";
    else if (status == 408 || status == 504) detail = L"请求超时，请稍后重试。";
    cJSON_Delete(json);
    free(data);
    swprintf_s(error, DS_ERROR_SIZE, L"接口返回 HTTP %lu。%ls", status, detail);
}

static int request_completion(const AiConnection *connection, const char *body, HANDLE cancel,
                              ResponseReader consume, void *context, wchar_t *error)
{
    const wchar_t *path = connection->provider == AI_GLM ?
        L"/api/paas/v4/chat/completions" : L"/chat/completions";
    return post_request(connection,path,L"application/json",body,
        body ? strlen(body) : 0,cancel,consume,context,error);
}

static int read_reply(HINTERNET request, DWORD status, void *context, wchar_t *error)
{
    (void)context;
    if (status != 200) {
        status_error(request,status,NULL,error);
        return 0;
    }
    char *data = read_buffer(request,8u*1024*1024,NULL,NULL,error);
    if (!data) return 0;
    cJSON *json = cJSON_Parse(data);
    const cJSON *choices = cJSON_GetObjectItemCaseSensitive(json, "choices");
    const cJSON *first = cJSON_IsArray(choices) ? cJSON_GetArrayItem(choices, 0) : NULL;
    const cJSON *message = cJSON_GetObjectItemCaseSensitive(first, "message");
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(message, "content"));
    BOOL ok = text && *text;
    if (!ok) wcscpy_s(error, DS_ERROR_SIZE, L"测试请求没有返回可读回复。");
    cJSON_Delete(json);
    free(data);
    return ok;
}

int Ai_TestConnection(const AiConnection *connection, wchar_t error[DS_ERROR_SIZE])
{
    char *body = build_body(connection);
    if (!body) {
        wcscpy_s(error, DS_ERROR_SIZE, L"无法准备测试请求。");
        return 0;
    }
    int ok = request_completion(connection, body, NULL, read_reply, NULL, error);
    cJSON_free(body);
    return ok;
}

typedef struct StreamReader {
    HANDLE cancel;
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
    if (status != 200) { status_error(request,status,reader->cancel,error); return 0; }
    while (!is_cancelled(reader->cancel)) {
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
    return 0;
}

int Ai_StreamChat(const AiConnection *connection, const char *request_json, HANDLE cancel,
                         DeepSeekStatusSink on_status, DeepSeekChunkSink on_chunk,
                         void *context, wchar_t error[DS_ERROR_SIZE])
{
    StreamReader reader = {cancel, on_status, on_chunk, context};
    if (!error) return 0;
    if (!request_json || !*request_json || !on_status || !on_chunk) {
        wcscpy_s(error, DS_ERROR_SIZE, L"Invalid streaming request.");
        return 0;
    }
    return request_completion(connection,request_json,cancel,read_stream,&reader,error);
}

typedef struct {
    AiProvider provider;
    HANDLE cancel;
    SearchSource *sources;
    int *count;
} SearchResponse;

static const char *json_string(const cJSON *item, const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item,name));
}

static void copy_search_text(wchar_t *out, size_t capacity, const char *text)
{
    wchar_t *wide = text ? decode_utf8(text) : NULL;
    if (!wide) return;
    size_t n = min(wcslen(wide),capacity-1);
    if (n && IS_HIGH_SURROGATE(wide[n-1])) --n;
    for (size_t i=0; i<n; ++i)
        out[i] = iswcntrl(wide[i]) ? L' ' : wide[i];
    out[n] = 0;
    free(wide);
}

static BOOL parse_search(const char *data, SearchResponse *response)
{
    BOOL glm = response->provider == AI_GLM;
    cJSON *json = cJSON_ParseWithOpts(data,NULL,1);
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(json,glm ? "search_result" : "results");
    BOOL ok = cJSON_IsArray(items);
    const cJSON *item;
    cJSON_ArrayForEach(item, items) {
        if (*response->count >= SEARCH_SOURCE_LIMIT) break;
        const char *url_text = json_string(item,glm ? "link" : "url");
        wchar_t *url = url_text ? decode_utf8(url_text) : NULL;
        if (SearchSource_IsWebUrl(url) && wcslen(url) < SEARCH_URL_SIZE) {
            BOOL duplicate = FALSE;
            for (int i=0; i<*response->count; ++i)
                if (!wcscmp(url,response->sources[i].url)) duplicate = TRUE;
            if (!duplicate) {
                SearchSource *source = &response->sources[(*response->count)++];
                ZeroMemory(source,sizeof(*source));
                wcscpy_s(source->url,SEARCH_URL_SIZE,url);
                copy_search_text(source->title,SEARCH_TITLE_SIZE,json_string(item,"title"));
                copy_search_text(source->snippet,SEARCH_SNIPPET_SIZE,
                    json_string(item,glm ? "content" : "snippet"));
                if (!source->title[0]) wcscpy_s(source->title,SEARCH_TITLE_SIZE,L"网页来源");
            }
        }
        free(url);
    }
    cJSON_Delete(json);
    return ok;
}

static int read_search(HINTERNET request, DWORD status, void *context, wchar_t *error)
{
    SearchResponse *response = context;
    if (status != 200) { status_error(request,status,response->cancel,error); return 0; }
    char *data = read_buffer(request,2u*1024*1024,response->cancel,NULL,error);
    if (!data) return 0;
    BOOL ok = parse_search(data,response);
    free(data);
    if (!ok) wcscpy_s(error,DS_ERROR_SIZE,L"搜索接口返回了无法解析的结果。");
    return ok;
}

int Ai_Search(const AiConnection *connection, const wchar_t *query, HANDLE cancel,
              SearchSource sources[SEARCH_SOURCE_LIMIT], int *count, wchar_t error[DS_ERROR_SIZE])
{
    *count = 0;
    BOOL glm = connection->provider == AI_GLM;
    /* DeepSeek search accepts 128 Unicode characters. This common bound uses UTF-16 units. */
    wchar_t limited[129];
    size_t n = min(wcslen(query),_countof(limited)-1);
    if (n && IS_HIGH_SURROGATE(query[n-1])) --n;
    wcsncpy_s(limited,_countof(limited),query,n);
    char *utf8 = encode_utf8(limited);
    cJSON *root = cJSON_CreateObject();
    char *body = NULL;
    if (utf8 && *utf8 && root &&
        cJSON_AddStringToObject(root,glm ? "search_query" : "query",utf8) &&
        cJSON_AddNumberToObject(root,"count",SEARCH_SOURCE_LIMIT) &&
        (glm ? cJSON_AddStringToObject(root,"search_engine","search_std") != NULL : TRUE))
        body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    free(utf8);
    if (!body) {
        wcscpy_s(error,DS_ERROR_SIZE,L"无法准备搜索请求。");
        return 0;
    }
    SearchResponse response = {connection->provider,cancel,sources,count};
    int ok = post_request(connection,glm ? L"/api/paas/v4/web_search" : L"/v1/tools/search",
                          L"application/json",body,strlen(body),cancel,read_search,&response,error);
    cJSON_free(body);
    return ok;
}

static char *build_voice_form(const void *wav, size_t size, const char *boundary, AiProvider provider,
                              size_t *form_size)
{
    if (!wav || size < 44 || size > 8u*1024*1024) return NULL;
    char first[512], last[85], parameters[264] = "";
    if (provider == AI_GLM &&
        sprintf_s(parameters,sizeof(parameters),
            "--%s\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\nglm-asr-2512\r\n"
            "--%s\r\nContent-Disposition: form-data; name=\"stream\"\r\n\r\nfalse\r\n",
            boundary,boundary) < 0) return NULL;
    int a = sprintf_s(first,sizeof(first),
        "%s--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\n"
        "Content-Type: audio/wav\r\n\r\n",parameters,boundary);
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
    AiProvider provider;
    wchar_t **text;
    char **pcm;
    size_t *size;
    DWORD *sample_rate;
} VoiceResponse;

static int read_transcript(HINTERNET request, DWORD status, void *context, wchar_t *error)
{
    VoiceResponse *response = context;
    if (status != 200) { status_error(request,status,response->cancel,error); return 0; }
    char *json = read_buffer(request,128u*1024,response->cancel,NULL,error);
    if (!json) return 0;
    *response->text = parse_transcript(json);
    free(json);
    if (!*response->text)
        wcscpy_s(error,DS_ERROR_SIZE,L"没有识别到语音，请靠近麦克风再试。");
    return *response->text != NULL;
}

int Ai_Transcribe(const AiConnection *connection, const void *wav, size_t size, HANDLE cancel,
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
    char *form = build_voice_form(wav,size,boundary,connection->provider,&form_size);
    if (!form) {
        wcscpy_s(error,DS_ERROR_SIZE,L"无法准备录音数据。");
        return 0;
    }
    wchar_t format[96];
    swprintf_s(format,_countof(format),L"multipart/form-data; boundary=%hs",boundary);
    VoiceResponse response = {0};
    response.cancel = cancel;
    response.text = text;
    const wchar_t *path = connection->provider == AI_GLM ?
        L"/api/paas/v4/audio/transcriptions" : L"/v1/tools/asr";
    int ok = post_request(connection,path,format,form,form_size,cancel,read_transcript,&response,error);
    SecureZeroMemory(form,form_size);
    free(form);
    return ok;
}

static char *build_speech_body(const wchar_t *text, AiProvider provider)
{
    char *utf8 = encode_utf8(text);
    cJSON *root = cJSON_CreateObject();
    char *body = NULL;
    if (utf8 && *utf8 && root && provider == AI_GLM) {
        if (cJSON_AddStringToObject(root,"input",utf8) &&
            cJSON_AddStringToObject(root,"model","glm-tts") &&
            cJSON_AddStringToObject(root,"voice","tongtong") &&
            cJSON_AddStringToObject(root,"response_format","wav") &&
            cJSON_AddFalseToObject(root,"stream"))
            body = cJSON_PrintUnformatted(root);
    } else if (utf8 && *utf8 && root &&
        cJSON_AddStringToObject(root,"text",utf8) &&
        cJSON_AddStringToObject(root,"voice_id","stella") &&
        cJSON_AddStringToObject(root,"format","pcm") &&
        cJSON_AddTrueToObject(root,"filter_markdown"))
        body = cJSON_PrintUnformatted(root);
    free(utf8);
    cJSON_Delete(root);
    return body;
}

static DWORD wave_number(const char *bytes, size_t count)
{
    DWORD value = 0;
    for (size_t i=0; i<count; ++i) value |= (DWORD)(unsigned char)bytes[i] << (8*i);
    return value;
}

static BOOL unpack_glm_wav(char *audio, size_t *size, DWORD *sample_rate)
{
    if (*size < 12 || memcmp(audio,"RIFF",4) || memcmp(audio+8,"WAVE",4)) return FALSE;
    DWORD rate = 0;
    char *pcm = NULL;
    size_t pcm_size = 0;
    for (size_t i=12; i+8<=*size;) {
        size_t length = wave_number(audio+i+4,4);
        if (length > *size-i-8) return FALSE;
        char *data = audio+i+8;
        if (!memcmp(audio+i,"fmt ",4)) {
            if (length < 16 || wave_number(data,2)!=1 || wave_number(data+2,2)!=1 ||
                wave_number(data+14,2)!=16) return FALSE;
            rate = wave_number(data+4,4);
        } else if (!memcmp(audio+i,"data",4) && !pcm) {
            pcm = data;
            pcm_size = length;
        }
        i += 8+length+(length%2);
    }
    if (!pcm || !pcm_size || pcm_size%2 || rate < 8000 || rate > 48000) return FALSE;
    memmove(audio,pcm,pcm_size);
    *size = pcm_size;
    *sample_rate = rate;
    return TRUE;
}

static int read_pcm(HINTERNET request, DWORD status, void *context, wchar_t *error)
{
    VoiceResponse *response = context;
    if (status != 200) { status_error(request,status,response->cancel,error); return 0; }
    if (response->provider == AI_DEEPSEEK) {
        wchar_t type[96] = {0};
        DWORD bytes = sizeof(type);
        if (!WinHttpQueryHeaders(request,WINHTTP_QUERY_CONTENT_TYPE,WINHTTP_HEADER_NAME_BY_INDEX,
                type,&bytes,WINHTTP_NO_HEADER_INDEX) ||
            (_wcsnicmp(type,L"audio/pcm",9) || (type[9] && type[9] != L';'))) {
            wcscpy_s(error,DS_ERROR_SIZE,L"播报服务返回的音频格式无效。");
            return 0;
        }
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
    *response->sample_rate = 24000;
    if (response->provider == AI_GLM && !unpack_glm_wav(audio,&size,response->sample_rate)) {
        free(audio);
        wcscpy_s(error,DS_ERROR_SIZE,L"智谱播报返回了不支持的 WAV 音频。");
        return 0;
    }
    *response->pcm = audio;
    *response->size = size;
    return 1;
}

static int synthesize_piece(const AiConnection *connection, const wchar_t *text, HANDLE cancel,
                            char **pcm, size_t *size, DWORD *sample_rate, wchar_t error[DS_ERROR_SIZE])
{
    *pcm = NULL;
    *size = 0;
    error[0] = 0;
    char *body = build_speech_body(text,connection->provider);
    if (!body || strlen(body) > 64u*1024) {
        cJSON_free(body);
        wcscpy_s(error,DS_ERROR_SIZE,L"没有可播报的内容，或文字超过长度限制。");
        return 0;
    }
    VoiceResponse response = {0};
    response.cancel = cancel;
    response.pcm = pcm;
    response.size = size;
    response.sample_rate = sample_rate;
    response.provider = connection->provider;
    const wchar_t *path = connection->provider == AI_GLM ?
        L"/api/paas/v4/audio/speech" : L"/v1/tools/tts";
    int ok = post_request(connection,path,L"application/json",body,strlen(body),
        cancel,read_pcm,&response,error);
    cJSON_free(body);
    return ok;
}

int Ai_Synthesize(const AiConnection *connection, const wchar_t *text, HANDLE cancel,
                  char **pcm, size_t *size, DWORD *sample_rate, wchar_t error[DS_ERROR_SIZE])
{
    *pcm = NULL;
    *size = 0;
    *sample_rate = 0;
    if (connection->provider == AI_DEEPSEEK)
        return synthesize_piece(connection,text,cancel,pcm,size,sample_rate,error);
    const size_t limit = 32u*1024*1024;
    while (*text && !is_cancelled(cancel)) {
        wchar_t piece[1025];
        size_t n = min(wcslen(text),_countof(piece)-1);
        if (IS_HIGH_SURROGATE(text[n-1])) --n;
        if (!n) break;
        if (text[n]) {
            for (size_t i=n; i>n*3/4; --i)
                if (wcschr(L"。！？；\n.!?",text[i-1])) { n=i; break; }
        }
        wcsncpy_s(piece,_countof(piece),text,n);
        text += n;
        const wchar_t *spoken = piece;
        while (iswspace(*spoken)) ++spoken;
        if (!*spoken) continue;
        char *data = NULL;
        size_t length = 0;
        DWORD rate = 0;
        if (!synthesize_piece(connection,spoken,cancel,&data,&length,&rate,error)) goto fail;
        if ((*sample_rate && *sample_rate != rate) || length > limit-*size) {
            free(data);
            wcscpy_s(error,DS_ERROR_SIZE,L"播报音频格式发生变化或超过大小上限。");
            goto fail;
        }
        char *buffer = realloc(*pcm,*size+length);
        if (!buffer) {
            free(data);
            wcscpy_s(error,DS_ERROR_SIZE,L"内存不足，无法合并播报音频。");
            goto fail;
        }
        *pcm = buffer;
        memcpy(buffer+*size,data,length);
        free(data);
        *size += length;
        *sample_rate = rate;
    }
    if (!*text && !is_cancelled(cancel) && *size) return 1;
fail:
    free(*pcm);
    *pcm = NULL;
    *size = 0;
    return 0;
}

int Ai_TestFormats(void)
{
    unsigned char wav[46] = { 'R','I','F','F' };
    wav[45] = 255;
    size_t size = 0;
    char *body = build_voice_form(wav,sizeof(wav),"testBoundary",AI_DEEPSEEK,&size);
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

    body = build_speech_body(L"小蓝",AI_DEEPSEEK);
    cJSON *json = body ? cJSON_Parse(body) : NULL;
    const char *voice = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json,"voice_id"));
    const char *format = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json,"format"));
    ok = ok && voice && !strcmp(voice,"stella") && format && !strcmp(format,"pcm");
    cJSON_Delete(json);
    cJSON_free(body);
    body = build_voice_form(wav,sizeof(wav),"testBoundary",AI_GLM,&size);
    ok = ok && body && strstr(body,"glm-asr-2512") && strstr(body,"stream\"\r\n\r\nfalse");
    free(body);
    body = build_speech_body(L"小蓝",AI_GLM);
    json = body ? cJSON_Parse(body) : NULL;
    format = json_string(json,"response_format");
    voice = json_string(json,"model");
    ok = ok && format && !strcmp(format,"wav") && voice && !strcmp(voice,"glm-tts");
    cJSON_Delete(json);
    cJSON_free(body);
    char clip[] = {
        'R','I','F','F',38,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,
        1,0,1,0,-64,0x5d,0,0,-128,-69,0,0,2,0,16,0,
        'd','a','t','a',2,0,0,0,0x12,0x34
    };
    size = sizeof(clip);
    DWORD rate = 0;
    ok = ok && unpack_glm_wav(clip,&size,&rate) && size==2 && rate==24000 &&
         clip[0]==0x12 && clip[1]==0x34;
    SearchSource sources[SEARCH_SOURCE_LIMIT];
    int count = 0;
    SearchResponse search = {AI_GLM,NULL,sources,&count};
    ok = ok && parse_search("{\"search_result\":[{\"link\":\"https://example.com/a\","
        "\"title\":\"结果\",\"content\":\"摘要\"},{\"link\":\"https://example.com/a\"},"
        "{\"link\":\"file:///C:/example\"}]}",&search) &&
        count==1 && !wcscmp(sources[0].snippet,L"摘要");
    count = 0;
    search.provider = AI_DEEPSEEK;
    ok = ok && parse_search("{\"results\":[{\"url\":\"https://example.com/b\","
        "\"title\":\"页面\",\"snippet\":\"介绍\"}]}",&search) &&
        count==1 && !wcscmp(sources[0].snippet,L"介绍");
    return ok;
}
