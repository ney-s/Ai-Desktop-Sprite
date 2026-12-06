#ifndef CORE_SECURITY_H
#define CORE_SECURITY_H

#include <windows.h>
#include "actions/registry.h"

/* 风险判定：仅 L2 需要用户确认（文档 4.6） */
BOOL Sec_CheckRisk(RiskLevel risk);

/* 确认策略：交互（默认）/ 已确认跳过 / 只标记待确认（供 --call 桥接） */
typedef enum {
    SEC_CONFIRM_INTERACTIVE = 0,
    SEC_CONFIRM_SKIP = 1,
    SEC_CONFIRM_REQUIRE = 2
} SecConfirmMode;

void Sec_SetConfirmMode(SecConfirmMode mode);
SecConfirmMode Sec_GetConfirmMode(void);
BOOL Sec_ConfirmWasRequired(void);

/* 原生确认框：展示工具名与完整参数，默认按钮为“否” */
BOOL Sec_Confirm(const char *tool_name, const cJSON *args);

/* 黑名单命令：命中后无论是否确认都直接拒绝（文档 4.6） */
BOOL Sec_IsBlacklisted(const char *command);

#endif