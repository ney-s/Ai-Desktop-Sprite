#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "actions/registry.h"
#include "engine.h"
#include "third_party/cJSON.h"

static const char *CallName(const cJSON *call)
{
    cJSON *function = cJSON_GetObjectItemCaseSensitive(call, "function");
    return function ? cJSON_GetStringValue(
        cJSON_GetObjectItemCaseSensitive(function, "name")) : NULL;
}

static const char *CallArguments(const cJSON *call)
{
    cJSON *function = cJSON_GetObjectItemCaseSensitive(call, "function");
    return function ? cJSON_GetStringValue(
        cJSON_GetObjectItemCaseSensitive(function, "arguments")) : NULL;
}

/* 按工具定义中的 order 排序（文档 4.3） */
static int CompareCalls(const void *left, const void *right)
{
    const cJSON *a = *(const cJSON *const *)left;
    const cJSON *b = *(const cJSON *const *)right;
    const ActionDef *da = Action_Find(CallName(a));
    const ActionDef *db = Action_Find(CallName(b));
    int oa = da ? da->order : 999;
    int ob = db ? db->order : 999;
    return oa - ob;
}

/* “说一句话打开软件”：本地替身把自然语言映射为 tool_calls。
   第 4-6 天接入真实模型后，用模型返回的 tool_calls 替换本函数。 */
cJSON *Engine_MockToolCalls(const char *user_text)
{
    const char *app = NULL;
    cJSON *calls;
    cJSON *call;
    cJSON *function;
    char arguments[128];

    if (!user_text) {
        return NULL;
    }

    if (strstr(user_text, "记事本")) {
        app = "记事本";
    } else if (strstr(user_text, "计算器")) {
        app = "计算器";
    } else if (strstr(user_text, "画图")) {
        app = "画图";
    } else if (strstr(user_text, "资源管理器")) {
        app = "资源管理器";
    }

    if (!app || !(strstr(user_text, "打开") || strstr(user_text, "启动") ||
                  strstr(user_text, "运行"))) {
        return NULL;
    }

    calls = cJSON_CreateArray();
    call = cJSON_CreateObject();
    function = cJSON_CreateObject();
    if (!calls || !call || !function) {
        cJSON_Delete(calls);
        cJSON_Delete(call);
        cJSON_Delete(function);
        return NULL;
    }

    cJSON_AddStringToObject(call, "id", "call_mock_1");
    cJSON_AddStringToObject(call, "type", "function");
    cJSON_AddStringToObject(function, "name", "open_app");
    snprintf(arguments, sizeof(arguments), "{\"app\":\"%s\"}", app);
    cJSON_AddStringToObject(function, "arguments", arguments);
    cJSON_AddItemToObject(call, "function", function);
    cJSON_AddItemToArray(calls, call);
    return calls;
}

/* 排序后逐个分发，返回 role=tool 消息数组（文档 4.3 / 5.5） */
cJSON *Engine_RunToolCalls(const cJSON *tool_calls)
{
    cJSON *messages = cJSON_CreateArray();
    int count = cJSON_GetArraySize(tool_calls);
    const cJSON **items;
    int i;

    if (!messages || count <= 0) {
        return messages;
    }

    items = (const cJSON **)malloc((size_t)count * sizeof(*items));
    if (!items) {
        return messages;
    }
    for (i = 0; i < count; ++i) {
        items[i] = cJSON_GetArrayItem(tool_calls, i);
    }
    qsort((void *)items, (size_t)count, sizeof(items[0]), CompareCalls);

    for (i = 0; i < count; ++i) {
        const char *name = CallName(items[i]);
        const char *id = cJSON_GetStringValue(
            cJSON_GetObjectItemCaseSensitive(items[i], "id"));
        const char *arguments = CallArguments(items[i]);
        cJSON *args = arguments ? cJSON_Parse(arguments) : cJSON_CreateObject();
        cJSON *message;
        char *output = NULL;

        if (!name) {
            cJSON_Delete(args);
            continue;
        }
        if (!args) {
            args = cJSON_CreateObject();
        }

        Action_Dispatch(name, args, &output);

        message = cJSON_CreateObject();
        if (message) {
            cJSON_AddStringToObject(message, "role", "tool");
            cJSON_AddStringToObject(message, "name", name);
            cJSON_AddStringToObject(message, "tool_call_id", id ? id : "");
            cJSON_AddStringToObject(message, "content", output ? output : "{}");
            cJSON_AddItemToArray(messages, message);
        }

        free(output);
        cJSON_Delete(args);
    }

    free(items);
    return messages;
}