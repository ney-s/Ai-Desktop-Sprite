#ifndef ACTIONS_FILE_H
#define ACTIONS_FILE_H

#include "actions/registry.h"

/* 返回文件类工具静态数组（文档 4.4） */
const ActionDef *File_GetActions(int *count);

/* 删除沙箱目录内的单个文件（文档 5.7 / 4.6，L2 高风险） */
int Act_DeleteFile(const cJSON *args, char **out_msg);

/* 确认框前的路径校验：非法路径直接拒绝，不弹框（文档 4.4 步骤 1-2） */
BOOL File_IsPathAllowed(const cJSON *args, char **out_msg);

/* 获取并确保沙箱目录存在，返回 UTF-8 路径；供演示与调试使用 */
BOOL File_GetSandboxDir(char *utf8_out, int cap);

#endif
