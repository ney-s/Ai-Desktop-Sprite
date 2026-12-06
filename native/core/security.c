#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "core/security.h"

static void ToLowerCopy(const char *src, char *dst, size_t cap)
{
    size_t used = 0;

    if (!dst || cap == 0) {
        return;
    }
    for (; src && *src && used + 1 < cap; ++src, ++used) {
        char c = *src;
        dst[used] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    dst[used] = '\0';
}

static SecConfirmMode g_confirm_mode = SEC_CONFIRM_INTERACTIVE;
static BOOL g_confirm_required = FALSE;

void Sec_SetConfirmMode(SecConfirmMode mode)
{
    g_confirm_mode = mode;
    g_confirm_required = FALSE;
}

SecConfirmMode Sec_GetConfirmMode(void)
{
    return g_confirm_mode;
}

BOOL Sec_ConfirmWasRequired(void)
{
    return g_confirm_required;
}

BOOL Sec_CheckRisk(RiskLevel risk)
{
    return risk >= RISK_L2;
}

BOOL Sec_IsBlacklisted(const char *command)
{
    static const char *patterns[] = {
        "rm -rf /", "rm -fr /", "mkfs", "format c:", "format d:",
        "shutdown", "reboot", "poweroff", "del /f /s /q", "rd /s /q",
        "taskkill"
    };
    char lower[512];
    size_t i;

    if (!command || !command[0]) {
        return FALSE;
    }

    ToLowerCopy(command, lower, sizeof(lower));
    for (i = 0; i < sizeof(patterns) / sizeof(patterns[0]); ++i) {
        if (strstr(lower, patterns[i]) != NULL) {
            return TRUE;
        }
    }
    return FALSE;
}

BOOL Sec_Confirm(const char *tool_name, const cJSON *args)
{
    char message[1024];
    wchar_t wide[1024];
    char *printed;
    const char *impact = "将修改本机状态，可能无法撤销。";

    if (g_confirm_mode == SEC_CONFIRM_SKIP) {
        return TRUE;
    }
    if (g_confirm_mode == SEC_CONFIRM_REQUIRE) {
        g_confirm_required = TRUE;
        return FALSE;
    }

    printed = args ? cJSON_PrintUnformatted(args) : NULL;

    if (tool_name && strcmp(tool_name, "delete_file") == 0) {
        impact = "将永久删除指定文件，且无法恢复。";
    } else if (tool_name && strcmp(tool_name, "open_app") == 0) {
        impact = "将启动本地应用进程。";
    }

    snprintf(message, sizeof(message),
             "桌面精灵请求执行高风险操作：\n工具：%s\n参数：%s\n影响范围：%s\n\n是否允许？",
             tool_name ? tool_name : "",
             printed ? printed : "{}",
             impact);

    if (printed) {
        cJSON_free(printed);
    }

    if (MultiByteToWideChar(CP_UTF8, 0, message, -1, wide,
                            (int)(sizeof(wide) / sizeof(wide[0]))) <= 0) {
        return FALSE;
    }

    return MessageBoxW(NULL, wide, L"安全确认",
                       MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 |
                       MB_SETFOREGROUND) == IDYES;
}