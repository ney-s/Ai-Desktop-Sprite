﻿/* ============================================================
 * AI 桌面精灵 —— 第 2 天任务
 * ------------------------------------------------------------
 * 对应文档：1.3.4 每日进度「第 2 天」、4.1 桌面精灵表现与交互、
 *           5.1 EasyX 透明置顶窗口
 *
 * 今天完成四件事：
 *   1. 无边框 + 透明 + 置顶的精灵窗口（洋红 RGB(255,0,255) 作为透明色）
 *   2. 按住精灵身体可以拖动窗口
 *   3. 8 帧循环的待机动画（呼吸、漂浮、眨眼、眼珠轻微移动）
 *   4. 右键菜单：和小蓝聊天 / 回到屏幕右下角 / 退出
 *
 * 统一说明：
 *   第 5~6 天的聊天窗口也是 EasyX 可视化程序（day05-06\src\gui_main.cpp），
 *   右键菜单「和小蓝聊天」会直接启动它，两个程序共同组成完整的桌面精灵。
 *
 * 运行环境：Windows 10/11 + Visual Studio 2022 + EasyX（x64）
 * 链接库：EasyXw.lib winmm.lib msimg32.lib shell32.lib
 * ============================================================ */

#define _CRT_SECURE_NO_WARNINGS

/* 让 Win32 头文件暴露 Vista/Win7 之后的 API（SetProcessDPIAware、GetTickCount64） */
#ifndef WINVER
#define WINVER 0x0601
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#include <graphics.h>
#include <tchar.h>
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* ---------- 可调参数 ---------- */
#define WIN_W            260          /* 精灵窗口宽 */
#define WIN_H            300          /* 精灵窗口高 */
#define KEY_COLOR        RGB(255, 0, 255)  /* 透明色键：绘制时禁止使用此颜色 */

#define BODY_CX          (WIN_W / 2)  /* 身体圆心 X */
#define BODY_CY          155          /* 身体圆心 Y */
#define BODY_R           78           /* 身体半径 */

#define SHOW_CONSOLE     0            /* 调试时改成 1，可看到 printf 输出 */

#define MENU_ID_CHAT     1001
#define MENU_ID_RECENTER 1002
#define MENU_ID_EXIT     1003

/* ---------- 全局状态 ---------- */
static HWND g_hwnd = NULL;
static BOOL g_running = TRUE;

static BOOL  g_dragging = FALSE;          /* 是否正在拖动 */
static POINT g_drag_offset = { 0, 0 };   /* 抓取点相对窗口左上角的偏移 */
static BOOL  g_last_right_down = FALSE;  /* 右键边沿检测 */

/* ============================================================
 * 一、窗口相关
 * ============================================================ */

/* 计算"屏幕右下角"的默认位置 */
static void GetDefaultPosition(int *x, int *y)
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

/* 把 EasyX 窗口改造成：无边框、透明、置顶、工具窗口 */
static void SetupSpriteWindow(void)
{
    LONG style;
    LONG ex_style;
    int x, y;

    g_hwnd = GetHWnd();

    /* 1. 去掉标题栏和边框，改成弹出式窗口 */
    style = GetWindowLong(g_hwnd, GWL_STYLE);
    style &= ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU |
               WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    style |= WS_POPUP | WS_VISIBLE;
    SetWindowLong(g_hwnd, GWL_STYLE, style);

    /* 2. 分层窗口（透明的基础）+ 工具窗口（不显示在任务栏）+ 不抢焦点 */
    ex_style = GetWindowLong(g_hwnd, GWL_EXSTYLE);
    ex_style |= WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    SetWindowLong(g_hwnd, GWL_EXSTYLE, ex_style);

    /* 3. 指定洋红色为透明色 */
    SetLayeredWindowAttributes(g_hwnd, KEY_COLOR, 0, LWA_COLORKEY);

    /* 4. 置顶并放到屏幕右下角 */
    GetDefaultPosition(&x, &y);
    SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, WIN_W, WIN_H,
                 SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

/* 判断鼠标是否落在精灵身体上（窗口内坐标） */
static BOOL IsInSpriteBody(int local_x, int local_y)
{
    int dx = local_x - BODY_CX;
    int dy = local_y - BODY_CY;

    return (dx * dx + dy * dy) <= (BODY_R + 6) * (BODY_R + 6);
}

/* ============================================================
 * 二、鼠标交互：拖动 + 右键菜单
 * ============================================================ */

/* 启动第 5~6 天的 EasyX 聊天窗口 */
static void LaunchChatApp(void)
{
    wchar_t exe_dir[MAX_PATH] = { 0 };
    wchar_t chat_path[MAX_PATH] = { 0 };
    wchar_t *slash;

    GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    slash = wcsrchr(exe_dir, L'\\');
    if (slash != NULL) {
        *slash = L'\0';
    }

    /* build\Day2Sprite.exe 旁边、或 ..\day05-06\ 下找聊天程序 */
    swprintf_s(chat_path, MAX_PATH, L"%s\\..\\day05-06\\Day56GUI.exe", exe_dir);
    if (GetFileAttributesW(chat_path) == INVALID_FILE_ATTRIBUTES) {
        swprintf_s(chat_path, MAX_PATH, L"%s\\Day56GUI.exe", exe_dir);
    }
    if (GetFileAttributesW(chat_path) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(g_hwnd,
                    L"没有找到聊天程序 Day56GUI.exe。\n"
                    L"请先按 day05-06 目录里的说明编译 EasyX 聊天程序。",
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

    AppendMenu(menu, MF_STRING, MENU_ID_CHAT, _T("和小蓝聊天"));
    AppendMenu(menu, MF_STRING, MENU_ID_RECENTER, _T("回到屏幕右下角"));
    AppendMenu(menu, MF_SEPARATOR, 0, NULL);
    AppendMenu(menu, MF_STRING, MENU_ID_EXIT, _T("退出精灵"));

    /* 弹出菜单需要窗口处于前台，否则点击空白处可能不会自动关闭 */
    SetForegroundWindow(g_hwnd);

    cmd = (int)TrackPopupMenu(
        menu,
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

    left_down  = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    right_down = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;

    /* --- 左键拖动：必须按在身体上 --- */
    if (!g_dragging && left_down && IsInSpriteBody(local_x, local_y)) {
        g_dragging = TRUE;
        g_drag_offset.x = pt.x - rc.left;
        g_drag_offset.y = pt.y - rc.top;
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
    if (right_down && !g_last_right_down &&
        IsInSpriteBody(local_x, local_y)) {
        ShowContextMenu();
    }
    g_last_right_down = right_down;
}

/* ============================================================
 * 三、待机帧动画
 * ============================================================ */

static void DrawIdleSprite(ULONGLONG elapsed_ms)
{
    /* 8 帧循环：每 120ms 换一帧，约 0.96 秒一个呼吸周期 */
    static const int bob[8]  = { 0, -1, -2, -3, -2, -1, 0, 1 };
    static const int grow[8] = { 0,  0,  1,  2,  2,  1, 1, 0 };

    int frame = (int)((elapsed_ms / 120) % 8);
    int g = grow[frame] / 2;
    int blink = ((elapsed_ms + 1200) % 3600) < 150;
    int look  = (int)(sinf(elapsed_ms / 900.0f) * 2.0f);

    COLORREF skin  = RGB(255, 224, 200);
    COLORREF hair  = RGB(76, 132, 205);
    COLORREF shirt = RGB(122, 205, 255);
    COLORREF pants = RGB(86, 150, 218);
    COLORREF shoe  = RGB(52, 80, 120);
    COLORREF ink   = RGB(52, 62, 92);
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

    /* --- 腿和鞋（先画，上半部分会被身体盖住） --- */
    setfillcolor(pants);
    solidroundrect(cx - 18, body_bottom - 4, cx - 4, body_bottom + 22, 12, 12);
    solidroundrect(cx + 4, body_bottom - 4, cx + 18, body_bottom + 22, 12, 12);

    setfillcolor(shoe);
    solidellipse(cx - 22, body_bottom + 16, cx - 2, body_bottom + 30);
    solidellipse(cx + 2, body_bottom + 16, cx + 22, body_bottom + 30);

    /* --- 手臂 --- */
    setfillcolor(shirt);
    solidroundrect(body_left - 14, body_top + 8,
                   body_left + 4, body_top + 50, 18, 18);
    solidroundrect(body_right - 4, body_top + 8,
                   body_right + 14, body_top + 50, 18, 18);

    setfillcolor(skin);
    solidcircle(body_left - 5, body_top + 56, 7);
    solidcircle(body_right + 5, body_top + 56, 7);

    /* --- 身体 --- */
    setfillcolor(shirt);
    solidroundrect(body_left, body_top, body_right, body_bottom, 26, 26);

    setfillcolor(RGB(190, 235, 255));
    solidellipse(cx - 16, body_top + 2, cx + 16, body_top + 14);

    /* --- 头发（后层） --- */
    setfillcolor(hair);
    solidcircle(cx, head_cy - 6, hair_r);

    /* --- 脸 --- */
    setfillcolor(skin);
    solidellipse(cx - head_r, head_cy - head_r + 12,
                 cx + head_r, head_cy + head_r);

    /* 两侧头发 */
    setfillcolor(hair);
    solidellipse(cx - hair_r, head_cy - 12, cx - head_r + 4, head_cy + 28);
    solidellipse(cx + head_r - 4, head_cy - 12, cx + hair_r, head_cy + 28);

    /* 发夹 */
    setfillcolor(RGB(255, 214, 92));
    solidcircle(cx + 30, head_cy - 30, 6);

    /* --- 眼睛 --- */
    if (blink) {
        setlinecolor(ink);
        setlinestyle(PS_SOLID, 3);
        line(cx - 22, head_cy + 2, cx - 8, head_cy + 2);
        line(cx + 8, head_cy + 2, cx + 22, head_cy + 2);
    } else {
        setfillcolor(RGB(255, 255, 255));
        solidellipse(cx - 24, head_cy - 10, cx - 8, head_cy + 10);
        solidellipse(cx + 8, head_cy - 10, cx + 24, head_cy + 10);

        setfillcolor(ink);
        solidcircle(cx - 15 + look, head_cy + 1, 5);
        solidcircle(cx + 15 + look, head_cy + 1, 5);

        setfillcolor(RGB(255, 255, 255));
        solidcircle(cx - 17 + look, head_cy - 2, 2);
        solidcircle(cx + 13 + look, head_cy - 2, 2);
    }

    /* --- 腮红 --- */
    setfillcolor(blush);
    solidellipse(cx - 36, head_cy + 12, cx - 24, head_cy + 22);
    solidellipse(cx + 24, head_cy + 12, cx + 36, head_cy + 22);

    /* --- 微笑 --- */
    setlinecolor(ink);
    setlinestyle(PS_SOLID, 3);
    line(cx - 8, head_cy + 18, cx, head_cy + 25);
    line(cx, head_cy + 25, cx + 8, head_cy + 18);
}

/* 启动后 5 秒内显示操作提示 */
static void DrawHint(ULONGLONG elapsed_ms)
{
    const TCHAR *hint = _T("左键拖动  ·  右键菜单");
    int text_w;

    if (elapsed_ms > 5000) {
        return;
    }

    settextstyle(16, 0, _T("Microsoft YaHei"));
    text_w = textwidth(hint);

    setfillcolor(RGB(255, 255, 255));
    setlinecolor(RGB(180, 200, 230));
    setlinestyle(PS_SOLID, 2);
    fillroundrect(BODY_CX - text_w / 2 - 12, WIN_H - 40,
                  BODY_CX + text_w / 2 + 12, WIN_H - 8,
                  16, 16);

    setbkmode(TRANSPARENT);
    settextcolor(RGB(80, 92, 112));
    outtextxy(BODY_CX - text_w / 2, WIN_H - 33, hint);
}

/* ============================================================
 * 四、主函数
 * ============================================================ */

int main(void)
{
    MSG msg;
    ULONGLONG start_ms;

    /* 高分屏适配：让坐标使用真实像素，避免鼠标位置偏移 */
    SetProcessDPIAware();

    initgraph(WIN_W, WIN_H);
    g_hwnd = GetHWnd();

#if SHOW_CONSOLE
    if (GetConsoleWindow() != NULL) {
        ShowWindow(GetConsoleWindow(), SW_SHOW);
    }
#else
    if (GetConsoleWindow() != NULL) {
        ShowWindow(GetConsoleWindow(), SW_HIDE);
    }
#endif

    SetupSpriteWindow();

    /* 背景色就是透明色键，每帧 cleardevice 会填成洋红 */
    setbkcolor(KEY_COLOR);
    setbkmode(TRANSPARENT);

    start_ms = GetTickCount64();

    BeginBatchDraw();

    while (g_running) {
        ULONGLONG elapsed_ms;

        /* 处理窗口消息，保证窗口能正常响应系统事件 */
        while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }

        UpdateMouseInteraction();

        elapsed_ms = GetTickCount64() - start_ms;

        cleardevice();
        DrawIdleSprite(elapsed_ms);
        DrawHint(elapsed_ms);
        FlushBatchDraw();

        Sleep(16);   /* 约 60 FPS */
    }

    EndBatchDraw();
    closegraph();
    return 0;
}
