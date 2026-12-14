#pragma once
#include "actions/registry.h"

/* 本地命令先于大模型识别，返回值由调用方 free。NULL 表示普通对话。 */
wchar_t *Engine_Local(const wchar_t *input, BOOL direct_apps);
cJSON *Engine_Tools(void);
char *Engine_ModelCall(const char *name, const char *arguments);
