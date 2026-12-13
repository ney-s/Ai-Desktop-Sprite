﻿/* ============================================================
 * AI 桌面精灵 —— 第 5~6 天：文字问答闭环（控制台版）
 * ------------------------------------------------------------
 * 对应文档：1.3.4 第 5~6 天
 *           「用 cJSON 封装请求与响应，接入对话」
 *
 * 本程序先不依赖精灵窗口，方便单独验证大模型链路：
 *   输入问题 -> 组装 JSON -> WinHTTP 发请求 -> cJSON 解析 -> 打印回复
 *
 * 运行前把 config.json 里的 api_key 换成自己的 Key。
 * 没填 Key 也能运行，会自动进入本地模拟模式。
 *
 * 后续第 7~8 天把这个 LLM_Request 接到精灵的输入框和气泡里即可。
 * ============================================================ */

#define _CRT_SECURE_NO_WARNINGS

/* 让源码里的中文字符串按 UTF-8 编码，配合 SetConsoleOutputCP(CP_UTF8) 使用 */
#pragma execution_character_set("utf-8")

#include <windows.h>

#include <iostream>
#include <string>
#include <vector>

#include "llm_client.h"

/* 判断文件是否存在 */
static bool FileExists(const std::string& path)
{
    DWORD attr = GetFileAttributesA(path.c_str());

    return attr != INVALID_FILE_ATTRIBUTES &&
           (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

/* 获取 exe 所在目录 */
static std::string GetExeDir()
{
    char buffer[MAX_PATH] = { 0 };
    std::string path;
    size_t pos;

    GetModuleFileNameA(NULL, buffer, MAX_PATH);
    path = buffer;

    pos = path.find_last_of("\\/");
    if (pos != std::string::npos) {
        path.erase(pos);
    }
    return path;
}

/* 依次在当前目录、exe 目录、exe 上一级目录找 config.json */
static std::string FindConfigPath()
{
    std::string exe_dir;
    std::string candidate;
    size_t pos;

    if (FileExists("config.json")) {
        return "config.json";
    }

    exe_dir = GetExeDir();

    candidate = exe_dir + "\\config.json";
    if (FileExists(candidate)) {
        return candidate;
    }

    pos = exe_dir.find_last_of("\\/");
    if (pos != std::string::npos) {
        candidate = exe_dir.substr(0, pos) + "\\config.json";
        if (FileExists(candidate)) {
            return candidate;
        }
    }

    return "config.json";
}

int main()
{
    LLMConfig config;
    std::string error;
    std::string config_path;
    std::vector<ChatMessage> history;
    std::string line;

    /* 让控制台按 UTF-8 收发中文 */
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    SetConsoleTitleW(L"AI 桌面精灵 - 第5~6天 文字问答");

    std::cout << "========================================\n";
    std::cout << "  AI 桌面精灵 · 第 5~6 天：文字问答闭环\n";
    std::cout << "========================================\n\n";

    config_path = FindConfigPath();
    if (!LLM_LoadConfig(config_path, config, error)) {
        std::cout << "[配置错误] " << error << "\n";
        std::cout << "请确认 config.json 和程序在同一个目录。\n";
        std::cout << "\n按回车键退出..." << std::flush;
        std::cin.get();
        return 1;
    }

    std::cout << "配置文件：" << config_path << "\n";
    std::cout << "模型名称：" << config.model << "\n";

    if (config.mock) {
        std::cout << "[提示] 当前是本地模拟模式，不会联网。\n";
        std::cout << "       打开 config.json，把 api_key 改成你自己的 Key，\n";
        std::cout << "       再把 mock 改成 false，即可连接真实大模型。\n";
    } else {
        std::cout << "接口地址：" << config.api_url << "\n";
        std::cout << "上下文轮数：" << config.max_rounds << "\n";
    }

    std::cout << "\n命令：exit / quit 退出    /clear 清空上下文\n";
    std::cout << "----------------------------------------\n\n";

    while (true) {
        std::cout << "你> " << std::flush;

        if (!std::getline(std::cin, line)) {
            break;
        }

        /* 去掉 Windows 换行残留的 \r */
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        if (line.empty()) {
            continue;
        }

        if (line == "exit" || line == "quit") {
            break;
        }

        if (line == "/clear") {
            history.clear();
            std::cout << "[已清空上下文]\n\n";
            continue;
        }

        /* 组装完整消息：system + 历史 + 本次用户输入 */
        std::vector<ChatMessage> messages;
        messages.push_back({ "system", config.system_prompt });
        for (const ChatMessage& msg : history) {
            messages.push_back(msg);
        }
        messages.push_back({ "user", line });

        std::string reply;

        std::cout << "小蓝> " << std::flush;
        if (!LLM_Request(config, messages, reply, error)) {
            std::cout << "\n[请求失败] " << error << "\n\n";
            continue;
        }

        std::cout << reply << "\n\n";

        /* 请求成功后才写入上下文，失败的一轮不污染历史 */
        history.push_back({ "user", line });
        history.push_back({ "assistant", reply });

        /* 只保留最近 max_rounds 轮（一轮 = user + assistant） */
        while ((int)history.size() > config.max_rounds * 2) {
            history.erase(history.begin());
            if (!history.empty()) {
                history.erase(history.begin());
            }
        }
    }

    std::cout << "\n再见。\n";
    return 0;
}
