/* ============================================================
 * AI 桌面精灵 —— 第 2 天任务（纯 C + Win32 GDI 版）
 * ------------------------------------------------------------
 * 对应文档：1.3.4 每日进度「第 2 天」、4.1 桌面精灵表现与交互
 *
 * 完成四件事：
 *   1. 无边框 + 透明 + 置顶的精灵窗口（洋红 RGB(255,0,255) 作为透明色键）
 *   2. 按住精灵身体可以拖动窗口
 *   3. 8 帧循环的待机动画（呼吸、漂浮、眨眼、眼珠轻微移动）
 *   4. 右键菜单：和小蓝聊天 / 回到屏幕右下角 / 退出
 *
 * 说明：
 *   全部使用 C 语言与 Windows 原生 GDI 绘制，不依赖 EasyX，也没有任何
 *   C++ 特性；源码后缀为 .c，可直接用 cl /TC 编译。
 *
 * 运行环境：Windows 10/11 + Visual Studio 2022（x64）
 * 链接库：user32.lib gdi32.lib shell32.lib
 * ============================================================ */

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#ifndef WINVER
#define WINVER 0x0601
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* ---------- 可调参数 ---------- */
#define WIN_W            260                  /* 精灵窗口宽 */
#define WIN_H            300                  /* 精灵窗口高 */
#define KEY_COLOR        RGB(255, 0, 255)     /* 透明色键：绘制时禁止使用此颜色 */

#define BODY_CX          (WIN_W / 2)          /* 身体圆心 X */
#define BODY_CY          155                  /* 身体圆心 Y */
#define BODY_R           78                   /* 拖动命中半径 */

#define MENU_ID_CHAT     1001
#define MENU_ID_RECENTER 1002
#define MENU_ID_EXIT     1003

#define TIMER_ANIM       1

/* ---------- 全局状态 ---------- */
static HWND    g_hwnd = NULL;
static BOOL    g_running = TRUE;

static BOOL    g_dragging = FALSE;            /* 是否正在拖动 */
static POINT   g_drag_offset = { 0, 0 };      /* 抓取点相对窗口左上角的偏移 */
static BOOL    g_last_right_down = FALSE;     /* 右键边沿检测 */

static HDC     g_mem_dc = NULL;               /* 双缓冲 */
static HBITMAP g_mem_bmp = NULL;
static HBITMAP g_mem_old_bmp = NULL;
static HFONT   g_font_hint = NULL;

/* ============================================================
 * 一、GDI 绘制小工具
 * ============================================================ */

/* 用纯色填充矩形（无边框） */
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

/* 用纯色填充椭圆（无边框），参数是外接矩形 */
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

/* 用纯色填充圆 */
static void FillCircleColor(HDC dc, int cx, int cy, int radius, COLORREF color)
{
    FillEllipseColor(dc, cx - radius, cy - radius, cx + radius, cy + radius, color);
}

/* 用纯色填充圆角矩形（无边框） */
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

/* 画一条圆头粗线 */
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

/* 透明背景输出文字 */
static void DrawTextColor(HDC dc, int x, int y, const wchar_t* text,
                          COLORREF color, HFONT font)
{
    HFONT old_font = (HFONT)SelectObject(dc, font);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    TextOutW(dc, x, y, text, (int)wcslen(text));

    SelectObject(dc, old_font);
}

/* ============================================================
 * 二、窗口相关
 * ============================================================ */

/* 计算"屏幕右下角"的默认位置 */
static void GetDefaultPosition(int* x, int* y)
{
    int screen_w = GetSystemMetrics(SM_CXSCREEN);
    int screen_h = GetSystemMetrics(SM_CYSCREEN);

    *x = screen_w - WIN_W - 40;
    *y = screen_h - WIN_H - 80;

    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
}

/* 回到默认位置 */
static void MoveToDefaultPosition(void)
{
    int x, y;

    GetDefaultPosition(&x, &y);
    SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, WIN_W, WIN_H,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

/* 判断鼠标是否落在精灵身体上（窗口内坐标） */
static BOOL IsInSpriteBody(int local_x, int local_y)
{
    int dx = local_x - BODY_CX;
    int dy = local_y - BODY_CY;

    return (dx * dx + dy * dy) <= (BODY_R + 6) * (BODY_R + 6);
}

/* ============================================================
 * 三、右键菜单与鼠标交互
 * ============================================================ */

/* 启动第 5~6 天的聊天窗口 */
static void LaunchChatApp(void)
{
    wchar_t exe_dir[MAX_PATH] = { 0 };
    wchar_t chat_path[MAX_PATH] = { 0 };
    wchar_t* slash;

    GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    slash = wcsrchr(exe_dir, L'\\');
    if (slash != NULL) {
        *slash = L'\0';
    }

    /* 先在 ..\day05-06\ 下找，再找 exe 同目录 */
    _snwprintf(chat_path, MAX_PATH, L"%s\\..\\day05-06\\Day56GUI.exe", exe_dir);
    if (GetFileAttributesW(chat_path) == INVALID_FILE_ATTRIBUTES) {
        _snwprintf(chat_path, MAX_PATH, L"%s\\Day56GUI.exe", exe_dir);
    }
    if (GetFileAttributesW(chat_path) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(g_hwnd,
                    L"没有找到聊天程序 Day56GUI.exe。\n"
                    L"请先按 day05-06 目录里的说明编译聊天窗口。",
                    L"AI 桌面精灵", MB_ICONINFORMATION | MB_OK);
        return;
    }

    ShellExecuteW(g_hwnd, L"open", chat_path, NULL, NULL, SW_SHOWNORMAL);
}

static void ShowContextMenu(void)
{
    POINT pt;
    HMENU menu;
    int cmd;

    GetCursorPos(&pt);

    menu = CreatePopupMenu();
    if (menu == NULL) {
        return;
    }

    AppendMenuW(menu, MF_STRING, MENU_ID_CHAT, L"和小蓝聊天");
    AppendMenuW(menu, MF_STRING, MENU_ID_RECENTER, L"回到屏幕右下角");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, MENU_ID_EXIT, L"退出精灵");

    /* 弹出菜单需要窗口处于前台，否则点击空白处可能不会自动关闭 */
    SetForegroundWindow(g_hwnd);

    cmd = (int)TrackPopupMenu(menu,
                              TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                              pt.x, pt.y, 0, g_hwnd, NULL);

    PostMessage(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd == MENU_ID_CHAT) {
        LaunchChatApp();
    } else if (cmd == MENU_ID_RECENTER) {
        MoveToDefaultPosition();
    } else if (cmd == MENU_ID_EXIT) {
        g_running = FALSE;
    }
}

/* 每帧调用：用 GetAsyncKeyState 轮询，窗口不抢焦点也能拖动 */
static void UpdateMouseInteraction(void)
{
    POINT pt;
    RECT rc;
    BOOL left_down;
    BOOL right_down;
    int local_x, local_y;

    GetCursorPos(&pt);
    GetWindowRect(g_hwnd, &rc);

    local_x = pt.x - rc.left;
    local_y = pt.y - rc.top;

    left_down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    right_down = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;

    /* --- 左键拖动：必须按在身体上 --- */
    if (!g_dragging && left_down && IsInSpriteBody(local_x, local_y)) {
        g_dragging = TRUE;
        g_drag_offset.x = local_x;
        g_drag_offset.y = local_y;
    }

    if (g_dragging) {
        if (left_down) {
            SetWindowPos(g_hwnd, HWND_TOPMOST,
                         pt.x - g_drag_offset.x,
                         pt.y - g_drag_offset.y,
                         0, 0,
                         SWP_NOSIZE | SWP_NOACTIVATE);
        } else {
            g_dragging = FALSE;
        }
    }

    /* --- 右键菜单：只在身体上触发，且只触发一次 --- */
    if (right_down && !g_last_right_down && IsInSpriteBody(local_x, local_y)) {
        ShowContextMenu();
    }
    g_last_right_down = right_down;
}

/* ============================================================
 * 四、待机帧动画
 * ============================================================ */

static void DrawIdleSprite(HDC dc, ULONGLONG elapsed_ms)
{
    /* 8 帧循环：每 120ms 换一帧，约 0.96 秒一个呼吸周期 */
    static const int bob[8] = { 0, -1, -2, -3, -2, -1, 0, 1 };
    static const int grow[8] = { 0, 0, 1, 2, 2, 1, 1, 0 };

    int frame = (int)((elapsed_ms / 120) % 8);
    int g = grow[frame] / 2;
    int blink = ((elapsed_ms + 1200) % 3600) < 150;
    int look = (int)(sin(elapsed_ms / 900.0) * 2.0);

    COLORREF skin = RGB(255, 224, 200);
    COLORREF hair = RGB(76, 132, 205);
    COLORREF shirt = RGB(122, 205, 255);
    COLORREF pants = RGB(86, 150, 218);
    COLORREF shoe = RGB(52, 80, 120);
    COLORREF ink = RGB(52, 62, 92);
    COLORREF blush = RGB(255, 168, 190);

    int cx = BODY_CX;
    int dy = bob[frame];
    int head_cy = 120 + dy;
    int head_r = 40 + g;
    int hair_r = head_r + 5;
    int body_top = head_cy + 38;
    int body_bottom = body_top + 72;
    int body_left = 96 - g;
    int body_right = 164 + g;

    /* --- 腿和鞋 --- */
    FillRoundColor(dc, cx - 18, body_bottom - 4, cx - 4, body_bottom + 22, 12, pants);
    FillRoundColor(dc, cx + 4, body_bottom - 4, cx + 18, body_bottom + 22, 12, pants);

    FillEllipseColor(dc, cx - 22, body_bottom + 16, cx - 2, body_bottom + 30, shoe);
    FillEllipseColor(dc, cx + 2, body_bottom + 16, cx + 22, body_bottom + 30, shoe);

    /* --- 手臂 --- */
    FillRoundColor(dc, body_left - 14, body_top + 8, body_left + 4, body_top + 50, 18, shirt);
    FillRoundColor(dc, body_right - 4, body_top + 8, body_right + 14, body_top + 50, 18, shirt);

    FillCircleColor(dc, body_left - 5, body_top + 56, 7, skin);
    FillCircleColor(dc, body_right + 5, body_top + 56, 7, skin);

    /* --- 身体 --- */
    FillRoundColor(dc, body_left, body_top, body_right, body_bottom, 26, shirt);
    FillEllipseColor(dc, cx - 16, body_top + 2, cx + 16, body_top + 14, RGB(190, 235, 255));

    /* --- 头发（后层） --- */
    FillCircleColor(dc, cx, head_cy - 6, hair_r, hair);

    /* --- 脸 --- */
    FillEllipseColor(dc, cx - head_r, head_cy - head_r + 12,
                     cx + head_r, head_cy + head_r, skin);

    /* 两侧头发 */
    FillEllipseColor(dc, cx - hair_r, head_cy - 12, cx - head_r + 4, head_cy + 28, hair);
    FillEllipseColor(dc, cx + head_r - 4, head_cy - 12, cx + hair_r, head_cy + 28, hair);

    /* 发夹 */
    FillCircleColor(dc, cx + 30, head_cy - 30, 6, RGB(255, 214, 92));

    /* --- 眼睛 --- */
    if (blink) {
        DrawLineColor(dc, cx - 22, head_cy + 2, cx - 8, head_cy + 2, ink, 3);
        DrawLineColor(dc, cx + 8, head_cy + 2, cx + 22, head_cy + 2, ink, 3);
    } else {
        FillEllipseColor(dc, cx - 24, head_cy - 10, cx - 8, head_cy + 10, RGB(255, 255, 255));
        FillEllipseColor(dc, cx + 8, head_cy - 10, cx + 24, head_cy + 10, RGB(255, 255, 255));

        FillCircleColor(dc, cx - 15 + look, head_cy + 1, 5, ink);
        FillCircleColor(dc, cx + 15 + look, head_cy + 1, 5, ink);

        FillCircleColor(dc, cx - 17 + look, head_cy - 2, 2, RGB(255, 255, 255));
        FillCircleColor(dc, cx + 13 + look, head_cy - 2, 2, RGB(255, 255, 255));
    }

    /* --- 腮红 --- */
    FillEllipseColor(dc, cx - 36, head_cy + 12, cx - 24, head_cy + 22, blush);
    FillEllipseColor(dc, cx + 24, head_cy + 12, cx + 36, head_cy + 22, blush);

    /* --- 微笑 --- */
    DrawLineColor(dc, cx - 8, head_cy + 18, cx, head_cy + 25, ink, 3);
    DrawLineColor(dc, cx, head_cy + 25, cx + 8, head_cy + 18, ink, 3);
}

/* 启动后 5 秒内显示操作提示 */
static void DrawHint(HDC dc, ULONGLONG elapsed_ms)
{
    static const wchar_t* hint = L"左键拖动  ·  右键菜单";
    SIZE size;
    int text_w;
    int left, top, right, bottom;
    HBRUSH brush;
    HPEN pen;
    HBRUSH old_brush;
    HPEN old_pen;

    if (elapsed_ms > 5000) {
        return;
    }

    SelectObject(dc, g_font_hint);
    SetBkMode(dc, TRANSPARENT);

    {
        HGDIOBJ old_font = SelectObject(dc, g_font_hint);
        GetTextExtentPoint32W(dc, hint, (int)wcslen(hint), &size);
        SelectObject(dc, old_font);
    }

    text_w = size.cx;
    left = BODY_CX - text_w / 2 - 12;
    top = WIN_H - 40;
    right = BODY_CX + text_w / 2 + 12;
    bottom = WIN_H - 8;

    brush = CreateSolidBrush(RGB(255, 255, 255));
    pen = CreatePen(PS_SOLID, 2, RGB(180, 200, 230));
    old_brush = (HBRUSH)SelectObject(dc, brush);
    old_pen = (HPEN)SelectObject(dc, pen);

    RoundRect(dc, left, top, right, bottom, 16, 16);

    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(pen);
    DeleteObject(brush);

    DrawTextColor(dc, BODY_CX - text_w / 2, WIN_H - 33, hint,
                  RGB(80, 92, 112), g_font_hint);
}

/* ============================================================
 * 五、窗口过程
 * ============================================================ */

static LRESULT CALLBACK SpriteWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    (void)lparam;

    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        SetTimer(hwnd, TIMER_ANIM, 16, NULL);
        return 0;

    case WM_TIMER:
        if (wparam == TIMER_ANIM) {
            UpdateMouseInteraction();
            if (!g_running) {
                DestroyWindow(hwnd);
                return 0;
            }
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        ULONGLONG elapsed_ms = GetTickCount64();

        /* 背景填成透明色键，其余部分才可见 */
        FillRectColor(g_mem_dc, 0, 0, WIN_W, WIN_H, KEY_COLOR);
        DrawIdleSprite(g_mem_dc, elapsed_ms);
        DrawHint(g_mem_dc, elapsed_ms);

        BitBlt(dc, 0, 0, WIN_W, WIN_H, g_mem_dc, 0, 0, SRCCOPY);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_ANIM);
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

/* ============================================================
 * 六、入口
 * ============================================================ */

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE prev_instance,
                    PWSTR cmd_line, int show_cmd)
{
    WNDCLASSEXW wc;
    MSG msg;
    int x, y;

    (void)prev_instance;
    (void)cmd_line;
    (void)show_cmd;

    /* 高分屏适配：坐标使用真实像素，避免鼠标位置偏移 */
    SetProcessDPIAware();

    g_font_hint = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei");

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = SpriteWndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"AIDesktopSpriteDay2";
    RegisterClassExW(&wc);

    GetDefaultPosition(&x, &y);
    g_hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                             wc.lpszClassName, L"AI 桌面精灵", WS_POPUP,
                             x, y, WIN_W, WIN_H,
                             NULL, NULL, instance, NULL);
    if (g_hwnd == NULL) {
        return 1;
    }

    /* 洋红作为透明色 */
    SetLayeredWindowAttributes(g_hwnd, KEY_COLOR, 0, LWA_COLORKEY);

    /* 创建双缓冲，避免闪烁 */
    {
        HDC screen = GetDC(NULL);
        g_mem_dc = CreateCompatibleDC(screen);
        g_mem_bmp = CreateCompatibleBitmap(screen, WIN_W, WIN_H);
        g_mem_old_bmp = (HBITMAP)SelectObject(g_mem_dc, g_mem_bmp);
        ReleaseDC(NULL, screen);
    }

    ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(g_hwnd);

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_mem_dc != NULL) {
        SelectObject(g_mem_dc, g_mem_old_bmp);
        DeleteObject(g_mem_bmp);
        DeleteDC(g_mem_dc);
    }
    if (g_font_hint != NULL) {
        DeleteObject(g_font_hint);
    }

    return 0;
}
