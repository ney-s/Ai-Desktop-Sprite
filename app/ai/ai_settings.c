
#include "deepseek_client.h"
#include <shellapi.h>
#include <process.h>
#include <stdlib.h>
#include <wctype.h>
#include <wchar.h>

enum { ID_PROVIDER=130, ID_MODEL, ID_KEY, ID_STATUS, ID_APPLY_KEY, ID_CHECK, ID_REMOVE };
typedef struct {
    volatile LONG references, done;
    AiConnection connection;
    wchar_t status[DS_ERROR_SIZE];
} ConnectionCheck;

typedef struct {
    AiProvider provider;
    BOOL changed, test;
    ConnectionCheck *check;
} Settings;

static void release_check(ConnectionCheck *check)
{
    if (check && InterlockedDecrement(&check->references)==0) free(check);
}

static unsigned __stdcall run_check(void *argument)
{
    ConnectionCheck *check = argument;
    if (Ai_TestConnection(&check->connection,check->status))
        wcscpy_s(check->status,_countof(check->status),L"连接成功。聊天接口已返回回复。");
    SecureZeroMemory(&check->connection,sizeof(check->connection));
    InterlockedExchange(&check->done,1);
    release_check(check);
    return 0;
}

static void status(HWND dialog, const wchar_t *message)
{
    SetDlgItemTextW(dialog,ID_STATUS,message);
}

static void show_provider(HWND dialog, Settings *settings)
{
    wchar_t model[48];
    swprintf_s(model,_countof(model),L"%hs",Ai_Model(settings->provider));
    SetDlgItemTextW(dialog,ID_MODEL,model);
    SetDlgItemTextW(dialog,ID_KEY,L"");
    AiConnection connection;
    AiKeySource source = Ai_Load(settings->provider,&connection);
    SecureZeroMemory(&connection,sizeof(connection));
    status(dialog,source==AI_KEY_SAVED ? L"已在 Windows 凭据管理器保存 Key。输入新 Key 可替换。" :
                  source==AI_KEY_ENV ? L"正在使用 DEEPSEEK_API_KEY 环境变量。可粘贴新 Key 覆盖。" :
                  settings->provider==AI_GLM ? L"请粘贴智谱开放平台的标准 API Key。" :
                  L"请粘贴 DeepSeek 开放平台的 API Key。");
}

static BOOL entered_key(HWND dialog, AiConnection *connection, AiProvider provider)
{
    ZeroMemory(connection,sizeof(*connection));
    connection->provider = provider;
    int n = GetDlgItemTextW(dialog,ID_KEY,connection->key,_countof(connection->key));
    while (n && iswspace(connection->key[n-1])) connection->key[--n] = 0;
    wchar_t *start = connection->key;
    while (iswspace(*start)) ++start;
    memmove(connection->key,start,(wcslen(start)+1)*sizeof(*start));
    return *connection->key != 0;
}

static void test_connection(HWND dialog, Settings *settings)
{
    if (settings->check) return;
    ConnectionCheck *check = calloc(1,sizeof(*check));
    if (!check) { status(dialog,L"无法启动连接测试。"); return; }
    if (!entered_key(dialog,&check->connection,settings->provider))
        Ai_Load(settings->provider,&check->connection);
    if (!Ai_ValidKey(check->connection.key)) {
        SecureZeroMemory(check,sizeof(*check));
        free(check);
        status(dialog,L"请先填写有效的 API Key。");
        return;
    }
    if (!SetTimer(dialog,1,100,NULL)) {
        SecureZeroMemory(check,sizeof(*check));
        free(check);
        status(dialog,L"无法启动连接测试。");
        return;
    }
    check->references = 2;
    uintptr_t worker = _beginthreadex(NULL,0,run_check,check,0,NULL);
    if (!worker) {
        KillTimer(dialog,1);
        SecureZeroMemory(check,sizeof(*check));
        free(check);
        status(dialog,L"无法启动连接测试。");
        return;
    }
    CloseHandle((HANDLE)worker);
    settings->check = check;
    EnableWindow(GetDlgItem(dialog,ID_CHECK),FALSE);
    EnableWindow(GetDlgItem(dialog,ID_PROVIDER),FALSE);
    status(dialog,L"正在发送一条短消息测试连接，可能产生少量 API 用量…");
}

static void save_settings(HWND dialog, Settings *settings)
{
    AiConnection connection;
    BOOL replace = entered_key(dialog,&connection,settings->provider);
    if (!replace) Ai_Load(settings->provider,&connection);
    if (!Ai_ValidKey(connection.key)) {
        status(dialog,L"请粘贴相应服务商的 API Key。");
    } else if (replace && !Ai_SaveKey(&connection)) {
        status(dialog,L"Windows 凭据管理器保存失败。");
    } else {
        if (replace) settings->changed = TRUE;
        if (!Ai_SelectProvider(settings->provider)) {
            status(dialog,L"无法保存服务商选择。");
        } else {
            settings->changed = TRUE;
            EndDialog(dialog,IDOK);
        }
    }
    SecureZeroMemory(&connection,sizeof(connection));
}

static HWND add_control(HWND dialog, const wchar_t *kind, const wchar_t *label, int id,
                        DWORD style, int x, int y, int width, int height)
{
    RECT r = {x,y,x+width,y+height};
    MapDialogRect(dialog,&r);
    HWND control = CreateWindowExW(0,kind,label,WS_CHILD|WS_VISIBLE|style,r.left,r.top,
        r.right-r.left,r.bottom-r.top,dialog,(HMENU)(INT_PTR)id,GetModuleHandleW(NULL),NULL);
    if (control) SendMessageW(control,WM_SETFONT,(WPARAM)GetStockObject(DEFAULT_GUI_FONT),TRUE);
    return control;
}

static INT_PTR CALLBACK settings_proc(HWND dialog, UINT message, WPARAM w, LPARAM l)
{
    Settings *settings = (Settings *)GetWindowLongPtrW(dialog,DWLP_USER);
    switch (message) {
    case WM_INITDIALOG: {
        settings = (Settings *)l;
        SetWindowLongPtrW(dialog,DWLP_USER,(LONG_PTR)settings);
        SetWindowTextW(dialog,L"小蓝 · AI 设置");
        add_control(dialog,L"STATIC",L"服务商",-1,0,12,14,45,12);
        HWND list = add_control(dialog,L"COMBOBOX",L"",ID_PROVIDER,
                                WS_TABSTOP|CBS_DROPDOWNLIST,66,12,192,65);
        SendMessageW(list,CB_ADDSTRING,0,(LPARAM)Ai_Name(AI_DEEPSEEK));
        SendMessageW(list,CB_ADDSTRING,0,(LPARAM)Ai_Name(AI_GLM));
        SendMessageW(list,CB_SETCURSEL,settings->provider,0);
        add_control(dialog,L"STATIC",L"模型",-1,0,12,38,45,12);
        add_control(dialog,L"STATIC",L"",ID_MODEL,0,66,38,192,12);
        add_control(dialog,L"STATIC",L"API Key",-1,0,12,61,45,12);
        HWND key = add_control(dialog,L"EDIT",L"",ID_KEY,
                               WS_TABSTOP|WS_BORDER|ES_AUTOHSCROLL|ES_PASSWORD,66,58,192,17);
        SendMessageW(key,EM_SETLIMITTEXT,511,0);
        add_control(dialog,L"STATIC",
                    L"搜索和语音由所选服务商处理，按账号用量计费。",-1,0,12,82,246,22);
        add_control(dialog,L"STATIC",L"",ID_STATUS,0,12,106,246,39);
        add_control(dialog,L"BUTTON",L"申请 Key",ID_APPLY_KEY,WS_TABSTOP,12,152,57,16);
        add_control(dialog,L"BUTTON",L"测试连接",ID_CHECK,WS_TABSTOP,73,152,57,16);
        add_control(dialog,L"BUTTON",L"删除凭据",ID_REMOVE,WS_TABSTOP,134,152,58,16);
        add_control(dialog,L"BUTTON",L"保存",IDOK,WS_TABSTOP|BS_DEFPUSHBUTTON,197,152,61,16);
        show_provider(dialog,settings);
        if (settings->test) {
            SendMessageW(list,CB_SETCURSEL,AI_GLM,0);
            SendMessageW(dialog,WM_COMMAND,MAKEWPARAM(ID_PROVIDER,CBN_SELCHANGE),(LPARAM)list);
            wchar_t model[48];
            GetDlgItemTextW(dialog,ID_MODEL,model,_countof(model));
            BOOL ok = SendMessageW(list,CB_GETCOUNT,0,0)==AI_PROVIDER_COUNT &&
                settings->provider==AI_GLM && !wcscmp(model,L"glm-5.3-flash") &&
                (GetWindowLongW(key,GWL_STYLE)&ES_PASSWORD) &&
                GetWindowTextLengthW(key)==0;
            PostMessageW(dialog,WM_APP+1,(WPARAM)ok,0);
        }
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_PROVIDER:
            if (HIWORD(w)==CBN_SELCHANGE) {
                settings->provider = (AiProvider)SendDlgItemMessageW(dialog,ID_PROVIDER,CB_GETCURSEL,0,0);
                show_provider(dialog,settings);
            }
            return TRUE;
        case ID_APPLY_KEY:
            ShellExecuteW(dialog,L"open",settings->provider==AI_GLM ?
                L"https://bigmodel.cn/usercenter/proj-mgmt/apikeys" :
                L"https://platform.deepseek.com/api_keys",NULL,NULL,SW_SHOWNORMAL);
            return TRUE;
        case ID_CHECK: test_connection(dialog,settings); return TRUE;
        case ID_REMOVE:
            if (MessageBoxW(dialog,L"删除当前服务商保存在 Windows 中的 Key？",L"删除凭据",
                    MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)==IDYES) {
                if (Ai_DeleteKey(settings->provider)) {
                    settings->changed = TRUE;
                    show_provider(dialog,settings);
                } else status(dialog,L"删除凭据失败。");
            }
            return TRUE;
        case IDOK: save_settings(dialog,settings); return TRUE;
        case IDCANCEL: EndDialog(dialog,IDCANCEL); return TRUE;
        }
        break;
    case WM_TIMER:
        if (settings->check && InterlockedCompareExchange(&settings->check->done,0,0)) {
            status(dialog,settings->check->status);
            release_check(settings->check);
            settings->check = NULL;
            KillTimer(dialog,1);
            EnableWindow(GetDlgItem(dialog,ID_CHECK),TRUE);
            EnableWindow(GetDlgItem(dialog,ID_PROVIDER),TRUE);
        }
        return TRUE;
    case WM_APP+1:
        if (settings->test) { EndDialog(dialog,w ? IDOK : IDCANCEL); return TRUE; }
        break;
    case WM_CLOSE:
        EndDialog(dialog,IDCANCEL);
        return TRUE;
    case WM_DESTROY:
        SetDlgItemTextW(dialog,ID_KEY,L"");
        release_check(settings->check);
        settings->check = NULL;
        return TRUE;
    }
    return FALSE;
}

static INT_PTR show_settings(HWND owner, Settings *settings)
{
    /* No resource dependency. The menu, class and title fields follow DLGTEMPLATE. */
    union {
        struct {
            DLGTEMPLATE header;
            WORD menu, window_class, title;
        } resource;
        DWORD alignment;
    } template = {{{WS_POPUP|WS_CAPTION|WS_SYSMENU|DS_MODALFRAME|DS_CENTER,0,0,0,0,270,180},0,0,0}};
    return DialogBoxIndirectParamW(GetModuleHandleW(NULL),&template.resource.header,owner,
                                   settings_proc,(LPARAM)settings);
}

BOOL Ai_ShowSettings(HWND owner)
{
    Settings settings = {0};
    settings.provider = Ai_SelectedProvider();
    if (show_settings(owner,&settings)==-1)
        MessageBoxW(owner,L"无法打开 AI 设置。",L"小蓝",MB_OK|MB_ICONERROR);
    return settings.changed;
}

BOOL Ai_CheckSettings(HWND owner)
{
    Settings settings = {0};
    settings.test = TRUE;
    return show_settings(owner,&settings)==IDOK;
}
