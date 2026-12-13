#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <shellapi.h>

#include "actions/system.h"
#include "cJSON.h"

typedef struct {
    const char *alias;   /* 中文显示名 */
    const char *target;  /* 实际可执行文件名 */
} AppAlias;

/* 仅允许以下系统应用，不接受路径和附加参数。 */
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
        if (strcmp(raw, kAliases[i].alias) == 0 || _stricmp(raw, kAliases[i].target) == 0) {
            return kAliases[i].target;
        }
    }
    return NULL;
}

BOOL System_IsAllowed(const char *name)
{
    return name && ResolveApp(name) != NULL;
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
    wchar_t dir[MAX_PATH], file[64];
    SHELLEXECUTEINFOW sei;
    char message[320];

    if (!cJSON_IsString(app) || !app->valuestring || !app->valuestring[0]) {
        *out_msg = MakeResult(FALSE, "缺少必填参数：app");
        return -1;
    }

    target = ResolveApp(app->valuestring);
    UINT size = target && strcmp(target, "explorer.exe") == 0 ?
        GetWindowsDirectoryW(dir, MAX_PATH) : GetSystemDirectoryW(dir, MAX_PATH);
    if (!target || launch_args || !size || size >= MAX_PATH ||
        !Utf8ToWide(target, file, _countof(file)) ||
        swprintf_s(wexe, _countof(wexe), L"%ls\\%ls", dir, file) < 0) {
        *out_msg = MakeResult(FALSE, "不支持该应用或参数。");
        return -1;
    }

    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = wexe;
    sei.nShow = SW_SHOWNORMAL;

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

BOOL System_CheckDrive(const cJSON *args, char **out_msg)
{
    const char *root = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args,"root"));
    if (!root || strlen(root) != 3 || root[0] < 'A' || root[0] > 'Z' ||
        root[1] != ':' || root[2] != '\\') {
        *out_msg = MakeResult(FALSE,"请使用盘符根目录，例如 C:\\。");
        return FALSE;
    }

    DWORD drives = GetLogicalDrives();
    if (!drives) {
        *out_msg = MakeResult(FALSE,"无法读取 Windows 的盘符列表。");
        return FALSE;
    }
    if (!(drives & (1UL << (root[0]-'A')))) {
        char message[80];
        snprintf(message,sizeof(message),"当前电脑没有 %c 盘。",root[0]);
        *out_msg = MakeResult(FALSE,message);
        return FALSE;
    }
    return TRUE;
}

static int Act_OpenDrive(const cJSON *args, char **out_msg)
{
    if (!System_CheckDrive(args,out_msg)) return -1;
    const char *root = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args,"root"));
    wchar_t folder[] = {(wchar_t)root[0],L':',L'\\',0};
    UINT type = GetDriveTypeW(folder);
    if (type == DRIVE_REMOTE || type == DRIVE_NO_ROOT_DIR || type == DRIVE_UNKNOWN) {
        *out_msg = MakeResult(FALSE,"此盘符不是当前可打开的本地驱动器。");
        return -1;
    }

    SHELLEXECUTEINFOW request = {0};
    request.cbSize = sizeof(request);
    request.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    request.lpVerb = L"open";
    request.lpFile = folder;
    request.nShow = SW_SHOWNORMAL;
    char message[128];
    BOOL opened = ShellExecuteExW(&request);
    if (opened) {
        snprintf(message,sizeof(message),"已在资源管理器中打开 %c 盘。",root[0]);
    } else {
        snprintf(message,sizeof(message),"打开 %c 盘失败（Windows 错误 %lu）。",
            root[0],(unsigned long)GetLastError());
    }
    *out_msg = MakeResult(opened,message);
    return opened ? 0 : -1;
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
    "{\"type\":\"object\",\"properties\":{\"app\":{\"type\":\"string\","
    "\"enum\":[\"记事本\",\"计算器\",\"画图\",\"资源管理器\"]}},\"required\":[\"app\"]}";

static const char kSchemaOpenDrive[] =
    "{\"type\":\"object\",\"properties\":{\"root\":{\"type\":\"string\"}},\"required\":[\"root\"]}";

static const char kSchemaGetTime[] =
    "{\"type\":\"object\",\"properties\":{},\"required\":[]}";

/* 文档 4.4：静态数组定义工具，新增工具只需追加一项并实现处理函数 */
static const ActionDef kActions[] = {
    { "get_current_time", "获取本机当前时间。", RISK_L0,
      kSchemaGetTime, Act_GetTime, 11 },
    { "open_app", "仅在用户明确要求打开记事本、计算器、画图、资源管理器时使用。", RISK_L1,
      kSchemaOpenApp, Act_OpenApp, 15 },
    { "open_drive", "在资源管理器中打开本地盘符根目录。", RISK_L1,
      kSchemaOpenDrive, Act_OpenDrive, 17 }
};

const ActionDef *System_GetActions(int *count)
{
    if (count) {
        *count = (int)(sizeof(kActions) / sizeof(kActions[0]));
    }
    return kActions;
}
