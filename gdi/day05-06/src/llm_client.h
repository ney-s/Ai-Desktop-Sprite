/* ============================================================
 * AI 桌面精灵 —— 第 5~6 天：大模型对话模块（纯 C 接口）
 * ------------------------------------------------------------
 * 职责：
 *   1. 读取 config.json
 *   2. 用 cJSON 组装 OpenAI 兼容的 chat/completions 请求
 *   3. 用 WinHTTP 发送 HTTPS 请求
 *   4. 用 cJSON 解析回复
 *
 * 全部为 C 语言实现，消息内容使用 UTF-8 编码，可以直接被 C 程序调用。
 * ============================================================ */

#ifndef LLM_CLIENT_H
#define LLM_CLIENT_H

#include <stddef.h>
#include <wchar.h>

#define LLM_URL_MAX      512
#define LLM_KEY_MAX      256
#define LLM_MODEL_MAX    128
#define LLM_PROMPT_MAX   1024
#define LLM_ROLE_MAX     16
#define LLM_CONTENT_MAX  8192
#define LLM_REPLY_MAX    16384
#define LLM_ERR_MAX      512

/* 大模型配置，对应 config.json */
typedef struct {
    char api_url[LLM_URL_MAX];
    char api_key[LLM_KEY_MAX];
    char model[LLM_MODEL_MAX];
    char system_prompt[LLM_PROMPT_MAX];
    int  max_rounds;      /* 最多保留多少轮上下文 */
    int  mock;            /* 非 0 时使用本地模拟回复，不联网 */
} LLMConfig;

/* 一条对话消息，内容为 UTF-8 文本 */
typedef struct {
    char role[LLM_ROLE_MAX];
    char content[LLM_CONTENT_MAX];
} ChatMessage;

/*
 * 读取配置文件，path 为宽字符路径（支持中文目录）。
 * 成功返回 1；失败返回 0，err 里是中文错误说明。
 */
int LLM_LoadConfig(const wchar_t* path, LLMConfig* cfg, char* err, size_t err_size);

/*
 * 发送一次对话请求。
 * messages 是完整消息数组（包含 system、历史消息和本次 user 消息）。
 * 成功返回 1，reply 为模型回复；失败返回 0，err 为错误说明。
 */
int LLM_Request(const LLMConfig* cfg, const ChatMessage* messages, int count,
                char* reply, size_t reply_size, char* err, size_t err_size);

/* 判断 API Key 是否仍是占位符（是则视为未配置） */
int LLM_IsPlaceholderKey(const char* key);

#endif /* LLM_CLIENT_H */
