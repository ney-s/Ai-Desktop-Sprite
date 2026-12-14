#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <wchar.h>
#include "engine.h"
#include "actions/file.h"
#include "actions/system.h"
#include "actions/start_apps.h"
#include "deepseek_client.h"

static BOOL model_allowed(const char *name)
{
    return name && (!strcmp(name, "get_current_time") || !strcmp(name, "open_app"));
}

/* 明确区分云端可见的功能和只能由用户本人输入的命令。 */
cJSON *Engine_Tools(void)
{
    int count;
    const ActionDef *const *defs = Action_GetAll(&count);
    cJSON *tools = cJSON_CreateArray();
    for (int i = 0; i < count; ++i) {
        const ActionDef *d = defs[i];
        if (!model_allowed(d->name)) continue;
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "type", "function");
        cJSON *fn = cJSON_AddObjectToObject(item, "function");
        cJSON_AddStringToObject(fn, "name", d->name);
        cJSON_AddStringToObject(fn, "description", d->description);
        cJSON_AddItemToObject(fn, "parameters", cJSON_Parse(d->schema_json));
        cJSON_AddItemToArray(tools, item);
    }
    return tools;
}

char *Engine_ModelCall(const char *name, const char *arguments)
{
    char *out = NULL;
    cJSON *args = arguments ? cJSON_ParseWithOpts(arguments, NULL, 1) : NULL;
    if (model_allowed(name) && cJSON_IsObject(args))
        Action_Dispatch(name, args, &out);
    cJSON_Delete(args);
    return out ? out : _strdup("{\"ok\":false,\"result\":\"拒绝调用，工具或参数无效。\"}");
}

static wchar_t *read_result(char *out)
{
    cJSON *response = out ? cJSON_Parse(out) : NULL;
    const char *result = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(response, "result"));
    wchar_t *text = decode_utf8(result ? result : "本机操作失败。");
    cJSON_Delete(response);
    free(out);
    return text;
}

static wchar_t *invoke(const char *name, cJSON *args)
{
    char *out = NULL;
    Action_Dispatch(name, args, &out);
    cJSON_Delete(args);
    return read_result(out);
}

static void add_text(cJSON *object, const char *key, const wchar_t *text)
{
    char *s = encode_utf8(text);
    if (s) cJSON_AddStringToObject(object, key, s);
    free(s);
}

static const wchar_t *skip_space(const wchar_t *s)
{
    while (*s == L' ' || *s == L'\t' || *s == L'　') ++s;
    return s;
}

static wchar_t drive_letter(wchar_t ch)
{
    if (ch >= L'ａ' && ch <= L'ｚ') return L'A' + (ch - L'ａ');
    if (ch >= L'Ａ' && ch <= L'Ｚ') return L'A' + (ch - L'Ａ');
    if (ch >= L'a' && ch <= L'z') return L'A' + (ch - L'a');
    return ch >= L'A' && ch <= L'Z' ? ch : 0;
}

static wchar_t *open_target(const wchar_t *target, BOOL direct_apps)
{
    size_t length = wcslen(target);
    while (length && wcschr(L"。！.! \t　",target[length-1])) --length;
    if (!length || length >= 64)
        return _wcsdup(L"请输入应用名或盘符，例如「打开微信」或「打开 C 盘」。");

    wchar_t name[64];
    wcsncpy_s(name,_countof(name),target,length);
    wchar_t letter = drive_letter(name[0]);
    if (letter) {
        const wchar_t *suffix = skip_space(name+1);
        if (!wcscmp(suffix,L"盘") || !wcscmp(suffix,L"盘根目录") ||
            !wcscmp(suffix,L"盘的根目录") || !wcscmp(suffix,L":") ||
            !wcscmp(suffix,L":\\") || !wcscmp(suffix,L":/") ||
            !wcscmp(suffix,L"：") || !wcscmp(suffix,L"：\\")) {
            wchar_t root[] = {letter,L':',L'\\',0};
            cJSON *args = cJSON_CreateObject();
            add_text(args,"root",root);
            return invoke("open_drive",args);
        }
        if (*suffix == L':' || *suffix == L'：' || *suffix == L'盘')
            return _wcsdup(L"只支持打开盘符根目录，例如「打开 C 盘」。");
    }
    wchar_t result[START_APP_RESULT_SIZE];
    if (direct_apps && StartApps_Open(name,result)) return _wcsdup(result);
    cJSON *args = cJSON_CreateObject();
    add_text(args,"app",name);
    if (direct_apps) {
        const char *app=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args,"app"));
        if (!System_IsAllowed(app)) {
            cJSON_Delete(args);
            swprintf_s(result,_countof(result),
                L"开始菜单中找不到「%ls」。请确认已安装，并输入开始菜单中的完整名称。",name);
            return _wcsdup(result);
        }
        char *out=NULL;
        Act_OpenApp(args,&out);
        cJSON_Delete(args);
        return read_result(out);
    }
    return invoke("open_app",args);
}

wchar_t *Engine_Local(const wchar_t *input, BOOL direct_apps)
{
    if (!wcscmp(input, L"/帮助") || !wcscmp(input, L"/工具")) {
        return _wcsdup(L"本机命令（不会发给模型）\n"
            L"/时间    打开微信    /打开 Google Chrome\n"
            L"打开任务管理器    打开控制面板\n"
            L"/打开 C 盘    /打开 D 盘\n"
            L"/切换 记事本    /输入 记事本|你好，小蓝\n"
            L"/点击 500 300    /沙箱    /删除 示例.txt\n"
            L"发送「打开 应用名」可直接启动开始菜单中的应用。打开盘符需要确认。\n"
            L"输入前请先把光标放在目标编辑区，窗口标题请尽量写完整。"
            L"删除仅限沙箱根目录的单个文件。");
    }
    if (!wcscmp(input, L"/时间") || !wcscmp(input, L"现在几点") ||
        !wcscmp(input, L"现在几点了") || !wcscmp(input, L"现在几点了？") ||
        !wcscmp(input, L"当前时间"))
        return invoke("get_current_time", cJSON_CreateObject());
    if (!wcscmp(input, L"/沙箱")) {
        char path[2048];
        return File_GetSandboxDir(path, sizeof(path)) ? decode_utf8(path) : _wcsdup(L"沙箱目录不可用。");
    }
    const wchar_t *p = input;
    if (!wcsncmp(p, L"请", 1)) p = skip_space(p+1);
    if (!wcsncmp(p, L"帮我", 2)) p = skip_space(p+2);
    if (!wcsncmp(p, L"打开", 2) || !wcsncmp(p, L"启动", 2) ||
        !wcsncmp(p, L"/打开", 3))
        return open_target(skip_space(p + (*p == L'/' ? 3 : 2)),direct_apps);
    if (*input != L'/') return NULL;
    if (!wcsncmp(input, L"/切换 ", 4)) {
        cJSON *args = cJSON_CreateObject();
        add_text(args, "title", skip_space(input + 4));
        return invoke("activate_window", args);
    }
    if (!wcsncmp(input, L"/输入 ", 4)) {
        p = skip_space(input + 4);
        const wchar_t *bar = wcschr(p, L'|');
        if (!bar || bar == p || bar - p > 255 || !bar[1])
            return _wcsdup(L"请按这个格式输入：/输入 记事本|你好，小蓝");
        wchar_t title[256];
        wcsncpy_s(title, _countof(title), p, (size_t)(bar - p));
        cJSON *args = cJSON_CreateObject();
        add_text(args, "title", title);
        add_text(args, "text", bar + 1);
        return invoke("type_text", args);
    }
    if (!wcsncmp(input, L"/点击 ", 4)) {
        int x, y;
        wchar_t extra[2];
        if (swscanf_s(input + 4, L"%d %d %1ls", &x, &y, extra, 2u) != 2)
            return _wcsdup(L"请输入两个屏幕坐标，例如 /点击 500 300");
        cJSON *args = cJSON_CreateObject();
        cJSON_AddNumberToObject(args, "x", x);
        cJSON_AddNumberToObject(args, "y", y);
        return invoke("mouse_click", args);
    }
    if (!wcsncmp(input, L"/删除 ", 4)) {
        char root[2048], path[3200];
        p = skip_space(input + 4);
        if (!*p || wcslen(p) > 255 || wcspbrk(p, L"\\/:*?\"<>|\r\n") ||
            p[wcslen(p)-1] == L'.' || !File_GetSandboxDir(root, sizeof(root)))
            return _wcsdup(L"仅支持删除沙箱根目录的普通文件，请只填文件名。");
        char *leaf = encode_utf8(p);
        if (!leaf) return _wcsdup(L"文件名无效。");
        snprintf(path, sizeof(path), "%s\\%s", root, leaf);
        free(leaf);
        cJSON *args = cJSON_CreateObject();
        cJSON_AddStringToObject(args, "path", path);
        return invoke("delete_file", args);
    }
    return _wcsdup(L"没有识别出这条本机命令。发送 /帮助 查看用法。");
}
