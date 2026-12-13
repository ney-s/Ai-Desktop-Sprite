#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>

#include "actions/file.h"
#include "cJSON.h"

#define SANDBOX_SUBDIR L"\\AISprite\\sandbox"
#define PATH_CAP 1024

static BOOL Utf8ToWide(const char *src, wchar_t *dst, int cap)
{
    return MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, cap) > 0;
}

static BOOL WideToUtf8(const wchar_t *src, char *dst, int cap)
{
    return WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, cap, NULL, NULL) > 0;
}

static void CopyWide(wchar_t *dst, int cap, const wchar_t *src)
{
    int i = 0;

    if (!dst || cap <= 0) {
        return;
    }
    for (; src && src[i] && i + 1 < cap; ++i) {
        dst[i] = src[i];
    }
    dst[i] = L'\0';
}

static char *MakeResult(BOOL ok, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    char *text;

    if (!root) {
        return NULL;
    }
    cJSON_AddBoolToObject(root, "ok", ok ? 1 : 0);
    cJSON_AddStringToObject(root, "result", message ? message : "");
    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return text;
}

/* 逐级创建目录，避免 SHCreateDirectoryEx 在失败时弹系统错误框 */
static BOOL EnsureDirectory(const wchar_t *path)
{
    wchar_t tmp[PATH_CAP];
    size_t i;
    size_t len;

    CopyWide(tmp, PATH_CAP, path);
    len = wcslen(tmp);

    for (i = 3; i <= len; ++i) {
        if (tmp[i] == L'\\' || tmp[i] == L'\0') {
            wchar_t saved = tmp[i];

            tmp[i] = L'\0';
            if (!CreateDirectoryW(tmp, NULL) &&
                GetLastError() != ERROR_ALREADY_EXISTS) {
                tmp[i] = saved;
                return FALSE;
            }
            tmp[i] = saved;
        }
    }
    return TRUE;
}

/* 沙箱根目录：%LOCALAPPDATA%\AISprite\sandbox（文档 4.6 / 5.7） */
static BOOL GetSandboxRoot(wchar_t *root, int cap, BOOL create)
{
    wchar_t base[MAX_PATH];
    DWORD need;

    need = GetEnvironmentVariableW(L"LOCALAPPDATA", base,
                                   (DWORD)(sizeof(base) / sizeof(base[0])));
    if (need == 0 || need >= (DWORD)(sizeof(base) / sizeof(base[0]))) {
        return FALSE;
    }
    if ((int)(wcslen(base) + wcslen(SANDBOX_SUBDIR) + 1) > cap) {
        return FALSE;
    }

    CopyWide(root, cap, base);
    wcscat(root, SANDBOX_SUBDIR);

    if (create && !EnsureDirectory(root)) {
        return FALSE;
    }
    return TRUE;
}

BOOL File_GetSandboxDir(char *utf8_out, int cap)
{
    wchar_t root[PATH_CAP];

    if (!utf8_out || cap <= 0) {
        return FALSE;
    }
    if (!GetSandboxRoot(root, (int)(sizeof(root) / sizeof(root[0])), TRUE)) {
        return FALSE;
    }
    return WideToUtf8(root, utf8_out, cap);
}

static BOOL NormalizePath(const wchar_t *input, wchar_t *out, int cap)
{
    DWORD n = GetFullPathNameW(input, (DWORD)cap, out, NULL);

    return n > 0 && n < (DWORD)cap;
}

static void StripTrailingSlash(wchar_t *path)
{
    size_t n = wcslen(path);

    while (n > 1 && (path[n - 1] == L'\\' || path[n - 1] == L'/')) {
        path[--n] = L'\0';
    }
}

/* 前缀比较，要求 target 严格位于 root 之下（文档 4.6 路径逃逸检测） */
static BOOL IsInsideSandbox(const wchar_t *target, const wchar_t *root)
{
    size_t root_len = wcslen(root);

    return _wcsnicmp(target, root, root_len) == 0 &&
           target[root_len] == L'\\' &&
           target[root_len + 1] != L'\0';
}

/* 解析并校验可删除路径；成功时 target 为规范化后的绝对路径。
   失败时 out_msg 为结构化 JSON 错误（文档 4.4 步骤 1-2）。 */
static BOOL ResolveDeletablePath(const cJSON *args, wchar_t *target, int cap,
                                 char **out_msg)
{
    const cJSON *path_item = cJSON_GetObjectItemCaseSensitive(args, "path");
    wchar_t raw[PATH_CAP];
    wchar_t root[PATH_CAP];
    wchar_t root_norm[PATH_CAP];
    DWORD attrs;

    *out_msg = NULL;

    if (!cJSON_IsString(path_item) || !path_item->valuestring ||
        !path_item->valuestring[0]) {
        *out_msg = MakeResult(FALSE, "缺少必填参数：path");
        return FALSE;
    }
    if (!Utf8ToWide(path_item->valuestring, raw,
                    (int)(sizeof(raw) / sizeof(raw[0])))) {
        *out_msg = MakeResult(FALSE, "路径转码失败。");
        return FALSE;
    }
    if (!NormalizePath(raw, target, cap)) {
        *out_msg = MakeResult(FALSE, "路径规范化失败。");
        return FALSE;
    }
    if (!GetSandboxRoot(root, (int)(sizeof(root) / sizeof(root[0])), TRUE) ||
        !NormalizePath(root, root_norm,
                       (int)(sizeof(root_norm) / sizeof(root_norm[0])))) {
        *out_msg = MakeResult(FALSE, "沙箱目录不可用。");
        return FALSE;
    }
    StripTrailingSlash(root_norm);

    if (!IsInsideSandbox(target, root_norm)) {
        *out_msg = MakeResult(FALSE, "路径不在沙箱目录内，已拒绝执行。");
        return FALSE;
    }

    /* 仅沙箱根目录的普通文件，拒绝子路径、数据流及重解析点。 */
    const wchar_t *leaf = target + wcslen(root_norm) + 1;
    wchar_t parent[PATH_CAP];
    CopyWide(parent, PATH_CAP, root_norm);
    *wcsrchr(parent, L'\\') = 0;
    if (wcspbrk(leaf, L"\\/:") ||
        (GetFileAttributesW(parent) & FILE_ATTRIBUTE_REPARSE_POINT) ||
        (GetFileAttributesW(root_norm) & FILE_ATTRIBUTE_REPARSE_POINT)) {
        *out_msg = MakeResult(FALSE, "只允许操作沙箱根目录中的普通文件。");
        return FALSE;
    }
    attrs = GetFileAttributesW(target);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        *out_msg = MakeResult(FALSE, "文件不存在或无法访问。");
        return FALSE;
    }
    if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
        *out_msg = MakeResult(FALSE, "delete_file 仅支持单个文件，不支持目录。");
        return FALSE;
    }

    return TRUE;
}

/* 供分发器在弹确认框前调用：非法路径不进入确认流程 */
BOOL File_IsPathAllowed(const cJSON *args, char **out_msg)
{
    wchar_t target[PATH_CAP];

    return ResolveDeletablePath(args, target,
                                (int)(sizeof(target) / sizeof(target[0])),
                                out_msg);
}

int Act_DeleteFile(const cJSON *args, char **out_msg)
{
    wchar_t target[PATH_CAP];
    char message[512];
    char target_utf8[PATH_CAP];
    DWORD error;

    if (!ResolveDeletablePath(args, target,
                              (int)(sizeof(target) / sizeof(target[0])),
                              out_msg)) {
        return -1;
    }

    if (!DeleteFileW(target)) {
        error = GetLastError();
        snprintf(message, sizeof(message), "删除失败（错误码 %lu）。",
                 (unsigned long)error);
        *out_msg = MakeResult(FALSE, message);
        return -1;
    }

    if (!WideToUtf8(target, target_utf8, (int)sizeof(target_utf8))) {
        snprintf(message, sizeof(message), "已删除文件。");
    } else {
        snprintf(message, sizeof(message), "已删除文件：%s", target_utf8);
    }
    *out_msg = MakeResult(TRUE, message);
    return 0;
}

static const char kSchemaDeleteFile[] =
    "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},"
    "\"required\":[\"path\"]}";

/* 文档 4.6：删除属于 L2，执行前必须经用户确认 */
static const ActionDef kActions[] = {
    { "delete_file", "删除沙箱目录内的单个文件（高风险，需确认）。", RISK_L2,
      kSchemaDeleteFile, Act_DeleteFile, 40 }
};

const ActionDef *File_GetActions(int *count)
{
    if (count) {
        *count = (int)(sizeof(kActions) / sizeof(kActions[0]));
    }
    return kActions;
}
