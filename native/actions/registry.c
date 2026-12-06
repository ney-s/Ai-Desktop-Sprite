#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "actions/registry.h"
#include "actions/file.h"
#include "actions/input.h"
#include "actions/system.h"
#include "core/log.h"
#include "core/security.h"
#include "third_party/cJSON.h"

#define MAX_ACTIONS 32

static const ActionDef *g_actions[MAX_ACTIONS];
static int g_count = 0;

static char *ResultJson(BOOL ok, const char *flag, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    char *text;

    if (!root) {
        return NULL;
    }

    cJSON_AddBoolToObject(root, "ok", ok ? 1 : 0);
    if (flag) {
        cJSON_AddBoolToObject(root, flag, 1);
    }
    cJSON_AddStringToObject(root, "result", message ? message : "");

    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return text;
}

static void Reject(const ActionDef *def, const char *reason)
{
    Log_Write("WARN", "跳过非法工具 %s：%s",
              (def && def->name) ? def->name : "(null)", reason);
}

const ActionDef *Action_Find(const char *name)
{
    int i;

    if (!name) {
        return NULL;
    }
    for (i = 0; i < g_count; ++i) {
        if (strcmp(g_actions[i]->name, name) == 0) {
            return g_actions[i];
        }
    }
    return NULL;
}

static BOOL IsValidType(const char *type)
{
    static const char *types[] = {
        "string", "number", "integer", "boolean", "object", "array"
    };
    size_t i;

    if (!type) {
        return FALSE;
    }
    for (i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        if (strcmp(type, types[i]) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/* 校验文档 7.3 的 JSON Schema draft-07 子集：
   type=object；每个属性带合法 type；required 为字符串数组且字段存在。 */
static BOOL ValidateSchema(const char *schema_json)
{
    cJSON *schema;
    cJSON *type;
    cJSON *properties;
    cJSON *required;
    cJSON *item = NULL;
    BOOL ok = FALSE;

    schema = cJSON_Parse(schema_json);
    if (!schema) {
        return FALSE;
    }

    type = cJSON_GetObjectItemCaseSensitive(schema, "type");
    properties = cJSON_GetObjectItemCaseSensitive(schema, "properties");

    if (!cJSON_IsString(type) ||
        strcmp(cJSON_GetStringValue(type), "object") != 0 ||
        !cJSON_IsObject(properties)) {
        goto done;
    }

    cJSON_ArrayForEach(item, properties) {
        cJSON *property_type;

        if (!cJSON_IsObject(item)) {
            goto done;
        }
        property_type = cJSON_GetObjectItemCaseSensitive(item, "type");
        if (!cJSON_IsString(property_type) ||
            !IsValidType(cJSON_GetStringValue(property_type))) {
            goto done;
        }
    }

    required = cJSON_GetObjectItemCaseSensitive(schema, "required");
    if (required) {
        if (!cJSON_IsArray(required)) {
            goto done;
        }
        cJSON_ArrayForEach(item, required) {
            if (!cJSON_IsString(item) ||
                !cJSON_GetObjectItemCaseSensitive(properties,
                                                  cJSON_GetStringValue(item))) {
                goto done;
            }
        }
    }

    ok = TRUE;

done:
    cJSON_Delete(schema);
    return ok;
}

/* 启动时校验 schema_json，非法项跳过并写日志（文档 4.4 / 6） */
BOOL Action_Register(const ActionDef *def)
{
    if (g_count >= MAX_ACTIONS) {
        Reject(def, "注册表已满");
        return FALSE;
    }
    if (!def || !def->name || !def->name[0] || !def->handler) {
        Reject(def, "缺少 name 或 handler");
        return FALSE;
    }
    if (def->order < 0) {
        Reject(def, "order 非法");
        return FALSE;
    }
    if ((int)def->risk < (int)RISK_L0 || (int)def->risk > (int)RISK_L2) {
        Reject(def, "risk 非法");
        return FALSE;
    }
    if (!ValidateSchema(def->schema_json)) {
        Reject(def, "schema_json 不符合 draft-07 子集");
        return FALSE;
    }
    if (Action_Find(def->name)) {
        Reject(def, "工具名重复");
        return FALSE;
    }

    g_actions[g_count++] = def;
    return TRUE;
}

static int CompareOrder(const void *left, const void *right)
{
    const ActionDef *a = *(const ActionDef *const *)left;
    const ActionDef *b = *(const ActionDef *const *)right;
    return a->order - b->order;
}

void Action_InitDefaults(void)
{
    const ActionDef *actions;
    int count = 0;
    int i;

    actions = System_GetActions(&count);
    for (i = 0; i < count; ++i) {
        Action_Register(&actions[i]);
    }

    actions = Input_GetActions(&count);
    for (i = 0; i < count; ++i) {
        Action_Register(&actions[i]);
    }

    actions = File_GetActions(&count);
    for (i = 0; i < count; ++i) {
        Action_Register(&actions[i]);
    }

    qsort((void *)g_actions, (size_t)g_count, sizeof(g_actions[0]), CompareOrder);
}

const ActionDef *const *Action_GetAll(int *count)
{
    if (count) {
        *count = g_count;
    }
    return g_actions;
}

static BOOL TypeMatches(const char *expected, const cJSON *value)
{
    if (!expected) {
        return TRUE;
    }
    if (strcmp(expected, "string") == 0) {
        return cJSON_IsString(value);
    }
    if (strcmp(expected, "number") == 0 || strcmp(expected, "integer") == 0) {
        return cJSON_IsNumber(value);
    }
    if (strcmp(expected, "boolean") == 0) {
        return cJSON_IsBool(value);
    }
    if (strcmp(expected, "object") == 0) {
        return cJSON_IsObject(value);
    }
    if (strcmp(expected, "array") == 0) {
        return cJSON_IsArray(value);
    }
    return TRUE;
}

/* 参数校验：必填字段 + 基础类型（文档 4.4 步骤 1） */
static BOOL ValidateArgs(const ActionDef *def, const cJSON *args, char **out_msg)
{
    cJSON *schema;
    cJSON *required;
    cJSON *properties;
    int count;
    int i;
    char message[256];

    schema = cJSON_Parse(def->schema_json);
    if (!schema) {
        *out_msg = ResultJson(FALSE, NULL, "Schema 解析失败");
        return FALSE;
    }

    required = cJSON_GetObjectItemCaseSensitive(schema, "required");
    properties = cJSON_GetObjectItemCaseSensitive(schema, "properties");
    count = cJSON_GetArraySize(required);

    for (i = 0; i < count; ++i) {
        cJSON *required_item = cJSON_GetArrayItem(required, i);
        const char *name = cJSON_GetStringValue(required_item);
        const cJSON *value;
        cJSON *property;
        const char *expected;

        if (!name) {
            continue;
        }

        value = args ? cJSON_GetObjectItemCaseSensitive(args, name) : NULL;
        if (!value) {
            snprintf(message, sizeof(message), "缺少必填参数：%s", name);
            *out_msg = ResultJson(FALSE, NULL, message);
            cJSON_Delete(schema);
            return FALSE;
        }

        property = properties ? cJSON_GetObjectItemCaseSensitive(properties, name) : NULL;
        expected = property ?
            cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(property, "type")) : NULL;
        if (!TypeMatches(expected, value)) {
            snprintf(message, sizeof(message), "参数类型错误：%s 应为 %s", name, expected);
            *out_msg = ResultJson(FALSE, NULL, message);
            cJSON_Delete(schema);
            return FALSE;
        }
    }

    cJSON_Delete(schema);
    return TRUE;
}

static void LogCall(const ActionDef *def, const cJSON *args)
{
    char *text = args ? cJSON_PrintUnformatted(args) : NULL;

    Log_Write("INFO", "调用 name=%s risk=L%d args=%.300s",
              def->name, (int)def->risk, text ? text : "{}");
    if (text) {
        cJSON_free(text);
    }
}

/* 分发：参数校验 → 黑名单 → 风险确认 → 执行（文档 4.4） */
int Action_Dispatch(const char *name, const cJSON *args, char **out_msg)
{
    const ActionDef *def;
    int result;

    if (!out_msg) {
        return -1;
    }
    *out_msg = NULL;

    def = Action_Find(name);
    if (!def) {
        Log_Write("WARN", "未知工具：%s", name ? name : "(null)");
        *out_msg = ResultJson(FALSE, NULL, "未知工具");
        return -1;
    }

    if (args && !cJSON_IsObject(args)) {
        Log_Write("WARN", "参数不是 JSON 对象：%s", def->name);
        *out_msg = ResultJson(FALSE, NULL, "工具参数必须是 JSON 对象");
        return -2;
    }

    if (!ValidateArgs(def, args, out_msg)) {
        Log_Write("WARN", "参数校验失败：%s %s", def->name, *out_msg ? *out_msg : "");
        return -2;
    }

    LogCall(def, args);

    /* 路径类工具先做沙箱校验，非法路径不进入确认流程（文档 4.4 步骤 1-2） */
    if (strcmp(def->name, "delete_file") == 0 &&
        !File_IsPathAllowed(args, out_msg)) {
        Log_Write("WARN", "路径校验失败：%s %s", def->name,
                  *out_msg ? *out_msg : "");
        return -2;
    }

    /* 黑名单命中直接拒绝，不进入确认流程（文档 4.6） */
    if (strcmp(def->name, "run_command") == 0 && args) {
        const char *command = cJSON_GetStringValue(
            cJSON_GetObjectItemCaseSensitive(args, "command"));
        if (command && Sec_IsBlacklisted(command)) {
            Log_Write("WARN", "安全拦截：%s 命中黑名单", def->name);
            *out_msg = ResultJson(FALSE, "blocked", "命令命中黑名单，已拒绝执行。");
            return -4;
        }
    }

    /* 仅 L2 弹确认框（文档 4.6 / 4.4） */
    if (Sec_CheckRisk(def->risk)) {
        if (!Sec_Confirm(def->name, args)) {
            if (Sec_GetConfirmMode() == SEC_CONFIRM_INTERACTIVE) {
                Log_Write("WARN", "用户拒绝：%s", def->name);
            }
            *out_msg = ResultJson(FALSE, "denied", "用户拒绝了该高风险操作。");
            return -3;
        }
        Log_Write("INFO", "用户确认：%s", def->name);
    }

    result = def->handler(args, out_msg);
    if (!*out_msg) {
        *out_msg = ResultJson(result == 0, NULL, result == 0 ? "执行完成" : "执行失败");
    }

    Log_Write(result == 0 ? "INFO" : "WARN", "结果 name=%s rc=%d msg=%.300s",
              def->name, result, *out_msg ? *out_msg : "");
    return result;
}