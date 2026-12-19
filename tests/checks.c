#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "chat.h"
#include "voice.h"
#include "speech_stream.h"
#include "engine.h"
#include "core/security.h"
#include "view.h"
#include "actions/start_apps.h"

static int dispatch(const char *name,const char *json)
{
    cJSON *obj=cJSON_Parse(json);
    char *out=NULL;
    int result=Action_Dispatch(name,obj,&out);
    cJSON_Delete(obj);
    free(out);
    return result;
}

/* 无需密钥或联网，不操作其他窗口，无确认窗口时禁止写操作。失败返回对应行号。 */
#define CHECK(cond) do { if (!(cond)) return __LINE__; } while (0)
int RunChecks(void)
{
    int count=0;
    const ActionDef *const *defs=Action_GetAll(&count);
    CHECK(count==7);
    for (int i=1;i<count;++i) CHECK(defs[i]->order > defs[i-1]->order);
    CHECK(dispatch("get_current_time","{}")==0);
    CHECK(dispatch("unknown","{}")==-1);
    CHECK(dispatch("open_app","{}")==-2);
    CHECK(dispatch("open_app","{\"app\":123}")==-2);
    CHECK(dispatch("open_app","{\"app\":\"未登记\"}")==-4);
    CHECK(dispatch("open_app","{\"app\":\"计算器\",\"args\":\"other\"}")==-2);
    CHECK(dispatch("open_app","{\"app\":\"计算器\"}")==-3);
    CHECK(dispatch("open_drive","{}")==-2);
    CHECK(dispatch("open_drive","{\"root\":\"C:\\\\Windows\"}")==-2);
    CHECK(dispatch("open_drive","{\"root\":\"\\\\\\\\server\\\\share\"}")==-2);
    DWORD drives=GetLogicalDrives();
    CHECK(drives!=0);
    for (int i=0;i<26;++i) {
        if (!(drives & (1UL << i))) {
            char args[32];
            snprintf(args,sizeof(args),"{\"root\":\"%c:\\\\\"}",'A'+i);
            CHECK(dispatch("open_drive",args)==-2);
            break;
        }
    }
    if (drives & (1UL << ('C'-'A'))) {
        CHECK(dispatch("open_drive","{\"root\":\"C:\\\\\"}")==-3);
        wchar_t *local=Engine_Local(L"请帮我打开 ｃ 盘。",TRUE);
        CHECK(local && wcsstr(local,L"已取消"));
        free(local);
        local=Engine_Local(L"/打开 C:\\",TRUE);
        CHECK(local && wcsstr(local,L"已取消"));
        free(local);
    }
    CHECK(dispatch("activate_window","{}")==-2);
    CHECK(dispatch("mouse_click","{\"x\":12.5,\"y\":20}")==-2);
    CHECK(dispatch("mouse_click","{\"x\":12}")==-2);
    CHECK(dispatch("type_text","{\"text\":\"a\"}")==-2);
    CHECK(dispatch("delete_file","{}")==-2);
    CHECK(dispatch("delete_file","{\"path\":\"C:\\\\outside.txt\"}")==-2);
    CHECK(Sec_CheckRisk(RISK_L2) && Sec_CheckRisk(RISK_L1) && !Sec_CheckRisk(RISK_L0));
    cJSON *tools=Engine_Tools();
    CHECK(cJSON_GetArraySize(tools)==2);
    cJSON_Delete(tools);
    char *blocked=Engine_ModelCall("type_text","{}");
    CHECK(blocked && strstr(blocked,"false"));
    free(blocked);
    blocked=Engine_ModelCall("open_drive","{\"root\":\"C:\\\\\"}");
    CHECK(blocked && strstr(blocked,"false"));
    free(blocked);
    blocked=Engine_ModelCall("open_app","{\"app\":\"微信\"}");
    CHECK(blocked && strstr(blocked,"blocked"));
    free(blocked);
    blocked=Engine_ModelCall("open_app","{\"app\":\"任务管理器\"}");
    CHECK(blocked && strstr(blocked,"blocked"));
    free(blocked);
    blocked=Engine_ModelCall("open_app","{\"app\":\"控制面板\"}");
    CHECK(blocked && strstr(blocked,"blocked"));
    free(blocked);
    wchar_t *s=Engine_Local(L"现在几点了？",TRUE);
    CHECK(s && wcsstr(s,L"当前时间"));
    free(s);
    s=Engine_Local(L"/删除 ..\\outside.txt",TRUE);
    CHECK(s && wcsstr(s,L"仅支持"));
    free(s);
    CHECK(!Engine_Local(L"你好",TRUE));
    CHECK(!Engine_Local(L"微信是做什么的？",TRUE));
    s=Engine_Local(L"打开计算器",FALSE);
    CHECK(s && wcsstr(s,L"已取消"));
    free(s);
    s=Engine_Local(L"请帮我启动 小蓝测试用不存在的应用。",TRUE);
    CHECK(s && wcsstr(s,L"开始菜单中找不到"));
    free(s);
    CHECK(StartApps_Test());
    char *bytes=encode_utf8(L"中英 Test 123");
    wchar_t *back=bytes ? decode_utf8(bytes) : NULL;
    CHECK(back && !wcscmp(back,L"中英 Test 123"));
    free(bytes); free(back);
    CHECK(Chat_TestStream());
    CHECK(Voice_Test());
    CHECK(SpeechStream_Test());
    CHECK(Ai_TestFormats());
    History h={0};
    for (int i=0;i<12;++i) Chat_Remember(&h,i<2?L"旧":L"新",L"答");
    CHECK(h.count==10 && !wcscmp(h.user[0],L"新"));
    Chat_Clear(&h);
    CHECK(h.count==0);
    CHECK(View_Hit(825,535)==BTN_SEND && View_Hit(100,350)==BTN_TIME);
    return 0;
}
