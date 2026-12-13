/* ============================================================
 * AI 桌面精灵 —— 第 5~6 天任务（纯 C + Win32 GDI 版）
 * ------------------------------------------------------------
 * 对应文档：1.3.4 第 5~6 天「用 cJSON 封装请求与响应，接入对话」
 *           5.3 HTTPS 请求与大模型接入、4.2 自然语言对话
 *
 * 界面：
 *   左侧小蓝头像，右侧聊天气泡，底部输入栏与发送按钮。
 *   网络请求在后台线程执行，界面保持流畅。
 *
 * 全部使用 C 语言与 Windows 原生 GDI，不依赖 EasyX，也没有任何 C++ 特性。
 *
 * 链接库：user32.lib gdi32.lib winhttp.lib comctl32.lib
 * ============================================================ */

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <process.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "llm_client.h"

/* ---------- 布局参数 ---------- */
#define WIN_W            1000
#define WIN_H            700

#define PANEL_W          300
#define CHAT_LEFT        300
#define CHAT_TOP         65
#define CHAT_RIGHT       960
#define CHAT_BOTTOM      560

#define INPUT_LEFT       300
#define INPUT_TOP        600
#define INPUT_RIGHT      850
#define INPUT_BOTTOM     650

#define SEND_LEFT        870
#define SEND_RIGHT       960

/* ---------- 消息与绘制参数 ---------- */
#define MSG_USER         0
#define MSG_AI           1
#define MSG_ERROR        2

#define MAX_BUBBLES      80
#define BUBBLE_TEXT_MAX  4096
#define BUBBLE_MAX_W     600
#define BUBBLE_PAD_X     18
#define BUBBLE_PAD_Y     14
#define BUBBLE_GAP       14

#define MAX_CONTEXT      40
#define MAX_REQUEST      (MAX_CONTEXT + 2)

#define TIMER_ANIM       1

#define WM_APP_SEND      (WM_APP + 1)
#define WM_APP_DONE      (WM_APP + 2)

/* ---------- 数据结构 ---------- */
typedef struct {
    int     kind;                     /* MSG_USER / MSG_AI / MSG_ERROR */
    wchar_t text[BUBBLE_TEXT_MAX];
    int     width;
    int     height;
} Bubble;

/* ---------- 全局状态 ---------- */
static HWND    g_hwnd = NULL;
static HDC     g_mem_dc = NULL;
static HBITMAP g_mem_bmp = NULL;
static HBITMAP g_mem_old_bmp = NULL;

static HFONT   g_font_chat = NULL;
static HFONT   g_font_title = NULL;
static HFONT   g_font_name = NULL;
static HFONT   g_font_small = NULL;

static HBRUSH  g_edit_brush = NULL;
static HWND    g_edit = NULL;
static WNDPROC g_edit_old_proc = NULL;
static int     g_button_hover = 0;

static Bubble  g_bubbles[MAX_BUBBLES];
static int     g_bubble_count = 0;
static int     g_scroll = 0;

static LLMConfig   g_cfg;
static ChatMessage g_context[MAX_CONTEXT];
static int         g_context_count = 0;

static ChatMessage g_request[MAX_REQUEST];
static int         g_request_count = 0;

static char    g_worker_reply[LLM_REPLY_MAX];
static char    g_worker_err[LLM_ERR_MAX];
static LONG    g_worker_ok = 0;
static HANDLE  g_thread = NULL;
static LONG    g_busy = 0;

/* ============================================================
 * 一、GDI 绘制小工具
 * ============================================================ */

static void FillRectColor(HDC dc, int left, int top, int right, int bottom, COLORREF color)
{
    RECT rc;
    HBRUSH brush = CreateSolidBrush(color);

    rc.left = left;
    rc.top = top;
    rc.right = right;
    rc.bottom = bottom;
    FillRect(dc, &rc, brush);
    DeleteObject(brush);
}

static void FillEllipseColor(HDC dc, int left, int top, int right, int bottom, COLORREF color)
{
    HBRUSH brush = CreateSolidBrush(color);
    HBRUSH old_brush = (HBRUSH)SelectObject(dc, brush);
    HPEN   pen = CreatePen(PS_NULL, 0, color);
    HPEN   old_pen = (HPEN)SelectObject(dc, pen);

    Ellipse(dc, left, top, right, bottom);

    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(pen);
    DeleteObject(brush);
}

static void FillCircleColor(HDC dc, int cx, int cy, int radius, COLORREF color)
{
    FillEllipseColor(dc, cx - radius, cy - radius, cx + radius, cy + radius, color);
}

static void FillRoundColor(HDC dc, int left, int top, int right, int bottom,
                           int radius, COLORREF color)
{
    HBRUSH brush = CreateSolidBrush(color);
    HBRUSH old_brush = (HBRUSH)SelectObject(dc, brush);
    HPEN   pen = CreatePen(PS_NULL, 0, color);
    HPEN   old_pen = (HPEN)SelectObject(dc, pen);

    RoundRect(dc, left, top, right, bottom, radius, radius);

    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(pen);
    DeleteObject(brush);
}

/* 带边框的圆角矩形 */
static void StrokeRoundColor(HDC dc, int left, int top, int right, int bottom,
                             int radius, COLORREF fill, COLORREF border, int border_width)
{
    HBRUSH brush = CreateSolidBrush(fill);
    HBRUSH old_brush = (HBRUSH)SelectObject(dc, brush);
    HPEN   pen = CreatePen(PS_SOLID, border_width, border);
    HPEN   old_pen = (HPEN)SelectObject(dc, pen);

    RoundRect(dc, left, top, right, bottom, radius, radius);

    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(pen);
    DeleteObject(brush);
}

static void DrawLineColor(HDC dc, int x1, int y1, int x2, int y2,
                          COLORREF color, int width)
{
    HPEN pen = CreatePen(PS_SOLID, width, color);
    HPEN old_pen = (HPEN)SelectObject(dc, pen);

    MoveToEx(dc, x1, y1, NULL);
    LineTo(dc, x2, y2);

    SelectObject(dc, old_pen);
    DeleteObject(pen);
}

static void DrawTextSimple(HDC dc, int x, int y, const wchar_t* text,
                           COLORREF color, HFONT font)
{
    HFONT old_font = (HFONT)SelectObject(dc, font);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    TextOutW(dc, x, y, text, (int)wcslen(text));

    SelectObject(dc, old_font);
}

static void DrawTextBlock(HDC dc, const wchar_t* text, RECT rc,
                          COLORREF color, HFONT font, UINT flags)
{
    HFONT old_font = (HFONT)SelectObject(dc, font);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, &rc, flags);

    SelectObject(dc, old_font);
}

/* ============================================================
 * 二、气泡测量与添加
 * ============================================================ */

static void BubbleMeasure(Bubble* bubble)
{
    SIZE one;
    RECT rc;
    HGDIOBJ old_font;
    int inner;

    old_font = SelectObject(g_mem_dc, g_font_chat);
    inner = BUBBLE_MAX_W - 2 * BUBBLE_PAD_X;

    GetTextExtentPoint32W(g_mem_dc, bubble->text,
                          (int)wcslen(bubble->text), &one);

    if ((int)one.cx <= inner) {
        bubble->width = (int)one.cx + 2 * BUBBLE_PAD_X;
    } else {
        bubble->width = BUBBLE_MAX_W;
    }
    if (bubble->width < 72) {
        bubble->width = 72;
    }

    rc.left = 0;
    rc.top = 0;
    rc.right = bubble->width - 2 * BUBBLE_PAD_X;
    rc.bottom = 0;
    DrawTextW(g_mem_dc, bubble->text, -1, &rc,
              DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);

    bubble->height = rc.bottom + 2 * BUBBLE_PAD_Y;
    if (bubble->height < 46) {
        bubble->height = 46;
    }

    SelectObject(g_mem_dc, old_font);
}

static void AddBubbleW(int kind, const wchar_t* text)
{
    Bubble* bubble;

    if (g_bubble_count >= MAX_BUBBLES) {
        memmove(&g_bubbles[0], &g_bubbles[1],
                sizeof(Bubble) * (MAX_BUBBLES - 1));
        g_bubble_count = MAX_BUBBLES - 1;
    }

    bubble = &g_bubbles[g_bubble_count];
    bubble->kind = kind;
    wcsncpy(bubble->text, text, BUBBLE_TEXT_MAX - 1);
    bubble->text[BUBBLE_TEXT_MAX - 1] = L'\0';

    BubbleMeasure(bubble);
    g_bubble_count++;
    g_scroll = 0x7FFFFFFF;   /* 新消息出现时滚到最底部 */
}

static void AddBubbleUtf8(int kind, const char* utf8)
{
    wchar_t text[BUBBLE_TEXT_MAX];

    text[0] = L'\0';
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, text, BUBBLE_TEXT_MAX);
    text[BUBBLE_TEXT_MAX - 1] = L'\0';
    AddBubbleW(kind, text);
}

static int ChatContentHeight(void)
{
    int total = 0;
    int i;

    for (i = 0; i < g_bubble_count; i++) {
        total += g_bubbles[i].height + BUBBLE_GAP;
    }
    if (g_busy) {
        total += 56 + BUBBLE_GAP;
    }
    return total;
}

/* ============================================================
 * 三、头像绘制
 * ============================================================ */

static void DrawAvatar(HDC dc, int cx, int cy, ULONGLONG elapsed_ms)
{
    int bob = (int)(sin(elapsed_ms / 650.0) * 5.0);
    int blink = ((elapsed_ms + 700) % 3600) < 140;
    int look = (int)(sin(elapsed_ms / 1100.0) * 2.0);

    COLORREF skin = RGB(255, 224, 200);
    COLORREF hair = RGB(76, 132, 205);
    COLORREF shirt = RGB(122, 205, 255);
    COLORREF pants = RGB(86, 150, 218);
    COLORREF shoe = RGB(52, 80, 120);
    COLORREF ink = RGB(52, 62, 92);
    COLORREF blush = RGB(255, 168, 190);

    int head_cy = cy - 40 + bob;
    int head_r = 44;
    int hair_r = head_r + 5;
    int body_top = head_cy + 42;
    int body_bottom = body_top + 84;
    int body_left = cx - 34;
    int body_right = cx + 34;

    /* 影子 */
    FillEllipseColor(dc, cx - 48, cy + 142, cx + 48, cy + 158, RGB(214, 226, 242));

    /* 腿和鞋 */
    FillRoundColor(dc, cx - 20, body_bottom - 6, cx - 4, body_bottom + 26, 14, pants);
    FillRoundColor(dc, cx + 4, body_bottom - 6, cx + 20, body_bottom + 26, 14, pants);
    FillEllipseColor(dc, cx - 26, body_bottom + 18, cx - 2, body_bottom + 36, shoe);
    FillEllipseColor(dc, cx + 2, body_bottom + 18, cx + 26, body_bottom + 36, shoe);

    /* 手臂 */
    FillRoundColor(dc, body_left - 16, body_top + 8, body_left + 2, body_top + 56, 20, shirt);
    FillRoundColor(dc, body_right - 2, body_top + 8, body_right + 16, body_top + 56, 20, shirt);
    FillCircleColor(dc, body_left - 7, body_top + 62, 8, skin);
    FillCircleColor(dc, body_right + 7, body_top + 62, 8, skin);

    /* 身体 */
    FillRoundColor(dc, body_left, body_top, body_right, body_bottom, 30, shirt);
    FillEllipseColor(dc, cx - 18, body_top + 2, cx + 18, body_top + 16, RGB(190, 235, 255));

    /* 头发（后层） */
    FillCircleColor(dc, cx, head_cy - 6, hair_r, hair);

    /* 脸 */
    FillEllipseColor(dc, cx - head_r, head_cy - head_r + 14,
                     cx + head_r, head_cy + head_r, skin);

    /* 两侧头发 */
    FillEllipseColor(dc, cx - hair_r, head_cy - 12, cx - head_r + 4, head_cy + 30, hair);
    FillEllipseColor(dc, cx + head_r - 4, head_cy - 12, cx + hair_r, head_cy + 30, hair);

    /* 发夹 */
    FillCircleColor(dc, cx + 34, head_cy - 34, 7, RGB(255, 214, 92));

    /* 眼睛 */
    if (blink) {
        DrawLineColor(dc, cx - 25, head_cy + 2, cx - 9, head_cy + 2, ink, 3);
        DrawLineColor(dc, cx + 9, head_cy + 2, cx + 25, head_cy + 2, ink, 3);
    } else {
        FillEllipseColor(dc, cx - 26, head_cy - 11, cx - 8, head_cy + 11, RGB(255, 255, 255));
        FillEllipseColor(dc, cx + 8, head_cy - 11, cx + 26, head_cy + 11, RGB(255, 255, 255));

        FillCircleColor(dc, cx - 17 + look, head_cy + 1, 6, ink);
        FillCircleColor(dc, cx + 17 + look, head_cy + 1, 6, ink);

        FillCircleColor(dc, cx - 19 + look, head_cy - 2, 2, RGB(255, 255, 255));
        FillCircleColor(dc, cx + 15 + look, head_cy - 2, 2, RGB(255, 255, 255));
    }

    /* 腮红 */
    FillEllipseColor(dc, cx - 40, head_cy + 13, cx - 26, head_cy + 24, blush);
    FillEllipseColor(dc, cx + 26, head_cy + 13, cx + 40, head_cy + 24, blush);

    /* 微笑 */
    DrawLineColor(dc, cx - 9, head_cy + 20, cx, head_cy + 28, ink, 3);
    DrawLineColor(dc, cx, head_cy + 28, cx + 9, head_cy + 20, ink, 3);
}

/* ============================================================
 * 四、界面绘制
 * ============================================================ */

static void DrawSidePanel(HDC dc, ULONGLONG elapsed_ms)
{
    COLORREF name_color = RGB(38, 52, 74);
    COLORREF sub_color = RGB(110, 126, 150);
    COLORREF dot_color;
    const wchar_t* status_text;

    FillRectColor(dc, 0, 0, PANEL_W, WIN_H, RGB(232, 240, 252));
    FillRectColor(dc, PANEL_W - 1, 0, PANEL_W, WIN_H, RGB(214, 226, 244));

    DrawAvatar(dc, PANEL_W / 2, 300, elapsed_ms);

    {
        SIZE size;

        HGDIOBJ old_font = SelectObject(dc, g_font_name);
        GetTextExtentPoint32W(dc, L"小蓝", 2, &size);
        SelectObject(dc, old_font);

        DrawTextSimple(dc, (PANEL_W - size.cx) / 2, 470, L"小蓝",
                       name_color, g_font_name);
    }

    if (g_busy) {
        status_text = L"思考中……";
        dot_color = RGB(245, 166, 65);
    } else if (g_cfg.mock) {
        status_text = L"本地模拟";
        dot_color = RGB(150, 162, 182);
    } else {
        status_text = L"在线";
        dot_color = RGB(64, 186, 120);
    }

    {
        SIZE size;
        int text_w;
        int total_w;
        int left;

        HGDIOBJ old_font = SelectObject(dc, g_font_small);
        GetTextExtentPoint32W(dc, status_text, (int)wcslen(status_text), &size);
        SelectObject(dc, old_font);

        text_w = size.cx;
        total_w = text_w + 18;
        left = (PANEL_W - total_w) / 2;

        FillCircleColor(dc, left + 5, 512, 5, dot_color);
        DrawTextSimple(dc, left + 18, 503, status_text, sub_color, g_font_small);
    }

    {
        const wchar_t* hint = L"Enter 发送 · 滚轮翻看历史";
        SIZE size;
        HGDIOBJ old_font = SelectObject(dc, g_font_small);
        GetTextExtentPoint32W(dc, hint, (int)wcslen(hint), &size);
        SelectObject(dc, old_font);
        DrawTextSimple(dc, (PANEL_W - size.cx) / 2, WIN_H - 44,
                       hint, RGB(140, 154, 176), g_font_small);
    }
}

static void DrawChatArea(HDC dc)
{
    int view_top = CHAT_TOP + 16;
    int view_bottom = CHAT_BOTTOM - 16;
    int view_h = view_bottom - view_top;
    int total = ChatContentHeight();
    int max_scroll = total > view_h ? total - view_h : 0;
    int y;
    int i;
    int saved;

    /* 聊天卡片 */
    StrokeRoundColor(dc, CHAT_LEFT, CHAT_TOP, CHAT_RIGHT, CHAT_BOTTOM,
                     20, RGB(255, 255, 255), RGB(226, 232, 240), 1);

    if (g_scroll > max_scroll) {
        g_scroll = max_scroll;
    }
    if (g_scroll < 0) {
        g_scroll = 0;
    }

    y = (total <= view_h) ? (view_bottom - total) : (view_top - g_scroll);

    saved = SaveDC(dc);
    IntersectClipRect(dc, CHAT_LEFT + 2, CHAT_TOP + 2, CHAT_RIGHT - 2, CHAT_BOTTOM - 2);

    for (i = 0; i < g_bubble_count; i++) {
        Bubble* bubble = &g_bubbles[i];
        int left;
        RECT text_rc;
        COLORREF fill;
        COLORREF text_color;

        if (bubble->kind == MSG_USER) {
            left = CHAT_RIGHT - 24 - bubble->width;
            fill = RGB(64, 140, 235);
            text_color = RGB(255, 255, 255);
        } else if (bubble->kind == MSG_ERROR) {
            left = CHAT_LEFT + 24;
            fill = RGB(255, 236, 236);
            text_color = RGB(196, 68, 68);
        } else {
            left = CHAT_LEFT + 24;
            fill = RGB(240, 244, 250);
            text_color = RGB(45, 55, 72);
        }

        FillRoundColor(dc, left, y, left + bubble->width, y + bubble->height, 18, fill);

        text_rc.left = left + BUBBLE_PAD_X;
        text_rc.top = y + BUBBLE_PAD_Y;
        text_rc.right = left + bubble->width - BUBBLE_PAD_X;
        text_rc.bottom = y + bubble->height - BUBBLE_PAD_Y;

        DrawTextBlock(dc, bubble->text, text_rc, text_color, g_font_chat,
                      DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);

        y += bubble->height + BUBBLE_GAP;
    }

    /* 思考中的气泡 */
    if (g_busy) {
        ULONGLONG now = GetTickCount64();
        int dots = (int)((now / 350) % 4);
        wchar_t text[24];
        int i2;
        int left = CHAT_LEFT + 24;
        int width = 132;

        wcscpy(text, L"正在思考");
        for (i2 = 0; i2 < dots; i2++) {
            wcscat(text, L"·");
        }

        FillRoundColor(dc, left, y, left + width, y + 42, 18, RGB(240, 244, 250));
        DrawTextSimple(dc, left + 18, y + 10, text, RGB(120, 134, 158), g_font_chat);
    }

    RestoreDC(dc, saved);
}

static void DrawTopBar(HDC dc)
{
    FillRectColor(dc, CHAT_LEFT, 0, WIN_W, CHAT_TOP, RGB(245, 247, 251));
    DrawTextSimple(dc, CHAT_LEFT + 24, 18, L"AI 桌面精灵 · 小蓝",
                   RGB(38, 52, 74), g_font_title);
    DrawTextSimple(dc, CHAT_LEFT + 24, 42, L"第 5~6 天 · 可视化对话",
                   RGB(140, 154, 176), g_font_small);
}

static void DrawInputBar(HDC dc)
{
    COLORREF button_fill;

    StrokeRoundColor(dc, INPUT_LEFT, INPUT_TOP, INPUT_RIGHT, INPUT_BOTTOM,
                     22, RGB(255, 255, 255), RGB(214, 224, 238), 1);

    button_fill = g_button_hover ? RGB(84, 158, 245) : RGB(64, 140, 235);
    FillRoundColor(dc, SEND_LEFT, INPUT_TOP, SEND_RIGHT, INPUT_BOTTOM, 22, button_fill);
    {
        SIZE size;

        HGDIOBJ old_font = SelectObject(dc, g_font_chat);
        GetTextExtentPoint32W(dc, L"发送", 2, &size);
        SelectObject(dc, old_font);

        DrawTextSimple(dc, (SEND_LEFT + SEND_RIGHT - size.cx) / 2,
                       (INPUT_TOP + INPUT_BOTTOM - size.cy) / 2,
                       L"发送", RGB(255, 255, 255), g_font_chat);
    }

    DrawTextSimple(dc, INPUT_LEFT, INPUT_BOTTOM + 10,
                   L"提示：内容通过 HTTPS 发送给大模型，Key 只保存在本地 config.json",
                   RGB(150, 164, 186), g_font_small);
}

static void DrawFrame(HDC dc)
{
    ULONGLONG elapsed_ms = GetTickCount64();

    FillRectColor(dc, 0, 0, WIN_W, WIN_H, RGB(245, 247, 251));
    DrawSidePanel(dc, elapsed_ms);
    DrawTopBar(dc);
    DrawChatArea(dc);
    DrawInputBar(dc);
}

/* ============================================================
 * 五、对话逻辑
 * ============================================================ */

static void WideToUtf8Buffer(const wchar_t* text, char* out, int cap)
{
    if (cap <= 0) {
        return;
    }
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out, cap, NULL, NULL);
    out[cap - 1] = '\0';
}

/* 追加一条上下文，超出上限时丢掉最早的两条 */
static void PushContext(const char* role, const char* content)
{
    ChatMessage* slot;

    if (g_context_count >= MAX_CONTEXT) {
        memmove(&g_context[0], &g_context[2],
                sizeof(ChatMessage) * (MAX_CONTEXT - 2));
        g_context_count = MAX_CONTEXT - 2;
    }

    slot = &g_context[g_context_count];
    _snprintf(slot->role, sizeof(slot->role), "%s", role);
    slot->role[sizeof(slot->role) - 1] = '\0';
    _snprintf(slot->content, sizeof(slot->content), "%s", content);
    slot->content[sizeof(slot->content) - 1] = '\0';
    g_context_count++;
}

/* 组装请求：system + 最近若干轮上下文 */
static void BuildRequest(void)
{
    int keep = g_cfg.max_rounds * 2;
    int start;
    int i;

    g_request_count = 0;

    _snprintf(g_request[0].role, sizeof(g_request[0].role), "system");
    _snprintf(g_request[0].content, sizeof(g_request[0].content), "%s",
              g_cfg.system_prompt);
    g_request_count = 1;

    if (keep > MAX_CONTEXT) {
        keep = MAX_CONTEXT;
    }
    start = g_context_count - keep;
    if (start < 0) {
        start = 0;
    }

    for (i = start; i < g_context_count; i++) {
        g_request[g_request_count] = g_context[i];
        g_request_count++;
    }
}

static unsigned __stdcall WorkerProc(void* arg)
{
    (void)arg;

    g_worker_reply[0] = '\0';
    g_worker_err[0] = '\0';
    InterlockedExchange(&g_worker_ok,
        LLM_Request(&g_cfg, g_request, g_request_count,
                    g_worker_reply, sizeof(g_worker_reply),
                    g_worker_err, sizeof(g_worker_err)));

    PostMessage(g_hwnd, WM_APP_DONE, 0, 0);
    return 0;
}

static void TriggerSend(void)
{
    wchar_t text[BUBBLE_TEXT_MAX];
    char utf8[LLM_CONTENT_MAX];
    int len;

    if (g_busy) {
        return;
    }

    len = GetWindowTextW(g_edit, text, BUBBLE_TEXT_MAX);
    while (len > 0 && (text[len - 1] == L' ' || text[len - 1] == L'\r' ||
                       text[len - 1] == L'\n' || text[len - 1] == L'\t')) {
        text[--len] = L'\0';
    }
    if (len == 0) {
        return;
    }

    AddBubbleW(MSG_USER, text);
    SetWindowTextW(g_edit, L"");

    WideToUtf8Buffer(text, utf8, sizeof(utf8));
    PushContext("user", utf8);
    BuildRequest();

    g_busy = 1;
    InvalidateRect(g_hwnd, NULL, FALSE);

    g_thread = (HANDLE)_beginthreadex(NULL, 0, WorkerProc, NULL, 0, NULL);
    if (g_thread == NULL) {
        g_busy = 0;
        AddBubbleW(MSG_ERROR, L"无法创建后台线程，请稍后重试。");
    }
}

static void HandleWorkerDone(void)
{
    if (g_thread != NULL) {
        WaitForSingleObject(g_thread, 5000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }

    if (g_worker_ok) {
        AddBubbleUtf8(MSG_AI, g_worker_reply);
        PushContext("assistant", g_worker_reply);
    } else {
        AddBubbleUtf8(MSG_ERROR, g_worker_err[0] != '\0' ? g_worker_err : "请求失败");
    }

    g_busy = 0;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

/* ============================================================
 * 六、输入框与配置
 * ============================================================ */

static LRESULT CALLBACK EditProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_KEYDOWN && wparam == VK_RETURN) {
        PostMessage(g_hwnd, WM_APP_SEND, 0, 0);
        return 0;
    }
    if (msg == WM_CHAR && (wparam == VK_RETURN || wparam == L'\n')) {
        return 0;
    }
    return CallWindowProcW(g_edit_old_proc, hwnd, msg, wparam, lparam);
}

static void CreateInputEdit(HWND parent)
{
    g_edit = CreateWindowExW(0, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
                             INPUT_LEFT + 16, INPUT_TOP + 13,
                             INPUT_RIGHT - INPUT_LEFT - 32,
                             INPUT_BOTTOM - INPUT_TOP - 26,
                             parent, (HMENU)100, GetModuleHandleW(NULL), NULL);
    if (g_edit == NULL) {
        return;
    }

    SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_font_chat, TRUE);
    SendMessageW(g_edit, EM_SETCUEBANNER, TRUE, (LPARAM)L"想对小蓝说什么……");

    g_edit_old_proc = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC,
                                                 (LONG_PTR)EditProc);
}

/* 在 exe 同目录找 config.json；找不到再试当前目录 */
static int LoadConfigFromDisk(void)
{
    wchar_t exe_path[MAX_PATH] = { 0 };
    wchar_t config_path[MAX_PATH] = { 0 };
    wchar_t* slash;
    char err[LLM_ERR_MAX];

    GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    slash = wcsrchr(exe_path, L'\\');
    if (slash != NULL) {
        *slash = L'\0';
    }

    _snwprintf(config_path, MAX_PATH, L"%s\\config.json", exe_path);
    if (LLM_LoadConfig(config_path, &g_cfg, err, sizeof(err))) {
        return 1;
    }

    if (LLM_LoadConfig(L"config.json", &g_cfg, err, sizeof(err))) {
        return 1;
    }

    /* 兜底：使用默认配置 + 本地模拟 */
    memset(&g_cfg, 0, sizeof(g_cfg));
    _snprintf(g_cfg.api_url, sizeof(g_cfg.api_url),
              "https://api.deepseek.com/v1/chat/completions");
    _snprintf(g_cfg.model, sizeof(g_cfg.model), "deepseek-chat");
    _snprintf(g_cfg.system_prompt, sizeof(g_cfg.system_prompt),
              "你是用户的桌面精灵小蓝，回答要简洁、友好，使用中文。");
    g_cfg.max_rounds = 10;
    g_cfg.mock = 1;
    return 0;
}

/* ============================================================
 * 七、窗口过程
 * ============================================================ */

static LRESULT CALLBACK ChatWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        g_edit_brush = CreateSolidBrush(RGB(255, 255, 255));
        CreateInputEdit(hwnd);
        SetTimer(hwnd, TIMER_ANIM, 40, NULL);
        return 0;

    case WM_TIMER:
        if (wparam == TIMER_ANIM) {
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);

        DrawFrame(g_mem_dc);
        BitBlt(dc, 0, 0, WIN_W, WIN_H, g_mem_dc, 0, 0, SRCCOPY);

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wparam;

        SetBkColor(dc, RGB(255, 255, 255));
        SetTextColor(dc, RGB(45, 55, 72));
        return (LRESULT)g_edit_brush;
    }

    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lparam);
        int y = GET_Y_LPARAM(lparam);
        int hover = (x >= SEND_LEFT && x <= SEND_RIGHT &&
                     y >= INPUT_TOP && y <= INPUT_BOTTOM);

        if (hover != g_button_hover) {
            g_button_hover = hover;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lparam);
        int y = GET_Y_LPARAM(lparam);

        if (x >= SEND_LEFT && x <= SEND_RIGHT &&
            y >= INPUT_TOP && y <= INPUT_BOTTOM) {
            TriggerSend();
        } else if (x >= INPUT_LEFT && x <= INPUT_RIGHT &&
                   y >= INPUT_TOP && y <= INPUT_BOTTOM) {
            SetFocus(g_edit);
        }
        return 0;
    }

    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wparam);
        int view_h = (CHAT_BOTTOM - 32) - (CHAT_TOP + 16);
        int total = ChatContentHeight();
        int max_scroll = total > view_h ? total - view_h : 0;

        g_scroll -= (delta / WHEEL_DELTA) * 48;
        if (g_scroll > max_scroll) {
            g_scroll = max_scroll;
        }
        if (g_scroll < 0) {
            g_scroll = 0;
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT) {
            POINT pt;

            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            if (pt.x >= SEND_LEFT && pt.x <= SEND_RIGHT &&
                pt.y >= INPUT_TOP && pt.y <= INPUT_BOTTOM) {
                SetCursor(LoadCursorW(NULL, IDC_HAND));
                return TRUE;
            }
        }
        break;

    case WM_APP_SEND:
        TriggerSend();
        return 0;

    case WM_APP_DONE:
        HandleWorkerDone();
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_ANIM);
        if (g_thread != NULL) {
            WaitForSingleObject(g_thread, 5000);
            CloseHandle(g_thread);
            g_thread = NULL;
        }
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

/* ============================================================
 * 八、入口
 * ============================================================ */

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE prev_instance,
                    PWSTR cmd_line, int show_cmd)
{
    WNDCLASSEXW wc;
    MSG msg;
    RECT rc;
    int window_w;
    int window_h;
    int has_config;

    (void)prev_instance;
    (void)cmd_line;
    (void)show_cmd;

    SetProcessDPIAware();

    g_font_chat = CreateFontW(-19, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
    g_font_title = CreateFontW(-22, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
    g_font_name = CreateFontW(-24, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");
    g_font_small = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = ChatWndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"AIDesktopSpriteChat";
    RegisterClassExW(&wc);

    rc.left = 0;
    rc.top = 0;
    rc.right = WIN_W;
    rc.bottom = WIN_H;
    AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX,
                       FALSE, 0);
    window_w = rc.right - rc.left;
    window_h = rc.bottom - rc.top;

    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"AI 桌面精灵 · 小蓝聊天",
                             WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX,
                             CW_USEDEFAULT, CW_USEDEFAULT, window_w, window_h,
                             NULL, NULL, instance, NULL);
    if (g_hwnd == NULL) {
        return 1;
    }

    /* 双缓冲 */
    {
        HDC screen = GetDC(NULL);
        g_mem_dc = CreateCompatibleDC(screen);
        g_mem_bmp = CreateCompatibleBitmap(screen, WIN_W, WIN_H);
        g_mem_old_bmp = (HBITMAP)SelectObject(g_mem_dc, g_mem_bmp);
        ReleaseDC(NULL, screen);
    }

    has_config = LoadConfigFromDisk();
    (void)has_config;

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    SetForegroundWindow(g_hwnd);

    if (!has_config) {
        AddBubbleW(MSG_ERROR,
                   L"没有找到 config.json，当前使用默认配置与本地模拟回复。"
                   L"把 config.json 放在程序目录并填好 API Key 即可联网。");
    }

    AddBubbleW(MSG_AI, L"你好，我是小蓝～ 有问题随时问我。");
    if (g_cfg.mock) {
        AddBubbleW(MSG_AI,
                   L"（当前是本地模拟模式）打开 config.json 填入真实 API Key，"
                   L"重启后就能联网对话了。");
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_mem_dc != NULL) {
        SelectObject(g_mem_dc, g_mem_old_bmp);
        DeleteObject(g_mem_bmp);
        DeleteDC(g_mem_dc);
    }
    if (g_edit_brush != NULL) {
        DeleteObject(g_edit_brush);
    }
    if (g_font_chat != NULL) DeleteObject(g_font_chat);
    if (g_font_title != NULL) DeleteObject(g_font_title);
    if (g_font_name != NULL) DeleteObject(g_font_name);
    if (g_font_small != NULL) DeleteObject(g_font_small);

    return 0;
}
