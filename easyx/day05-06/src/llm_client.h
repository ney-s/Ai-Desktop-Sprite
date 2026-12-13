﻿/* ============================================================
 * AI 桌面精灵 —— 第 5~6 天：大模型对话模块
 * ------------------------------------------------------------
 * 对应文档：1.3.4 第 5~6 天「用 cJSON 封装请求与响应，接入对话」
 *           5.3 HTTPS 请求与大模型接入
 *           4.2 自然语言对话
 *
 * 职责：
 *   1. 读取 config.json
 *   2. 用 cJSON 组装 OpenAI 兼容的 chat/completions 请求
 *   3. 用 WinHTTP 发送 HTTPS 请求
 *   4. 用 cJSON 解析回复
 *
 * 后续第 7~8 天做工具调用时，只需要在 messages 里加入工具定义，
 * 并解析 choices[0].message.tool_calls 即可。
 * ============================================================ */

#pragma once

#include <string>
#include <vector>

/* 大模型配置，对应 config.json */
struct LLMConfig {
    std::string api_url;        /* 完整接口地址，例如 https://api.deepseek.com/v1/chat/completions */
    std::string api_key;        /* API Key，不写进源码 */
    std::string model;          /* 模型名，例如 deepseek-chat */
    std::string system_prompt;  /* 系统提示词 */
    int         max_rounds;     /* 最多保留多少轮上下文 */
    bool        mock;           /* true 时使用本地模拟回复，不联网 */
};

/* 一条对话消息 */
struct ChatMessage {
    std::string role;           /* system / user / assistant */
    std::string content;        /* UTF-8 文本 */
};

/*
 * 读取配置文件。
 * path 可以是相对路径或绝对路径。
 * 成功返回 true；失败返回 false，err 里是中文错误说明。
 */
bool LLM_LoadConfig(const std::string& path, LLMConfig& cfg, std::string& err);

/*
 * 发送一次对话请求。
 * messages 是完整消息数组（包含 system、历史消息和本次 user 消息）。
 * 成功时 reply 为模型回复，失败时 err 为错误说明。
 */
bool LLM_Request(const LLMConfig& cfg,
                 const std::vector<ChatMessage>& messages,
                 std::string& reply,
                 std::string& err);
