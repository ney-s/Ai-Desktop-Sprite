#ifndef ACTIONS_SYSTEM_H
#define ACTIONS_SYSTEM_H

#include "actions/registry.h"

/* 返回系统工具静态数组（文档 4.4：工具以静态数组形式定义） */
const ActionDef *System_GetActions(int *count);

/* 打开应用（文档 7.1 actions/system 接口） */
BOOL System_IsAllowed(const char *name);
int Act_OpenApp(const cJSON *args, char **out_msg);
BOOL System_CheckDrive(const cJSON *args, char **out_msg);

#endif
