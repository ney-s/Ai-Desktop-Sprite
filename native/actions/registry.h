#ifndef ACTIONS_REGISTRY_H
#define ACTIONS_REGISTRY_H

#include <windows.h>
#include "third_party/cJSON.h"

/* 风险分级（文档 4.6 / 6） */
typedef enum {
    RISK_L0 = 0,   /* 只读 */
    RISK_L1 = 1,   /* 普通写入 */
    RISK_L2 = 2    /* 高风险 */
} RiskLevel;

/* 工具定义（文档 6 的 ActionDef；order 为文档 4.3 排序所需） */
typedef struct {
    const char *name;            /* 工具名，与模型 Schema 一致 */
    const char *description;     /* 描述 */
    RiskLevel   risk;            /* 风险等级 */
    const char *schema_json;     /* 参数 Schema 字符串 */
    int (*handler)(const cJSON *args, char **out_msg);
    int order;                   /* 执行优先级，越小越先执行 */
} ActionDef;

/* 注册与查询：启动时校验 schema_json，非法项跳过并写日志（文档 4.4） */
BOOL Action_Register(const ActionDef *def);
const ActionDef *Action_Find(const char *name);

/* 分发：参数校验 → 黑名单 → 风险确认 → 执行 */
int Action_Dispatch(const char *name, const cJSON *args, char **out_msg);

/* 初始化：汇总 actions/system 与 actions/file 并排序 */
void Action_InitDefaults(void);
const ActionDef *const *Action_GetAll(int *count);

#endif