#ifndef ACTIONS_INPUT_H
#define ACTIONS_INPUT_H

#include <windows.h>
#include "actions/registry.h"

/* 返回鼠标键盘与窗口工具静态数组（文档 4.4 / 5.6） */
const ActionDef *Input_GetActions(int *count);

/* 三个处理函数（文档 7.1 actions/input） */
int Act_ActivateWindow(const cJSON *args, char **out_msg);
int Act_MouseClick(const cJSON *args, char **out_msg);
int Act_TypeText(const cJSON *args, char **out_msg);

/* 按标题模糊匹配查找可见窗口，供联调演示计算点击坐标 */
HWND Input_FindWindowUtf8(const char *title_utf8);

#endif
