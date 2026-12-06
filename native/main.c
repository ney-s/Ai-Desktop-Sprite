#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <shellapi.h>

#include "actions/file.h"
#include "actions/input.h"
#include "actions/registry.h"
#include "core/log.h"
#include "core/security.h"
#include "engine.h"
#include "third_party/cJSON.h"

static int ShowDispatchArgs(const char *tool, cJSON *args)
{
    char *out = NULL;
    int code = Action_Dispatch(tool, args, &out);

    printf("  [%s] rc=%d %s\n", tool, code, out ? out : "(null)");
    free(out);
    cJSON_Delete(args);
    return code;
}

static void ShowDispatch(const char *tool, const char *args_json)
{
    cJSON *args = args_json ? cJSON_Parse(args_json) : NULL;

    if (args_json && !args) {
        printf("  [%s] 参数 JSON 解析失败\n", tool);
        return;
    }
    ShowDispatchArgs(tool, args);
}

static char *WideToUtf8(const wchar_t *wide)
{
    int need;
    char *buffer;

    if (!wide) {
        return NULL;
    }
    need = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    if (need <= 0) {
        return NULL;
    }

    buffer = (char *)malloc((size_t)need);
    if (!buffer) {
        return NULL;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, buffer, need, NULL, NULL) <= 0) {
        free(buffer);
        return NULL;
    }
    return buffer;
}

static wchar_t *Utf8ToWideAlloc(const char *text)
{
    int need;
    wchar_t *wide;

    if (!text) {
        return NULL;
    }
    need = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (need <= 0) {
        return NULL;
    }

    wide = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
    if (!wide) {
        return NULL;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, need) <= 0) {
        free(wide);
        return NULL;
    }
    return wide;
}

/* “说一句话打开软件”：本地替身生成 tool_calls → 执行引擎 → tool 消息 */
static int RunSay(void)
{
    int wargc = 0;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    char *text;
    cJSON *calls;
    cJSON *messages;
    char *printed;
    int i;
    int ok_count = 0;

    if (!wargv || wargc < 3) {
        printf("用法：spirit_day12.exe --say \"打开记事本\"\n");
        if (wargv) {
            LocalFree(wargv);
        }
        return 1;
    }

    text = WideToUtf8(wargv[2]);
    LocalFree(wargv);
    if (!text) {
        return 1;
    }

    calls = Engine_MockToolCalls(text);
    if (!calls) {
        printf("精灵：没有识别到工具调用（本地替身支持 打开记事本/计算器/画图/资源管理器）。\n");
        free(text);
        return 0;
    }

    printf("用户：%s\n", text);
    printed = cJSON_PrintUnformatted(calls);
    printf("模型 tool_calls：%s\n", printed ? printed : "(null)");
    free(printed);

    messages = Engine_RunToolCalls(calls);
    for (i = 0; i < cJSON_GetArraySize(messages); ++i) {
        cJSON *message = cJSON_GetArrayItem(messages, i);
        cJSON *content = cJSON_GetObjectItemCaseSensitive(message, "content");
        cJSON *parsed = cJSON_IsString(content) ? cJSON_Parse(content->valuestring) : NULL;
        cJSON *ok = parsed ? cJSON_GetObjectItemCaseSensitive(parsed, "ok") : NULL;
        if (ok && (ok->type & cJSON_True)) {
            ok_count++;
        }
        cJSON_Delete(parsed);
    }

    printed = cJSON_PrintUnformatted(messages);
    printf("tool 消息：%s\n", printed ? printed : "(null)");
    free(printed);
    printf("精灵：%d 个工具执行成功。\n", ok_count);

    cJSON_Delete(messages);
    cJSON_Delete(calls);
    free(text);
    return 0;
}

/* 供 Web 桥接：输出一行 JSON */
static void PrintJsonLine(cJSON *value)
{
    char *text = value ? cJSON_PrintUnformatted(value) : NULL;

    printf("%s\n", text ? text : "{}");
    if (text) {
        cJSON_free(text);
    }
}

/* 供 Web 桥接：输出工具清单（名称、风险、order、参数 Schema） */
static int RunListTools(void)
{
    cJSON *tools = cJSON_CreateArray();
    const ActionDef *const *actions;
    int count = 0;
    int i;

    if (!tools) {
        printf("[]\n");
        return 1;
    }

    actions = Action_GetAll(&count);
    for (i = 0; i < count; ++i) {
        cJSON *item = cJSON_CreateObject();
        cJSON *parameters;

        if (!item) {
            continue;
        }
        cJSON_AddStringToObject(item, "name", actions[i]->name);
        cJSON_AddStringToObject(item, "description", actions[i]->description);
        cJSON_AddNumberToObject(item, "risk", (double)actions[i]->risk);
        cJSON_AddNumberToObject(item, "order", actions[i]->order);

        parameters = cJSON_Parse(actions[i]->schema_json);
        if (!parameters) {
            parameters = cJSON_CreateObject();
        }
        cJSON_AddItemToObject(item, "parameters", parameters);
        cJSON_AddItemToArray(tools, item);
    }

    PrintJsonLine(tools);
    cJSON_Delete(tools);
    return 0;
}

/* 供 Web 桥接：执行单个工具并输出一行 JSON。
   L2 工具未带 --yes 时只返回 need_confirm，由页面确认后再带 --yes 调用。 */
static int RunCall(void)
{
    int wargc = 0;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    char *tool = NULL;
    char *args_json = NULL;
    cJSON *args = NULL;
    cJSON *copy = NULL;
    char *out = NULL;
    BOOL confirmed = FALSE;
    int rc;

    if (!wargv || wargc < 4) {
        printf("{\"ok\":false,\"result\":\"用法：--call <tool> <args-json> [--yes]\"}\n");
        if (wargv) {
            LocalFree(wargv);
        }
        return 2;
    }
    if (wargc > 4 && wcscmp(wargv[4], L"--yes") == 0) {
        confirmed = TRUE;
    }

    tool = WideToUtf8(wargv[2]);
    args_json = WideToUtf8(wargv[3]);
    LocalFree(wargv);

    if (!tool || !args_json) {
        printf("{\"ok\":false,\"result\":\"参数转码失败\"}\n");
        free(tool);
        free(args_json);
        return 2;
    }

    args = cJSON_Parse(args_json);
    if (!args) {
        printf("{\"ok\":false,\"result\":\"参数 JSON 解析失败\"}\n");
        free(tool);
        free(args_json);
        return 2;
    }

    Sec_SetConfirmMode(confirmed ? SEC_CONFIRM_SKIP : SEC_CONFIRM_REQUIRE);
    rc = Action_Dispatch(tool, args, &out);

    if (Sec_ConfirmWasRequired()) {
        cJSON *pending = cJSON_CreateObject();

        if (pending) {
            cJSON_AddBoolToObject(pending, "ok", 0);
            cJSON_AddBoolToObject(pending, "need_confirm", 1);
            cJSON_AddStringToObject(pending, "tool", tool);
            copy = cJSON_Duplicate(args, 1);
            if (copy) {
                cJSON_AddItemToObject(pending, "arguments", copy);
            }
            PrintJsonLine(pending);
            cJSON_Delete(pending);
        }
    } else if (out) {
        printf("%s\n", out);
    } else {
        printf("{\"ok\":false,\"result\":\"执行失败（rc=%d）\"}\n", rc);
    }

    Sec_SetConfirmMode(SEC_CONFIRM_INTERACTIVE);
    free(out);
    cJSON_Delete(args);
    free(tool);
    free(args_json);
    return 0;
}

/* 第 10 天演示：在沙箱内创建文件 → L2 分发 → 弹确认框 → 校验文件状态 */
static int RunDemoDelete(void)
{
    char sandbox[1024];
    char path[1200];
    wchar_t *wide_path;
    HANDLE file;
    DWORD written = 0;
    cJSON *args;
    char *out = NULL;
    int rc;
    DWORD attrs;

    if (!File_GetSandboxDir(sandbox, (int)sizeof(sandbox))) {
        printf("无法创建沙箱目录。\n");
        return 1;
    }

    snprintf(path, sizeof(path), "%s\\demo_delete_me.txt", sandbox);
    wide_path = Utf8ToWideAlloc(path);
    if (!wide_path) {
        printf("演示路径转码失败。\n");
        return 1;
    }

    file = CreateFileW(wide_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        printf("创建演示文件失败（错误码 %lu）。\n", (unsigned long)GetLastError());
        free(wide_path);
        return 1;
    }
    WriteFile(file, "day10 demo\n", (DWORD)strlen("day10 demo\n"), &written, NULL);
    CloseHandle(file);

    printf("演示文件已创建：%s\n", path);
    printf("即将调用 delete_file（L2 高风险），请在弹出的确认框中选择“是”或“否”。\n");

    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "path", path);
    rc = Action_Dispatch("delete_file", args, &out);
    cJSON_Delete(args);

    printf("  [delete_file] rc=%d %s\n", rc, out ? out : "(null)");
    free(out);

    attrs = GetFileAttributesW(wide_path);
    printf("文件当前状态：%s\n",
           attrs == INVALID_FILE_ATTRIBUTES ? "已删除" : "仍存在（已拒绝或删除失败）");
    free(wide_path);
    return 0;
}

static int WriteDemoFile(const char *path)
{
    static const char content[] =
        "\xEF\xBB\xBF"
        "AI 桌面精灵 · 端到端联调\r\n"
        "下面将由 type_text 工具输入：\r\n";
    wchar_t *wide_path = Utf8ToWideAlloc(path);
    HANDLE file;
    DWORD written = 0;

    if (!wide_path) {
        return 0;
    }
    file = CreateFileW(wide_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    free(wide_path);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    WriteFile(file, content, (DWORD)(sizeof(content) - 1), &written, NULL);
    CloseHandle(file);
    return 1;
}

/* 端到端联调：打开应用 → 激活窗口 → 鼠标点击 → 键盘输入 */
static int RunDemoIntegration(void)
{
    char sandbox[1024];
    char path[1200];
    char window_key[256];
    SYSTEMTIME st;
    cJSON *args;
    HWND hwnd = NULL;
    int i;
    int rc;

    printf("=== 端到端联调：打开应用 → 激活 → 点击 → 输入 ===\n");

    if (!File_GetSandboxDir(sandbox, (int)sizeof(sandbox))) {
        printf("无法创建沙箱目录。\n");
        return 1;
    }

    GetLocalTime(&st);
    snprintf(path, sizeof(path), "%s\\day11_demo_%04d%02d%02d_%02d%02d%02d.txt",
             sandbox, st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond);
    if (!WriteDemoFile(path)) {
        printf("创建联调文件失败：%s\n", path);
        return 1;
    }
    printf("联调文件：%s\n", path);

    /* 用包含时间戳的文件名作为窗口匹配键，避免命中上一次的联调窗口 */
    {
        const char *base = strrchr(path, '\\');

        snprintf(window_key, sizeof(window_key), "%s", base ? base + 1 : path);
    }

    /* 1. 打开应用：记事本 + 唯一文件，避免误操作已有窗口 */
    {
        char quoted[1400];

        snprintf(quoted, sizeof(quoted), "\"%s\"", path);
        args = cJSON_CreateObject();
        cJSON_AddStringToObject(args, "app", "记事本");
        cJSON_AddStringToObject(args, "args", quoted);
        rc = ShowDispatchArgs("open_app", args);
    }
    if (rc != 0) {
        printf("打开应用失败，联调中止。\n");
        return 1;
    }

    for (i = 0; i < 50; ++i) {
        hwnd = Input_FindWindowUtf8(window_key);
        if (hwnd) {
            break;
        }
        Sleep(100);
    }
    if (!hwnd) {
        printf("未检测到联调窗口，联调中止。\n");
        return 1;
    }

    /* 2. 激活窗口；失败则不再点击或输入，避免误操作其他窗口 */
    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "title", window_key);
    rc = ShowDispatchArgs("activate_window", args);
    if (rc != 0) {
        printf("窗口激活失败，联调中止。\n");
        return 1;
    }

    /* 3. 在编辑区中部单击，聚焦输入光标 */
    rc = -1;
    {
        RECT client;
        POINT pt;

        if (GetClientRect(hwnd, &client)) {
            pt.x = client.left + (client.right - client.left) / 4;
            pt.y = client.top + (client.bottom - client.top) / 2;
            if (ClientToScreen(hwnd, &pt)) {
                args = cJSON_CreateObject();
                cJSON_AddNumberToObject(args, "x", pt.x);
                cJSON_AddNumberToObject(args, "y", pt.y);
                cJSON_AddStringToObject(args, "button", "left");
                cJSON_AddBoolToObject(args, "double", 0);
                rc = ShowDispatchArgs("mouse_click", args);
            }
        }
    }
    if (rc != 0) {
        printf("鼠标点击失败，联调中止。\n");
        return 1;
    }

    /* 4. 输入中文文本 */
    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "text",
        "\r\n第 11-12 天联调成功：打开应用 → 激活窗口 → 鼠标点击 → 键盘输入。\r\n");
    rc = ShowDispatchArgs("type_text", args);
    if (rc != 0) {
        printf("键盘输入失败，联调中止。\n");
        return 1;
    }

    printf("联调完成，请查看记事本窗口。\n");
    return 0;
}

/* 第 12 天完整演示：输入联调 + L2 删除确认 */
static int RunDemoFull(void)
{
    int rc = RunDemoIntegration();

    if (rc != 0) {
        return rc;
    }
    printf("\n=== 安全确认联调（L2 删除） ===\n");
    return RunDemoDelete();
}

/* 第 12 天回归测试：只做校验与只读调用，不产生真实输入 */
static int g_test_failures = 0;

static void CheckResult(const char *label, BOOL pass, int rc, int expect,
                        const char *detail)
{
    printf("[%s] %-34s rc=%d expect=%d %s\n",
           pass ? "PASS" : "FAIL", label, rc, expect,
           detail ? detail : "");
    if (!pass) {
        ++g_test_failures;
    }
}

static void TestDispatch(const char *label, const char *tool,
                         const char *args_json, int expect_rc)
{
    cJSON *args = args_json ? cJSON_Parse(args_json) : NULL;
    char *out = NULL;
    int rc;

    if (args_json && !args) {
        CheckResult(label, FALSE, 0, expect_rc, "参数 JSON 解析失败");
        return;
    }

    rc = Action_Dispatch(tool, args, &out);
    CheckResult(label, rc == expect_rc, rc, expect_rc, out ? out : "");
    cJSON_Delete(args);
    free(out);
}

static void TestRegistry(void)
{
    static const char *expected[] = {
        "get_current_time", "open_app", "activate_window",
        "mouse_click", "type_text", "delete_file"
    };
    const ActionDef *const *actions;
    int expect_count = (int)(sizeof(expected) / sizeof(expected[0]));
    int count = 0;
    int i;
    BOOL pass = TRUE;

    actions = Action_GetAll(&count);
    if (count != expect_count) {
        pass = FALSE;
    }
    for (i = 0; pass && i < count; ++i) {
        if (strcmp(actions[i]->name, expected[i]) != 0) {
            pass = FALSE;
        }
    }
    CheckResult("registry tools / order", pass, count, expect_count, "");
}

static int RunSelfTest(void)
{
    printf("=== 第 12 天回归测试（无副作用） ===\n");
    g_test_failures = 0;

    TestRegistry();
    TestDispatch("time ok", "get_current_time",
                 "{\"timezone\":\"Asia/Shanghai\"}", 0);
    TestDispatch("unknown tool", "__unknown_tool__", "{}", -1);
    TestDispatch("open_app missing app", "open_app", "{}", -2);
    TestDispatch("open_app wrong type", "open_app", "{\"app\":123}", -2);
    TestDispatch("open_app bad args type", "open_app",
                 "{\"app\":\"记事本\",\"args\":123}", -1);
    TestDispatch("open_app unknown app", "open_app",
                 "{\"app\":\"definitely_not_installed_xyz\"}", -1);
    TestDispatch("activate missing title", "activate_window", "{}", -2);
    TestDispatch("activate missing window", "activate_window",
                 "{\"title\":\"__no_such_window__\"}", -1);
    TestDispatch("click missing y", "mouse_click", "{\"x\":10}", -2);
    TestDispatch("click out of screen", "mouse_click",
                 "{\"x\":-99999,\"y\":-99999}", -1);
    TestDispatch("click bad button", "mouse_click",
                 "{\"x\":10,\"y\":10,\"button\":\"middle\"}", -1);
    TestDispatch("type missing text", "type_text", "{}", -2);
    TestDispatch("type empty text", "type_text", "{\"text\":\"\"}", -1);
    TestDispatch("delete missing path", "delete_file", "{}", -2);
    TestDispatch("delete outside sandbox", "delete_file",
                 "{\"path\":\"C:\\\\definitely_outside_sandbox.bin\"}", -2);

    printf("\n结果：%s（%d 个失败）\n",
           g_test_failures == 0 ? "PASS" : "FAIL", g_test_failures);
    return g_test_failures == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    int count = 0;
    int i;
    int allow_launch = (argc > 1 && strcmp(argv[1], "--open") == 0);
    const ActionDef *const *actions;
    char sandbox[1024];

    SetConsoleOutputCP(CP_UTF8);
    Action_InitDefaults();

    if (argc > 1 && strcmp(argv[1], "--say") == 0) {
        return RunSay();
    }
    if (argc > 1 && strcmp(argv[1], "--list-tools") == 0) {
        return RunListTools();
    }
    if (argc > 1 && strcmp(argv[1], "--call") == 0) {
        return RunCall();
    }
    if (argc > 1 && strcmp(argv[1], "--demo-delete") == 0) {
        return RunDemoDelete();
    }
    if (argc > 1 && strcmp(argv[1], "--demo-integration") == 0) {
        return RunDemoIntegration();
    }
    if (argc > 1 && strcmp(argv[1], "--demo-full") == 0) {
        return RunDemoFull();
    }
    if (argc > 1 && strcmp(argv[1], "--self-test") == 0) {
        return RunSelfTest();
    }

    actions = Action_GetAll(&count);
    Log_Write("INFO", "工具注册表初始化完成，共 %d 项", count);

    printf("工具注册表（按 order 升序）：\n");
    for (i = 0; i < count; ++i) {
        printf("  %2d. %-18s risk=L%d order=%-3d %s\n",
               i + 1, actions[i]->name, (int)actions[i]->risk,
               actions[i]->order, actions[i]->description);
    }

    printf("\n=== 未知应用：应返回结构化错误 ===\n");
    ShowDispatch("open_app", "{\"app\":\"definitely_not_installed_xyz\"}");

    printf("\n=== 必填参数缺失 ===\n");
    ShowDispatch("open_app", "{}");

    printf("\n=== 参数类型错误 ===\n");
    ShowDispatch("open_app", "{\"app\":123}");

    printf("\n=== 输入工具参数校验（不产生实际操作） ===\n");
    ShowDispatch("activate_window", "{}");
    ShowDispatch("mouse_click", "{\"x\":10}");
    ShowDispatch("type_text", "{}");
    ShowDispatch("mouse_click", "{\"x\":-99999,\"y\":-99999}");

    printf("\n=== 窗口不存在 ===\n");
    ShowDispatch("activate_window", "{\"title\":\"__no_such_window__\"}");

    printf("\n=== 删除参数缺失（L2，不弹框） ===\n");
    ShowDispatch("delete_file", "{}");

    printf("\n=== 沙箱逃逸拦截（L2，不弹框） ===\n");
    ShowDispatch("delete_file", "{\"path\":\"C:\\\\definitely_outside_sandbox.bin\"}");

    printf("\n=== 读取时间 ===\n");
    ShowDispatch("get_current_time", "{\"timezone\":\"Asia/Shanghai\"}");

    printf("\n=== 打开应用 ===\n");
    if (allow_launch) {
        ShowDispatch("open_app", "{\"app\":\"记事本\"}");
    } else {
        printf("  已跳过实际启动；运行 --open 可打开记事本。\n");
    }

    if (File_GetSandboxDir(sandbox, (int)sizeof(sandbox))) {
        printf("\n沙箱目录：%s\n", sandbox);
    }
    printf("提示：--demo-full 完整演示；--demo-integration 输入联调；--demo-delete 安全确认；--self-test 回归测试。\n");

    return 0;
}