#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>

#include "actions/input.h"
#include "cJSON.h"

#define WINDOW_QUERY_CAP 256
#define MAX_TYPE_CHARS 2000

static BOOL Utf8ToWide(const char *src, wchar_t *dst, int cap)
{
    return MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, cap) > 0;
}

static BOOL WideToUtf8(const wchar_t *src, char *dst, int cap)
{
    return WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, cap, NULL, NULL) > 0;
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

static BOOL ContainsNoCase(const wchar_t *haystack, const wchar_t *needle)
{
    size_t len = wcslen(needle);

    if (len == 0) {
        return FALSE;
    }
    while (*haystack) {
        if (_wcsnicmp(haystack, needle, len) == 0) {
            return TRUE;
        }
        ++haystack;
    }
    return FALSE;
}

typedef struct {
    const wchar_t *query;
    HWND found;
} FindWindowCtx;

static BOOL CALLBACK FindWindowProc(HWND hwnd, LPARAM lparam)
{
    FindWindowCtx *ctx = (FindWindowCtx *)lparam;
    wchar_t title[512];

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId() || !IsWindowVisible(hwnd)) {
        return TRUE;
    }
    if (GetWindowTextW(hwnd, title, (int)(sizeof(title) / sizeof(title[0]))) <= 0) {
        return TRUE;
    }
    if (ContainsNoCase(title, ctx->query)) {
        ctx->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

static HWND FindWindowByQuery(const wchar_t *query)
{
    FindWindowCtx ctx;

    ctx.query = query;
    ctx.found = NULL;
    EnumWindows(FindWindowProc, (LPARAM)&ctx);
    return ctx.found;
}

HWND Input_FindWindowUtf8(const char *title_utf8)
{
    wchar_t query[WINDOW_QUERY_CAP];

    if (!title_utf8 || !title_utf8[0]) {
        return NULL;
    }
    if (!Utf8ToWide(title_utf8, query, (int)(sizeof(query) / sizeof(query[0])))) {
        return NULL;
    }
    return FindWindowByQuery(query);
}

static void ForceForeground(HWND hwnd)
{
    HWND foreground = GetForegroundWindow();
    DWORD foreground_thread = foreground ?
        GetWindowThreadProcessId(foreground, NULL) : 0;
    DWORD target_thread = GetWindowThreadProcessId(hwnd, NULL);
    BOOL attached = FALSE;

    if (foreground_thread && target_thread &&
        foreground_thread != target_thread) {
        attached = AttachThreadInput(foreground_thread, target_thread, TRUE);
    }

    ShowWindow(hwnd, SW_RESTORE);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);

    if (attached) {
        AttachThreadInput(foreground_thread, target_thread, FALSE);
    }
}

int Act_ActivateWindow(const cJSON *args, char **out_msg)
{
    const cJSON *title_item = cJSON_GetObjectItemCaseSensitive(args, "title");
    wchar_t query[WINDOW_QUERY_CAP];
    wchar_t title[512];
    char title_utf8[1024];
    char message[1200];
    HWND hwnd = NULL;
    int attempt;

    if (!cJSON_IsString(title_item) || !title_item->valuestring ||
        !title_item->valuestring[0]) {
        *out_msg = MakeResult(FALSE, "缺少必填参数：title");
        return -1;
    }
    if (!Utf8ToWide(title_item->valuestring, query,
                    (int)(sizeof(query) / sizeof(query[0])))) {
        *out_msg = MakeResult(FALSE, "窗口标题转码失败。");
        return -1;
    }

    /* 文档 5.7：枚举窗口 + 模糊匹配，失败时重试 */
    for (attempt = 0; attempt < 3; ++attempt) {
        hwnd = FindWindowByQuery(query);
        if (hwnd) {
            ForceForeground(hwnd);
            Sleep(120);
            if (GetForegroundWindow() == hwnd) {
                break;
            }
        }
        Sleep(150);
    }

    if (!hwnd) {
        snprintf(message, sizeof(message), "未找到标题包含「%s」的窗口。",
                 title_item->valuestring);
        *out_msg = MakeResult(FALSE, message);
        return -1;
    }
    if (GetForegroundWindow() != hwnd) {
        *out_msg = MakeResult(FALSE, "窗口已找到，但无法切换到前台。");
        return -1;
    }

    if (GetWindowTextW(hwnd, title, (int)(sizeof(title) / sizeof(title[0]))) <= 0 ||
        !WideToUtf8(title, title_utf8, (int)sizeof(title_utf8))) {
        snprintf(message, sizeof(message), "已激活窗口：%s", title_item->valuestring);
    } else {
        snprintf(message, sizeof(message), "已激活窗口：%s", title_utf8);
    }
    *out_msg = MakeResult(TRUE, message);
    return 0;
}

static BOOL SendClick(int x, int y, BOOL right, BOOL double_click)
{
    int times = double_click ? 2 : 1;
    int i;

    if (!SetCursorPos(x, y)) {
        return FALSE;
    }

    for (i = 0; i < times; ++i) {
        INPUT inputs[2];

        ZeroMemory(inputs, sizeof(inputs));
        inputs[0].type = INPUT_MOUSE;
        inputs[0].mi.dwFlags = right ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
        inputs[1].type = INPUT_MOUSE;
        inputs[1].mi.dwFlags = right ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;

        if (SendInput(2, inputs, sizeof(INPUT)) != 2) {
            return FALSE;
        }
        if (i + 1 < times) {
            Sleep(80);
        }
    }
    return TRUE;
}

int Act_MouseClick(const cJSON *args, char **out_msg)
{
    const cJSON *x_item = cJSON_GetObjectItemCaseSensitive(args, "x");
    const cJSON *y_item = cJSON_GetObjectItemCaseSensitive(args, "y");
    const cJSON *button_item = cJSON_GetObjectItemCaseSensitive(args, "button");
    const cJSON *double_item = cJSON_GetObjectItemCaseSensitive(args, "double");
    BOOL right = FALSE;
    BOOL double_click = FALSE;
    int x;
    int y;
    int vx;
    int vy;
    int vw;
    int vh;
    char message[256];

    if (!cJSON_IsNumber(x_item) || !cJSON_IsNumber(y_item)) {
        *out_msg = MakeResult(FALSE, "缺少必填参数：x 与 y");
        return -1;
    }

    if (button_item) {
        const char *button;

        if (!cJSON_IsString(button_item)) {
            *out_msg = MakeResult(FALSE, "button 必须是字符串。");
            return -1;
        }
        button = button_item->valuestring;
        if (strcmp(button, "left") == 0) {
            right = FALSE;
        } else if (strcmp(button, "right") == 0) {
            right = TRUE;
        } else {
            *out_msg = MakeResult(FALSE, "button 仅支持 left 或 right。");
            return -1;
        }
    }

    if (double_item) {
        if (!cJSON_IsBool(double_item)) {
            *out_msg = MakeResult(FALSE, "double 必须是布尔值。");
            return -1;
        }
        double_click = cJSON_IsTrue(double_item) ? TRUE : FALSE;
    }

    x = x_item->valueint;
    y = y_item->valueint;
    vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    if (x < vx || y < vy || x >= vx + vw || y >= vy + vh) {
        *out_msg = MakeResult(FALSE, "点击坐标超出屏幕范围。");
        return -1;
    }

    if (!SendClick(x, y, right, double_click)) {
        *out_msg = MakeResult(FALSE, "鼠标点击注入失败。");
        return -1;
    }

    snprintf(message, sizeof(message), "已在 (%d, %d) %s单击。",
             x, y, right ? "右键" : "左键");
    *out_msg = MakeResult(TRUE, message);
    return 0;
}

int Act_TypeText(const cJSON *args, char **out_msg)
{
    const cJSON *text_item = cJSON_GetObjectItemCaseSensitive(args, "text");
    wchar_t *wide;
    int need;
    size_t len;
    const wchar_t *p;
    char message[256];

    if (!cJSON_IsString(text_item) || !text_item->valuestring) {
        *out_msg = MakeResult(FALSE, "缺少必填参数：text");
        return -1;
    }

    need = MultiByteToWideChar(CP_UTF8, 0, text_item->valuestring, -1, NULL, 0);
    if (need <= 0) {
        *out_msg = MakeResult(FALSE, "文本转码失败。");
        return -1;
    }

    wide = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
    if (!wide) {
        *out_msg = MakeResult(FALSE, "内存不足。");
        return -1;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, text_item->valuestring, -1,
                            wide, need) <= 0) {
        free(wide);
        *out_msg = MakeResult(FALSE, "文本转码失败。");
        return -1;
    }

    len = wcslen(wide);
    if (len == 0) {
        free(wide);
        *out_msg = MakeResult(FALSE, "text 不能为空。");
        return -1;
    }
    if (len > MAX_TYPE_CHARS) {
        free(wide);
        *out_msg = MakeResult(FALSE, "文本过长（上限 2000 字符）。");
        return -1;
    }

    const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "title"));
    HWND target = Input_FindWindowUtf8(title);
    if (!target || wcspbrk(wide, L"\r\n\t")) {
        free(wide);
        *out_msg = MakeResult(FALSE, "未找到目标窗口，或文本包含换行或制表符。");
        return -1;
    }
    ForceForeground(target);
    Sleep(120);
    /* 逐字符发送，焦点变化则停止。 */
    for (p = wide; *p; ++p) {
        INPUT inputs[2];

        ZeroMemory(inputs, sizeof(inputs));
        if (GetForegroundWindow() != target) {
            free(wide);
            *out_msg = MakeResult(FALSE, "目标窗口未获得焦点或已切换，输入已停止。");
            return -1;
        }
        inputs[0].type = INPUT_KEYBOARD;
        inputs[0].ki.wScan = (WORD)(*p);
        inputs[0].ki.dwFlags = KEYEVENTF_UNICODE;
        inputs[1].type = INPUT_KEYBOARD;
        inputs[1].ki.wScan = (WORD)(*p);
        inputs[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;

        if (SendInput(2, inputs, sizeof(INPUT)) != 2) {
            free(wide);
            *out_msg = MakeResult(FALSE, "键盘输入注入失败。");
            return -1;
        }
        Sleep(2);
    }

    /* 等待目标窗口处理完输入队列，避免后续弹窗抢焦点导致末尾字符丢失 */
    Sleep(200);

    snprintf(message, sizeof(message), "已输入 %d 个字符。", (int)len);
    free(wide);
    *out_msg = MakeResult(TRUE, message);
    return 0;
}

static const char kSchemaActivateWindow[] =
    "{\"type\":\"object\",\"properties\":{\"title\":{\"type\":\"string\"}},"
    "\"required\":[\"title\"]}";

static const char kSchemaMouseClick[] =
    "{\"type\":\"object\",\"properties\":{"
    "\"x\":{\"type\":\"integer\"},"
    "\"y\":{\"type\":\"integer\"},"
    "\"button\":{\"type\":\"string\"},"
    "\"double\":{\"type\":\"boolean\"}},"
    "\"required\":[\"x\",\"y\"]}";

static const char kSchemaTypeText[] =
    "{\"type\":\"object\",\"properties\":{\"title\":{\"type\":\"string\"},\"text\":{\"type\":\"string\"}},"
    "\"required\":[\"title\",\"text\"]}";

/* order：窗口激活先于键盘输入（文档 4.3） */
static const ActionDef kActions[] = {
    { "activate_window", "按标题模糊匹配并切换到前台。", RISK_L1,
      kSchemaActivateWindow, Act_ActivateWindow, 16 },
    { "mouse_click", "在屏幕绝对坐标处单击鼠标。", RISK_L1,
      kSchemaMouseClick, Act_MouseClick, 20 },
    { "type_text", "向当前焦点窗口输入 Unicode 文本。", RISK_L1,
      kSchemaTypeText, Act_TypeText, 30 }
};

const ActionDef *Input_GetActions(int *count)
{
    if (count) {
        *count = (int)(sizeof(kActions) / sizeof(kActions[0]));
    }
    return kActions;
}
