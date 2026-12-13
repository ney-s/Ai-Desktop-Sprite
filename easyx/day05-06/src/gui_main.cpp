﻿/* ============================================================
 * AI 桌面精灵 —— 第 5~6 天：EasyX 可视化文字问答
 * ------------------------------------------------------------
 * 界面：
 *   左侧：小蓝头像 + 在线状态
 *   右侧：聊天气泡（用户消息靠右，小蓝回复靠左）
 *   底部：输入栏 + 发送按钮
 *
 * 交互：
 *   点击输入栏 / 按 Enter 打开输入窗口
 *   输入内容后回车发送，回复自动显示在气泡里
 *   鼠标滚轮查看历史消息，Esc 退出
 *
 * 说明：
 *   EasyX 的头文件要求 C++ 编译，所以本文件是 .cpp；
 *   业务代码按 C 风格编写，只有字符串、容器和后台线程用了
 *   少量 C++ 标准库。
 * ============================================================ */

#define _CRT_SECURE_NO_WARNINGS

#pragma execution_character_set("utf-8")

#include <graphics.h>
#include <windows.h>

#include <atomic>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include "llm_client.h"

/* ============================================================
 * 一、常量与全局状态
 * ============================================================ */

static const int WIN_W = 1000;
static const int WIN_H = 700;

static const int CHAT_LEFT = 300;
static const int CHAT_TOP = 65;
static const int CHAT_RIGHT = 960;
static const int CHAT_BOTTOM = 560;

static const int MSG_USER = 0;
static const int MSG_AI = 1;
static const int MSG_ERROR = 2;

/* 一条要显示在界面上的消息 */
struct DisplayMessage {
    int kind;
    std::string text;
    std::vector<std::wstring> lines;
    int width;
    int height;
    int line_height;
};

static LLMConfig g_config;
static std::vector<ChatMessage> g_context;
static std::vector<DisplayMessage> g_display;

static std::thread g_worker;
static std::atomic<bool> g_busy(false);
static std::atomic<bool> g_done(false);
static std::string g_reply;
static std::string g_error;
static std::string g_pending_user;

static int g_scroll = 0;
static bool g_auto_scroll = true;

/* 聊天区离屏图层：先把消息画在这张图上，再只把可见部分贴到窗口，
 * 这样超出聊天卡片的旧消息不会盖到标题和输入栏上 */
static IMAGE g_chat_layer;

static void SendChatMessage(const std::wstring& text);

/* ============================================================
 * 二、编码与文本工具
 * ============================================================ */

static std::wstring Utf8ToWide(const std::string& text)
{
    int length;

    if (text.empty()) {
        return L"";
    }

    length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                 (int)text.size(), NULL, 0);
    if (length <= 0) {
        return L"";
    }

    std::wstring result(length, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(),
                        &result[0], length);
    return result;
}

static std::string WideToUtf8(const std::wstring& text)
{
    int length;

    if (text.empty()) {
        return "";
    }

    length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                                 (int)text.size(), NULL, 0, NULL, NULL);
    if (length <= 0) {
        return "";
    }

    std::string result(length, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(),
                        &result[0], length, NULL, NULL);
    return result;
}

static std::wstring TrimWide(const std::wstring& text)
{
    size_t begin = text.find_first_not_of(L" \t\r\n");
    size_t end;

    if (begin == std::wstring::npos) {
        return L"";
    }

    end = text.find_last_not_of(L" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

/* 按像素宽度折行，中文按单字累加宽度 */
static std::vector<std::wstring> WrapText(const std::wstring& text,
                                          int max_width)
{
    std::vector<std::wstring> lines;
    std::wstring line;
    wchar_t one[2] = { 0, 0 };
    int line_width = 0;

    for (wchar_t ch : text) {
        int char_width;

        if (ch == L'\n') {
            lines.push_back(line);
            line.clear();
            line_width = 0;
            continue;
        }

        one[0] = ch;
        char_width = textwidth(one);

        if (line_width + char_width > max_width && !line.empty()) {
            lines.push_back(line);
            line.clear();
            line_width = 0;
        }

        line += ch;
        line_width += char_width;
    }

    if (!line.empty() || lines.empty()) {
        lines.push_back(line);
    }

    return lines;
}

/* ============================================================
 * 三、配置与消息准备
 * ============================================================ */

static bool FileExists(const std::string& path)
{
    DWORD attr = GetFileAttributesA(path.c_str());

    return attr != INVALID_FILE_ATTRIBUTES &&
           (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static std::string FindConfigPath()
{
    char exe_path[MAX_PATH] = { 0 };
    std::string dir;
    std::string candidate;
    size_t pos;

    if (FileExists("config.json")) {
        return "config.json";
    }

    GetModuleFileNameA(NULL, exe_path, MAX_PATH);
    dir = exe_path;

    pos = dir.find_last_of("\\/");
    if (pos != std::string::npos) {
        dir.erase(pos);
    }

    candidate = dir + "\\config.json";
    if (FileExists(candidate)) {
        return candidate;
    }

    return "config.json";
}

/* 计算一条消息的折行结果和气泡尺寸，只在消息加入时调用一次 */
static void PrepareMessage(DisplayMessage& msg)
{
    int max_width = 0;

    settextstyle(19, 0, L"微软雅黑");
    msg.lines = WrapText(Utf8ToWide(msg.text), 560);

    for (const std::wstring& line : msg.lines) {
        int width = textwidth(line.c_str());
        if (width > max_width) {
            max_width = width;
        }
    }

    msg.width = max_width + 28;
    if (msg.width < 90) {
        msg.width = 90;
    }
    if (msg.width > 588) {
        msg.width = 588;
    }

    msg.line_height = textheight(L"国") + 6;
    msg.height = (int)msg.lines.size() * msg.line_height + 24;
}

static void AddDisplayMessage(int kind, const std::string& text)
{
    DisplayMessage msg;

    msg.kind = kind;
    msg.text = text;
    PrepareMessage(msg);

    g_display.push_back(msg);
}

/* ============================================================
 * 四、界面绘制
 * ============================================================ */

static void DrawAvatar()
{
    DWORD now = GetTickCount();
    int float_y = (int)(sin(now / 700.0) * 4.0);
    bool blink = (now % 3500) < 140;
    std::wstring status;
    int text_width;

    COLORREF skin  = RGB(255, 224, 200);
    COLORREF hair  = RGB(76, 132, 205);
    COLORREF shirt = RGB(122, 205, 255);
    COLORREF pants = RGB(86, 150, 218);
    COLORREF shoe  = RGB(52, 80, 120);
    COLORREF ink   = RGB(52, 62, 92);
    COLORREF blush = RGB(255, 168, 190);

    int cx = 150;
    int dy = float_y;
    int head_cy = 262 + dy;
    int head_r = 58;
    int hair_r = 64;
    int body_top = head_cy + 56;
    int body_bottom = body_top + 84;
    int body_left = 106;
    int body_right = 194;

    /* 影子 */
    setfillcolor(RGB(205, 218, 235));
    solidellipse(72, 448, 228, 466);

    /* 腿和鞋 */
    setfillcolor(pants);
    solidroundrect(cx - 26, body_bottom - 4, cx - 8, body_bottom + 28, 14, 14);
    solidroundrect(cx + 8, body_bottom - 4, cx + 26, body_bottom + 28, 14, 14);

    setfillcolor(shoe);
    solidellipse(cx - 34, body_bottom + 24, cx - 4, body_bottom + 40);
    solidellipse(cx + 4, body_bottom + 24, cx + 34, body_bottom + 40);

    /* 手臂 */
    setfillcolor(shirt);
    solidroundrect(body_left - 18, body_top + 10,
                   body_left + 2, body_top + 58, 20, 20);
    solidroundrect(body_right - 2, body_top + 10,
                   body_right + 18, body_top + 58, 20, 20);

    setfillcolor(skin);
    solidcircle(body_left - 8, body_top + 64, 8);
    solidcircle(body_right + 8, body_top + 64, 8);

    /* 身体 */
    setfillcolor(shirt);
    solidroundrect(body_left, body_top, body_right, body_bottom, 30, 30);

    setfillcolor(RGB(190, 235, 255));
    solidellipse(cx - 22, body_top + 2, cx + 22, body_top + 16);

    /* 头发（后层） */
    setfillcolor(hair);
    solidcircle(cx, head_cy - 6, hair_r);

    /* 脸 */
    setfillcolor(skin);
    solidellipse(cx - head_r, head_cy - head_r + 14,
                 cx + head_r, head_cy + head_r);

    /* 两侧头发 */
    setfillcolor(hair);
    solidellipse(cx - hair_r, head_cy - 14, cx - head_r + 6, head_cy + 30);
    solidellipse(cx + head_r - 6, head_cy - 14, cx + hair_r, head_cy + 30);

    /* 发夹 */
    setfillcolor(RGB(255, 214, 92));
    solidcircle(cx + 40, head_cy - 42, 8);

    /* 眼睛 */
    if (blink) {
        setlinecolor(ink);
        setlinestyle(PS_SOLID, 3);
        line(cx - 30, head_cy + 2, cx - 10, head_cy + 2);
        line(cx + 10, head_cy + 2, cx + 30, head_cy + 2);
    } else {
        setfillcolor(RGB(255, 255, 255));
        solidellipse(cx - 32, head_cy - 12, cx - 8, head_cy + 12);
        solidellipse(cx + 8, head_cy - 12, cx + 32, head_cy + 12);

        setfillcolor(ink);
        solidcircle(cx - 20, head_cy + 1, 7);
        solidcircle(cx + 20, head_cy + 1, 7);

        setfillcolor(RGB(255, 255, 255));
        solidcircle(cx - 22, head_cy - 2, 2);
        solidcircle(cx + 18, head_cy - 2, 2);
    }

    /* 腮红 */
    setfillcolor(blush);
    solidellipse(cx - 48, head_cy + 18, cx - 32, head_cy + 30);
    solidellipse(cx + 32, head_cy + 18, cx + 48, head_cy + 30);

    /* 微笑 */
    setlinecolor(ink);
    setlinestyle(PS_SOLID, 3);
    line(cx - 10, head_cy + 24, cx, head_cy + 32);
    line(cx, head_cy + 32, cx + 10, head_cy + 24);

    /* 名字 */
    settextstyle(28, 0, L"微软雅黑");
    settextcolor(RGB(35, 55, 85));
    text_width = textwidth(L"小蓝");
    outtextxy(150 - text_width / 2, 485, L"小蓝");

    /* 状态 */
    if (g_busy) {
        status = L"思考中...";
    } else if (g_config.mock) {
        status = L"本地模拟";
    } else {
        status = L"在线";
    }

    settextstyle(18, 0, L"微软雅黑");
    settextcolor(g_config.mock ? RGB(190, 120, 40) : RGB(60, 150, 100));
    text_width = textwidth(status.c_str());
    outtextxy(150 - text_width / 2, 525, status.c_str());

    setfillcolor(g_config.mock ? RGB(240, 170, 60) : RGB(70, 190, 120));
    solidcircle(150 - text_width / 2 - 14, 534, 5);
}

static void DrawMessageBubble(const DisplayMessage& msg, int top)
{
    int left;
    int right;
    COLORREF fill_color;
    COLORREF border_color;
    COLORREF text_color;

    if (msg.kind == MSG_USER) {
        right = CHAT_RIGHT - 10;
        left = right - msg.width;
    } else {
        left = CHAT_LEFT + 10;
        right = left + msg.width;
    }

    if (msg.kind == MSG_USER) {
        fill_color = RGB(120, 190, 255);
        border_color = RGB(100, 170, 240);
        text_color = RGB(20, 40, 70);
    } else if (msg.kind == MSG_ERROR) {
        fill_color = RGB(255, 235, 235);
        border_color = RGB(245, 200, 200);
        text_color = RGB(180, 40, 40);
    } else {
        fill_color = RGB(242, 246, 252);
        border_color = RGB(222, 230, 242);
        text_color = RGB(40, 45, 55);
    }

    setlinestyle(PS_SOLID, 1);
    setlinecolor(border_color);
    setfillcolor(fill_color);
    fillroundrect(left, top, right, top + msg.height, 18, 18);

    settextcolor(text_color);
    for (size_t i = 0; i < msg.lines.size(); ++i) {
        outtextxy(left + 14,
                  top + 12 + (int)i * msg.line_height,
                  msg.lines[i].c_str());
    }
}

static void DrawThinkingBubble(int top)
{
    std::wstring text = L"小蓝正在思考";
    int dot_count = (int)((GetTickCount() / 350) % 4);
    int width;
    int height;
    int left = CHAT_LEFT + 10;
    int right;

    for (int i = 0; i < dot_count; ++i) {
        text += L".";
    }

    width = textwidth(text.c_str()) + 28;
    if (width < 140) {
        width = 140;
    }
    height = textheight(L"国") + 30;
    right = left + width;

    setlinestyle(PS_SOLID, 1);
    setlinecolor(RGB(222, 230, 242));
    setfillcolor(RGB(242, 246, 252));
    fillroundrect(left, top, right, top + height, 18, 18);

    settextcolor(RGB(120, 135, 155));
    outtextxy(left + 14, top + 12, text.c_str());
}

static void DrawFrame()
{
    int total_height = 0;
    int visible_height = CHAT_BOTTOM - CHAT_TOP - 20;
    int max_scroll;
    int base_y;
    int y = 0;

    setbkcolor(RGB(246, 248, 252));
    cleardevice();

    /* 左侧面板 */
    setfillcolor(RGB(226, 238, 252));
    solidrectangle(0, 0, 280, WIN_H);

    /* 左上标题 */
    settextstyle(22, 0, L"微软雅黑");
    settextcolor(RGB(40, 60, 90));
    outtextxy(24, 24, L"AI 桌面精灵");

    settextstyle(15, 0, L"微软雅黑");
    settextcolor(RGB(110, 130, 155));
    outtextxy(24, 56, L"第 5~6 天 · 文字问答");

    DrawAvatar();

    /* 对话标题 */
    settextstyle(20, 0, L"微软雅黑");
    settextcolor(RGB(45, 65, 90));
    outtextxy(300, 22, L"对话");

    /* 聊天卡片 */
    setlinestyle(PS_SOLID, 1);
    setlinecolor(RGB(220, 230, 245));
    setfillcolor(RGB(255, 255, 255));
    fillroundrect(290, 55, 970, 570, 22, 22);

    /* 计算总高度 */
    settextstyle(19, 0, L"微软雅黑");
    for (const DisplayMessage& msg : g_display) {
        total_height += msg.height + 14;
    }
    if (g_busy) {
        total_height += textheight(L"国") + 30 + 14;
    }
    total_height -= 14;
    if (total_height < 0) {
        total_height = 0;
    }

    max_scroll = total_height - visible_height;
    if (max_scroll < 0) {
        max_scroll = 0;
    }

    if (g_auto_scroll) {
        g_scroll = max_scroll;
        g_auto_scroll = false;
    }
    if (g_scroll < 0) {
        g_scroll = 0;
    }
    if (g_scroll > max_scroll) {
        g_scroll = max_scroll;
    }

    base_y = CHAT_TOP + 10 - g_scroll;

    /* 先把消息画到离屏图层，再按聊天区裁剪贴回窗口 */
    SetWorkingImage(&g_chat_layer);
    setbkcolor(RGB(255, 255, 255));
    setbkmode(TRANSPARENT);
    cleardevice();

    settextstyle(19, 0, L"微软雅黑");

    for (const DisplayMessage& msg : g_display) {
        DrawMessageBubble(msg, base_y + y);
        y += msg.height + 14;
    }

    if (g_busy) {
        DrawThinkingBubble(base_y + y);
    }

    SetWorkingImage(NULL);
    putimage(CHAT_LEFT, CHAT_TOP, CHAT_RIGHT - CHAT_LEFT,
             CHAT_BOTTOM - CHAT_TOP, &g_chat_layer, CHAT_LEFT, CHAT_TOP);

    /* 输入栏 */
    setlinestyle(PS_SOLID, 1);
    setlinecolor(RGB(215, 225, 240));
    setfillcolor(RGB(250, 252, 255));
    fillroundrect(300, 600, 850, 650, 14, 14);

    settextstyle(18, 0, L"微软雅黑");
    settextcolor(RGB(150, 165, 185));
    outtextxy(322, 613,
              g_busy ? L"小蓝正在思考，请稍候..."
                     : L"点击这里或按 Enter 输入...");

    /* 发送按钮 */
    setlinecolor(g_busy ? RGB(200, 205, 215) : RGB(70, 150, 230));
    setfillcolor(g_busy ? RGB(200, 205, 215) : RGB(70, 150, 230));
    fillroundrect(870, 600, 960, 650, 14, 14);

    settextstyle(19, 0, L"微软雅黑");
    settextcolor(RGB(255, 255, 255));
    y = textwidth(L"发送");
    outtextxy(915 - y / 2, 614, L"发送");

    /* 底部提示 */
    settextstyle(15, 0, L"微软雅黑");
    settextcolor(RGB(150, 160, 175));
    outtextxy(300, 665, L"Enter 输入  ·  Esc 退出  ·  滚轮查看历史");
}

/* ============================================================
 * 五、对话逻辑
 * ============================================================ */

static void SendChatMessage(const std::wstring& text)
{
    std::string user_utf8;
    std::vector<ChatMessage> api_messages;
    LLMConfig cfg_copy;

    if (g_busy) {
        return;
    }

    user_utf8 = WideToUtf8(text);
    AddDisplayMessage(MSG_USER, user_utf8);
    g_auto_scroll = true;

    api_messages.push_back({ "system", g_config.system_prompt });
    for (const ChatMessage& msg : g_context) {
        api_messages.push_back(msg);
    }
    api_messages.push_back({ "user", user_utf8 });

    g_pending_user = user_utf8;
    g_reply.clear();
    g_error.clear();
    g_done = false;
    g_busy = true;

    if (g_worker.joinable()) {
        g_worker.join();
    }

    cfg_copy = g_config;
    g_worker = std::thread([cfg_copy, api_messages]() {
        std::string reply;
        std::string error;

        try {
            if (LLM_Request(cfg_copy, api_messages, reply, error)) {
                g_reply = reply;
            } else {
                g_error = error;
            }
        } catch (...) {
            g_error = "请求时发生异常";
        }

        g_done = true;
    });
}

static void OpenInputBox()
{
    wchar_t buffer[2048] = { 0 };

    if (g_busy) {
        return;
    }

    FlushBatchDraw();

    if (InputBox(buffer, 2048, L"想对小蓝说什么？", L"发送消息",
                 L"", 560, 220)) {
        std::wstring text = TrimWide(buffer);
        if (!text.empty()) {
            SendChatMessage(text);
        }
    }

    /* 清掉弹窗关闭后残留的鼠标/键盘消息 */
    flushmessage(EM_MOUSE | EM_KEY);
}

static void HandleWorkerDone()
{
    if (!g_busy || !g_done) {
        return;
    }

    if (g_worker.joinable()) {
        g_worker.join();
    }

    if (!g_error.empty()) {
        AddDisplayMessage(MSG_ERROR, "请求失败：" + g_error);
    } else {
        AddDisplayMessage(MSG_AI, g_reply);

        g_context.push_back({ "user", g_pending_user });
        g_context.push_back({ "assistant", g_reply });

        while ((int)g_context.size() > g_config.max_rounds * 2) {
            g_context.erase(g_context.begin());
        }
    }

    while (g_display.size() > 40) {
        g_display.erase(g_display.begin());
    }

    g_busy = false;
    g_done = false;
    g_auto_scroll = true;
}

/* ============================================================
 * 六、程序入口
 * ============================================================ */

int main()
{
    HWND console = GetConsoleWindow();
    std::string config_path;
    std::string error;
    bool running = true;

    if (console != NULL) {
        ShowWindow(console, SW_HIDE);
    }

    config_path = FindConfigPath();
    if (!LLM_LoadConfig(config_path, g_config, error)) {
        std::wstring wide_error = Utf8ToWide(error);
        MessageBoxW(NULL, wide_error.c_str(), L"配置错误",
                    MB_ICONERROR | MB_OK);
        return 1;
    }

    initgraph(WIN_W, WIN_H);
    if (GetHWnd() == NULL) {
        MessageBoxW(NULL, L"创建窗口失败", L"错误", MB_ICONERROR | MB_OK);
        return 1;
    }

    SetWindowTextW(GetHWnd(), L"AI 桌面精灵 · 小蓝聊天");
    setbkmode(TRANSPARENT);

    g_chat_layer.Resize(CHAT_RIGHT + 2, CHAT_BOTTOM + 2);

    ShowWindow(GetHWnd(), SW_RESTORE);
    SetForegroundWindow(GetHWnd());

    AddDisplayMessage(MSG_AI,
                      "你好，我是小蓝。点击下方输入框，或按 Enter 开始聊天吧。");

    if (g_config.mock) {
        AddDisplayMessage(MSG_AI,
                          "当前是本地模拟模式。打开 config.json 填入 API Key，"
                          "重启后就能连接真实大模型。");
    }

    BeginBatchDraw();

    while (running) {
        ExMessage msg;

        if (!IsWindow(GetHWnd())) {
            break;
        }

        while (peekmessage(&msg, EM_MOUSE | EM_KEY | EM_WINDOW)) {
            if (msg.message == WM_CLOSE) {
                running = false;
                break;
            }

            if (msg.message == WM_LBUTTONDOWN) {
                bool in_input = (msg.x >= 300 && msg.x <= 850 &&
                                 msg.y >= 600 && msg.y <= 650);
                bool in_send = (msg.x >= 870 && msg.x <= 960 &&
                                msg.y >= 600 && msg.y <= 650);

                if (in_input || in_send) {
                    OpenInputBox();
                }
            } else if (msg.message == WM_MOUSEWHEEL) {
                if (msg.wheel > 0) {
                    g_scroll -= 60;
                } else if (msg.wheel < 0) {
                    g_scroll += 60;
                }
                g_auto_scroll = false;
            } else if (msg.message == WM_KEYDOWN) {
                if (msg.vkcode == VK_RETURN) {
                    OpenInputBox();
                } else if (msg.vkcode == VK_ESCAPE) {
                    running = false;
                    break;
                }
            }
        }

        HandleWorkerDone();
        DrawFrame();
        FlushBatchDraw();

        Sleep(30);
    }

    if (g_worker.joinable()) {
        g_worker.join();
    }

    closegraph();
    return 0;
}
