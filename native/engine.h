#ifndef ENGINE_H
#define ENGINE_H

#include "third_party/cJSON.h"

/* 本地替身：把自然语言映射为 tool_calls（第 4-6 天接入真实模型后替换） */
cJSON *Engine_MockToolCalls(const char *user_text);

/* 按 order 排序后逐个分发，返回 role=tool 消息数组 */
cJSON *Engine_RunToolCalls(const cJSON *tool_calls);

#endif