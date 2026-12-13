#include <stdio.h>
#include <string.h>
#include "core/security.h"

static HWND owner;
void Sec_SetOwner(HWND hwnd) { owner = hwnd; }
BOOL Sec_CheckRisk(RiskLevel risk) { return risk != RISK_L0; }

BOOL Sec_Confirm(const char *name, const cJSON *args)
{
    if (!IsWindow(owner) || !name || !args) return FALSE;
    if (!strcmp(name,"open_drive")) {
        const char *root = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args,"root"));
        if (!root || !*root) return FALSE;
        wchar_t prompt[128];
        swprintf_s(prompt,_countof(prompt),L"在资源管理器中打开 %lc 盘（%lc:\\）？",
            (wchar_t)root[0],(wchar_t)root[0]);
        return MessageBoxW(owner,prompt,L"小蓝  ·  确认本机操作",
            MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2|MB_SETFOREGROUND) == IDYES;
    }
    const wchar_t *effect = L"启动应用";
    if (!strcmp(name, "delete_file")) effect = L"永久删除这个沙箱文件，无法撤销";
    if (!strcmp(name, "mouse_click")) effect = L"在指定屏幕坐标单击，请先核对该位置";
    if (!strcmp(name, "activate_window")) effect = L"切换到标题匹配的窗口";
    if (!strcmp(name, "type_text")) effect = L"切换到匹配窗口并输入下列文字";
    char *printed = cJSON_PrintUnformatted(args);
    if (!printed) return FALSE;
    wchar_t params[4096], prompt[4300];
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, printed, -1, params, _countof(params));
    cJSON_free(printed);
    if (!n) return FALSE;
    swprintf_s(prompt, _countof(prompt), L"即将%ls。\n\n%ls\n\n允许这次操作吗？", effect, params);
    return MessageBoxW(owner, prompt, L"小蓝  ·  确认本机操作",
        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES;
}
