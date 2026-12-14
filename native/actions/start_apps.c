#define COBJMACROS
#include <windows.h>
#include <appmodel.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propkey.h>
#include <stdio.h>
#include <wchar.h>
#include <wctype.h>
#include "actions/start_apps.h"

typedef enum { APP_NONE, APP_DESKTOP, APP_PACKAGED } AppKind;

typedef struct {
    AppKind kind;
    BOOL ambiguous;
    BOOL unsupported;
    BOOL stale;
    wchar_t target[MAX_PATH];
} AppMatch;

static BOOL same_name(const wchar_t *left, const wchar_t *right)
{
    return CompareStringOrdinal(left,-1,right,-1,TRUE)==CSTR_EQUAL;
}

static const wchar_t *system_tool(const wchar_t *name)
{
    if (same_name(name,L"任务管理器") || same_name(name,L"Task Manager") ||
        same_name(name,L"taskmgr") || same_name(name,L"taskmgr.exe")) return L"taskmgr.exe";
    if (same_name(name,L"控制面板") || same_name(name,L"Control Panel") ||
        same_name(name,L"control") || same_name(name,L"control.exe")) return L"control.exe";
    return NULL;
}

static void add_match(AppMatch *match,AppKind kind,const wchar_t *target)
{
    if (match->kind==APP_NONE) {
        wcscpy_s(match->target,_countof(match->target),target);
        match->kind=kind;
    } else if (match->kind!=kind || !same_name(match->target,target)) {
        match->ambiguous=TRUE;
    }
}

static BOOL is_local_exe(const wchar_t *path)
{
    if (!((path[0]>=L'A' && path[0]<=L'Z') || (path[0]>=L'a' && path[0]<=L'z')) ||
        path[1]!=L':' || path[2]!=L'\\') return FALSE;
    const wchar_t *suffix=wcsrchr(path,L'.');
    if (!suffix || !same_name(suffix,L".exe")) return FALSE;
    const wchar_t drive[]={path[0],L':',L'\\',0};
    UINT type=GetDriveTypeW(drive);
    return type==DRIVE_FIXED || type==DRIVE_REMOVABLE || type==DRIVE_RAMDISK;
}

/* Compare the resolved path so aliases and junctions to the same executable count once. */
static BOOL canonical_exe(const wchar_t *source,wchar_t target[MAX_PATH])
{
    HANDLE file=CreateFileW(source,FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,0,NULL);
    if (file==INVALID_HANDLE_VALUE) return FALSE;
    wchar_t path[MAX_PATH+4];
    DWORD length=GetFinalPathNameByHandleW(file,path,_countof(path),FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    CloseHandle(file);
    if (length<=4 || length>=_countof(path) || wcsncmp(path,L"\\\\?\\",4) || !is_local_exe(path+4))
        return FALSE;
    return wcscpy_s(target,MAX_PATH,path+4)==0;
}

static BOOL is_uninstaller(const wchar_t *name)
{
    return !wcsncmp(name,L"卸载",2) || !_wcsnicmp(name,L"Uninstall ",10);
}

static BOOL installed_package_id(const wchar_t *id);

static BOOL read_package_link(IShellLinkW *link,AppMatch *match)
{
    IPropertyStore *store=NULL;
    if (FAILED(IShellLinkW_QueryInterface(link,&IID_IPropertyStore,(void **)&store))) return FALSE;
    PROPVARIANT id={0};
    BOOL packaged=SUCCEEDED(IPropertyStore_GetValue(store,&PKEY_AppUserModel_ID,&id)) &&
        id.vt==VT_LPWSTR && id.pwszVal && installed_package_id(id.pwszVal);
    if (packaged) add_match(match,APP_PACKAGED,id.pwszVal);
    PropVariantClear(&id);
    IPropertyStore_Release(store);
    return packaged;
}

static BOOL launch_without_arguments(const wchar_t *target,const wchar_t *args)
{
    args+=wcsspn(args,L" \t\r\n");
    if (!*args) return TRUE;
    const wchar_t *exe=wcsrchr(target,L'\\');
    /* This Chrome flag records launch origin and is not needed to open the browser. */
    return exe && same_name(exe+1,L"chrome.exe") &&
        !wcscmp(args,L"--source-shortcut-location=start-menu");
}

static void read_link(const wchar_t *path,AppMatch *match)
{
    IShellLinkW *link=NULL;
    IPersistFile *file=NULL;
    wchar_t target[MAX_PATH]={0}, args[MAX_PATH]={0}, resolved[MAX_PATH];
    HRESULT status=CoCreateInstance(&CLSID_ShellLink,NULL,CLSCTX_INPROC_SERVER,
        &IID_IShellLinkW,(void **)&link);
    if (SUCCEEDED(status)) status=IShellLinkW_QueryInterface(link,&IID_IPersistFile,(void **)&file);
    if (SUCCEEDED(status)) status=IPersistFile_Load(file,path,STGM_READ);
    if (SUCCEEDED(status)) {
        HRESULT got_args=IShellLinkW_GetArguments(link,args,_countof(args));
        if (SUCCEEDED(got_args) && !args[wcsspn(args,L" \t\r\n")] && read_package_link(link,match))
            goto done;
        HRESULT got_path=IShellLinkW_GetPath(link,target,_countof(target),NULL,0);
        if (got_path!=S_OK && IShellLinkW_GetPath(link,target,_countof(target),NULL,SLGP_RAWPATH)==S_OK) {
            wchar_t expanded[MAX_PATH];
            DWORD size=ExpandEnvironmentStringsW(target,expanded,_countof(expanded));
            if (size && size<=_countof(expanded)) {
                wcscpy_s(target,_countof(target),expanded);
                got_path=S_OK;
            }
        }
        if (got_path!=S_OK || FAILED(got_args) || !is_local_exe(target) ||
            !launch_without_arguments(target,args)) match->unsupported=TRUE;
        else if (canonical_exe(target,resolved)) add_match(match,APP_DESKTOP,resolved);
        else match->stale=TRUE;
    } else match->stale=TRUE;
done:
    if (file) IPersistFile_Release(file);
    if (link) IShellLinkW_Release(link);
}

static void scan_links(const wchar_t *folder,const wchar_t *name,AppMatch *match)
{
    wchar_t path[MAX_PATH];
    if (match->ambiguous || _snwprintf_s(path,_countof(path),_TRUNCATE,L"%ls\\*",folder)<0) return;
    WIN32_FIND_DATAW item;
    HANDLE listing=FindFirstFileW(path,&item);
    if (listing==INVALID_HANDLE_VALUE) return;
    do {
        if (item.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (item.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) {
            if (wcscmp(item.cFileName,L".") && wcscmp(item.cFileName,L"..") &&
                _snwprintf_s(path,_countof(path),_TRUNCATE,L"%ls\\%ls",folder,item.cFileName)>0)
                scan_links(path,name,match);
            continue;
        }
        wchar_t *ext=wcsrchr(item.cFileName,L'.');
        if (!ext || !same_name(ext,L".lnk") ||
            _snwprintf_s(path,_countof(path),_TRUNCATE,L"%ls\\%ls",folder,item.cFileName)<0) continue;
        *ext=0;
        if (same_name(item.cFileName,name)) read_link(path,match);
    } while (!match->ambiguous && FindNextFileW(listing,&item));
    FindClose(listing);
}

static void scan_programs(REFKNOWNFOLDERID folder,const wchar_t *name,AppMatch *match)
{
    PWSTR directory=NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(folder,KF_FLAG_DEFAULT,NULL,&directory)))
        scan_links(directory,name,match);
    CoTaskMemFree(directory);
}

static BOOL installed_package_id(const wchar_t *id)
{
    const wchar_t *separator=wcschr(id,L'!');
    wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH+1];
    if (!separator || separator==id || !separator[1] || wcschr(separator+1,L'!') ||
        (size_t)(separator-id)>=_countof(family) || wcslen(id)>=MAX_PATH) return FALSE;
    wcsncpy_s(family,_countof(family),id,(size_t)(separator-id));
    UINT32 count=0, length=0;
    LONG status=GetPackagesByPackageFamily(family,&count,NULL,&length,NULL);
    return status==ERROR_INSUFFICIENT_BUFFER && count>0;
}

static void scan_packaged_apps(const wchar_t *name,AppMatch *match)
{
    IShellItem *folder=NULL;
    IEnumShellItems *enumerator=NULL;
    HRESULT status=SHCreateItemFromParsingName(L"shell:AppsFolder",NULL,&IID_IShellItem,(void **)&folder);
    if (SUCCEEDED(status)) status=IShellItem_BindToHandler(folder,NULL,&BHID_EnumItems,
        &IID_IEnumShellItems,(void **)&enumerator);
    if (SUCCEEDED(status)) {
        IShellItem *item=NULL;
        while (!match->ambiguous && IEnumShellItems_Next(enumerator,1,&item,NULL)==S_OK) {
            PWSTR display=NULL;
            if (SUCCEEDED(IShellItem_GetDisplayName(item,SIGDN_NORMALDISPLAY,&display)) &&
                display && same_name(display,name)) {
                IShellItem2 *properties=NULL;
                if (SUCCEEDED(IShellItem_QueryInterface(item,&IID_IShellItem2,(void **)&properties))) {
                    PWSTR id=NULL;
                    if (SUCCEEDED(IShellItem2_GetString(properties,&PKEY_AppUserModel_ID,&id)) &&
                        id && installed_package_id(id)) add_match(match,APP_PACKAGED,id);
                    CoTaskMemFree(id);
                    IShellItem2_Release(properties);
                }
            }
            CoTaskMemFree(display);
            IShellItem_Release(item);
        }
    }
    if (enumerator) IEnumShellItems_Release(enumerator);
    if (folder) IShellItem_Release(folder);
}

static BOOL activate(const AppMatch *match)
{
    if (match->kind==APP_PACKAGED) {
        IApplicationActivationManager *manager=NULL;
        HRESULT status=CoCreateInstance(&CLSID_ApplicationActivationManager,NULL,CLSCTX_LOCAL_SERVER,
            &IID_IApplicationActivationManager,(void **)&manager);
        if (FAILED(status)) return FALSE;
        CoAllowSetForegroundWindow((IUnknown *)manager,NULL);
        DWORD pid=0;
        status=IApplicationActivationManager_ActivateApplication(manager,match->target,NULL,AO_NONE,&pid);
        IApplicationActivationManager_Release(manager);
        return SUCCEEDED(status);
    }
    wchar_t directory[MAX_PATH];
    wcscpy_s(directory,_countof(directory),match->target);
    wchar_t *slash=wcsrchr(directory,L'\\');
    slash[1]=0;
    SHELLEXECUTEINFOW request={0};
    request.cbSize=sizeof(request);
    request.fMask=SEE_MASK_FLAG_NO_UI|SEE_MASK_NOASYNC;
    request.lpVerb=L"open";
    request.lpFile=match->target;
    request.lpDirectory=directory;
    request.nShow=SW_SHOWNORMAL;
    return ShellExecuteExW(&request);
}

BOOL StartApps_Open(const wchar_t *name,wchar_t result[START_APP_RESULT_SIZE])
{
    if (!name || !*name) return FALSE;
    if (is_uninstaller(name)) {
        wcscpy_s(result,START_APP_RESULT_SIZE,L"这是卸载入口。如需使用，请在 Windows 开始菜单中手动操作。");
        return TRUE;
    }
    HRESULT com=CoInitializeEx(NULL,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
    if (FAILED(com) && com!=RPC_E_CHANGED_MODE) {
        wcscpy_s(result,START_APP_RESULT_SIZE,L"暂时无法访问 Windows 应用列表。");
        return TRUE;
    }
    AppMatch match={0};
    const wchar_t *system_exe=system_tool(name);
    if (system_exe) {
        wchar_t directory[MAX_PATH], path[MAX_PATH], resolved[MAX_PATH];
        UINT length=GetSystemDirectoryW(directory,_countof(directory));
        if (length && length<_countof(directory) &&
            _snwprintf_s(path,_countof(path),_TRUNCATE,L"%ls\\%ls",directory,system_exe)>0 &&
            canonical_exe(path,resolved)) add_match(&match,APP_DESKTOP,resolved);
    } else {
        scan_programs(&FOLDERID_Programs,name,&match);
        scan_programs(&FOLDERID_CommonPrograms,name,&match);
        if (!match.ambiguous) scan_packaged_apps(name,&match);
    }

    BOOL handled=TRUE;
    if (match.ambiguous)
        swprintf_s(result,START_APP_RESULT_SIZE,L"找到多个名为「%ls」的应用。请在开始菜单核对名称后手动打开。",name);
    else if (match.kind!=APP_NONE)
        swprintf_s(result,START_APP_RESULT_SIZE,activate(&match) ?
            L"已打开「%ls」。" : L"无法启动「%ls」。请确认程序已正确安装。",name);
    else if (system_exe)
        swprintf_s(result,START_APP_RESULT_SIZE,L"在 Windows 系统目录中找不到「%ls」。",name);
    else if (match.stale)
        swprintf_s(result,START_APP_RESULT_SIZE,L"「%ls」的开始菜单快捷方式已失效。请检查安装位置。",name);
    else if (match.unsupported)
        swprintf_s(result,START_APP_RESULT_SIZE,L"「%ls」有特殊启动方式，请从 Windows 开始菜单手动打开。",name);
    else handled=FALSE;
    if (SUCCEEDED(com)) CoUninitialize();
    return handled;
}

static BOOL save_test_link(const wchar_t *path,const wchar_t *target,const wchar_t *args)
{
    IShellLinkW *link=NULL;
    IPersistFile *file=NULL;
    HRESULT status=CoCreateInstance(&CLSID_ShellLink,NULL,CLSCTX_INPROC_SERVER,
        &IID_IShellLinkW,(void **)&link);
    if (SUCCEEDED(status)) status=IShellLinkW_SetPath(link,target);
    if (SUCCEEDED(status)) status=IShellLinkW_SetArguments(link,args);
    if (SUCCEEDED(status)) status=IShellLinkW_QueryInterface(link,&IID_IPersistFile,(void **)&file);
    if (SUCCEEDED(status)) status=IPersistFile_Save(file,path,TRUE);
    if (file) IPersistFile_Release(file);
    if (link) IShellLinkW_Release(link);
    return SUCCEEDED(status);
}

static BOOL check_shortcuts(void)
{
    wchar_t temp[MAX_PATH], folder[MAX_PATH], exe[MAX_PATH], other[MAX_PATH];
    DWORD size=GetTempPathW(_countof(temp),temp);
    if (!size || size>=MAX_PATH || !GetTempFileNameW(temp,L"ASP",0,folder)) return FALSE;
    if (!DeleteFileW(folder) || !CreateDirectoryW(folder,NULL)) return FALSE;
    HRESULT com=CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);
    BOOL ok=FALSE;
    const wchar_t *leaves[]={L"Test App.lnk",L"Stale.lnk",L"Arguments.lnk",L"Missing.exe"};
    wchar_t paths[_countof(leaves)][MAX_PATH]={{0}};
    if (FAILED(com)) goto done;
    for (size_t i=0;i<_countof(leaves);i++)
        if (_snwprintf_s(paths[i],MAX_PATH,_TRUNCATE,L"%ls\\%ls",folder,leaves[i])<0) goto done;
    size=GetModuleFileNameW(NULL,exe,_countof(exe));
    if (!size || size>=MAX_PATH || !GetSystemDirectoryW(other,_countof(other)) ||
        wcscat_s(other,_countof(other),L"\\cmd.exe")) goto done;
    if (!save_test_link(paths[0],exe,L"") || !save_test_link(paths[1],paths[3],L"") ||
        !save_test_link(paths[2],exe,L"--test")) goto done;
    AppMatch good={0}, stale={0}, unsupported={0}, unused={0};
    scan_links(folder,L"test app",&good);
    scan_links(folder,L"Stale",&stale);
    scan_links(folder,L"Arguments",&unsupported);
    scan_links(folder,L"Test",&unused);
    if (good.kind!=APP_DESKTOP || stale.kind!=APP_NONE || !stale.stale ||
        unsupported.kind!=APP_NONE || !unsupported.unsupported || unused.kind!=APP_NONE) goto done;
    read_link(paths[0],&good);
    if (good.ambiguous || !save_test_link(paths[0],other,L"")) goto done;
    read_link(paths[0],&good);
    ok=good.ambiguous;
done:
    if (SUCCEEDED(com)) CoUninitialize();
    for (size_t i=0;i<3;i++) if (paths[i][0]) DeleteFileW(paths[i]);
    RemoveDirectoryW(folder);
    return ok;
}

BOOL StartApps_Test(void)
{
    AppMatch match={0};
    add_match(&match,APP_DESKTOP,L"C:\\One\\app.exe");
    add_match(&match,APP_DESKTOP,L"c:\\one\\APP.EXE");
    if (match.ambiguous || match.kind!=APP_DESKTOP) return FALSE;
    add_match(&match,APP_DESKTOP,L"C:\\Two\\app.exe");
    if (!match.ambiguous) return FALSE;
    const wchar_t *task=system_tool(L"任务管理器"), *panel=system_tool(L"CONTROL PANEL");
    return task && !wcscmp(task,L"taskmgr.exe") && panel && !wcscmp(panel,L"control.exe") &&
        !system_tool(L"控制面板 /name Microsoft.System") &&
        same_name(L"GOOGLE chrome",L"Google Chrome") &&
        !same_name(L"微信",L"微信开发工具") && !same_name(L"卸载微信",L"微信") &&
        is_uninstaller(L"卸载微信") && !is_local_exe(L"https://example.com/app.exe") &&
        !is_local_exe(L"\\\\server\\share\\app.exe") && !is_local_exe(L"C:\\test.cmd") &&
        launch_without_arguments(L"C:\\Chrome\\chrome.exe",L"--source-shortcut-location=start-menu") &&
        !launch_without_arguments(L"C:\\Chrome\\chrome.exe",L"--incognito") && check_shortcuts();
}
