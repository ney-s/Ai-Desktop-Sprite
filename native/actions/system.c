#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <shellapi.h>

#include "actions/system.h"
#include "third_party/cJSON.h"

typedef struct {
    const char *alias;   /* 中文显示名 */
    const char *target;  /* 实际可执行文件名 */
} AppAlias;

/* 中文别名只做便利解析，不作为白名单：
   未登记的软件名仍会原样交给 ShellExecuteExW（文档 US-03）。 */
static const AppAlias kAliases[] = {
    { "记事本",  "notepad.exe" },
    { "计算器",  "calc.exe" },
    { "画图",    "mspaint.exe" },
    { "资源管理器", "explorer.exe" }
};

static const char *ResolveApp(const char *raw)
{
    size_t i;

    for (i = 0; i < sizeof(kAliases) / sizeof(kAliases[0]); ++i) {
        if (strcmp(raw, kAliases[i].alias) == 0) {
            return kAliases[i].target;
        }
    }
    return raw;
}

static BOOL Utf8ToWide(const char *src, wchar_t *dst, int cap)
{
    return MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, cap) > 0;
}

static char *MakeResult(BOOL ok, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    char *text;

    if (!root) {
        return NULL;
    }
    cJSON_AddBoolToObject(root, "ok", ok ? 1 : 0);
    cJSON_AddStringToObject(root, "result", message ? message : "");
    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return text;
}

/* Act_OpenApp：L1 普通操作，ShellExecuteExW + 白名单（文档 5.7） */
int Act_OpenApp(const cJSON *args, char **out_msg)
{
    const cJSON *app = cJSON_GetObjectItemCaseSensitive(args, "app");
    const cJSON *launch_args = cJSON_GetObjectItemCaseSensitive(args, "args");
    const char *target;
    wchar_t wexe[512];
    wchar_t wargs[1024];
    SHELLEXECUTEINFOW sei;
    char message[320];

    if (!cJSON_IsString(app) || !app->valuestring || !app->valuestring[0]) {
        *out_msg = MakeResult(FALSE, "缺少必填参数：app");
        return -1;
    }

    target = ResolveApp(app->valuestring);
    if (!Utf8ToWide(target, wexe, (int)(sizeof(wexe) / sizeof(wexe[0])))) {
        *out_msg = MakeResult(FALSE, "应用名转码失败。");
        return -1;
    }

    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = wexe;
    sei.nShow = SW_SHOWNORMAL;

    if (launch_args) {
        if (!cJSON_IsString(launch_args)) {
            *out_msg = MakeResult(FALSE, "args 必须是字符串。");
            return -1;
        }
        if (launch_args->valuestring[0]) {
            if (!Utf8ToWide(launch_args->valuestring, wargs,
                            (int)(sizeof(wargs) / sizeof(wargs[0])))) {
                *out_msg = MakeResult(FALSE, "启动参数转码失败。");
                return -1;
            }
            sei.lpParameters = wargs;
        }
    }

    if (!ShellExecuteExW(&sei)) {
        snprintf(message, sizeof(message), "未找到应用「%s」或启动失败（错误码 %lu）。",
                 app->valuestring, (unsigned long)GetLastError());
        *out_msg = MakeResult(FALSE, message);
        return -1;
    }

    if (sei.hProcess) {
        CloseHandle(sei.hProcess);
    }

    snprintf(message, sizeof(message), "已启动 %s。", app->valuestring);
    *out_msg = MakeResult(TRUE, message);
    return 0;
}

static int Act_GetTime(const cJSON *args, char **out_msg)
{
    SYSTEMTIME st;
    char message[128];

    (void)args;
    GetLocalTime(&st);
    snprintf(message, sizeof(message), "当前时间：%04d-%02d-%02d %02d:%02d:%02d",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    *out_msg = MakeResult(TRUE, message);
    return 0;
}

static const char kSchemaOpenApp[] =
    "{\"type\":\"object\",\"properties\":{"
    "\"app\":{\"type\":\"string\"},"
    "\"args\":{\"type\":\"string\"}},"
    "\"required\":[\"app\"]}";

static const char kSchemaGetTime[] =
    "{\"type\":\"object\",\"properties\":{\"timezone\":{\"type\":\"string\"}},"
    "\"required\":[]}";

/* 文档 4.4：静态数组定义工具，新增工具只需追加一项并实现处理函数 */
static const ActionDef kActions[] = {
    { "get_current_time", "获取本机当前时间。", RISK_L0,
      kSchemaGetTime, Act_GetTime, 11 },
    { "open_app", "按名称启动本地应用，可选启动参数。", RISK_L1,
      kSchemaOpenApp, Act_OpenApp, 15 }
};

const ActionDef *System_GetActions(int *count)
{
    if (count) {
        *count = (int)(sizeof(kActions) / sizeof(kActions[0]));
    }
    return kActions;
}