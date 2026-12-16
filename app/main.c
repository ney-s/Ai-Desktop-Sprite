/* 程序入口、消息循环、输入法和状态管理均按 C11 编译。 */
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <imm.h>
#include <shellapi.h>
#include <stdlib.h>
#include <wchar.h>
#include <wctype.h>
#include "chat.h"
#include "voice.h"
#include "view.h"
#include "engine.h"
#include "core/security.h"

#define CHAT_CLASS L"AISprite.Chat.v14"
#define PET_CLASS L"AISprite.Pet.v14"
static HWND chat, pet, edit;
static HFONT input_font;
static View view;
static History history;
static BOOL composing;
static ULONGLONG hint_until;
static wchar_t pending[2049];
static wchar_t pressed_source[SEARCH_URL_SIZE];
static VoiceTask *voice_task;
static VoicePlayer *voice_player;
static BOOL suppress_reply_voice, voice_notice[AI_PROVIDER_COUNT], settings_open;
static HANDLE chat_cancel;
static WPARAM chat_generation;
static AiProvider provider;
static wchar_t model_name[48];

static void load_provider(void)
{
    provider=Ai_SelectedProvider();
    AiConnection connection;
    view.has_key=Ai_Load(provider,&connection)!=AI_KEY_NONE;
    SecureZeroMemory(&connection,sizeof(connection));
    view.provider_name=Ai_Name(provider);
    swprintf_s(model_name,_countof(model_name),L"%hs",Ai_Model(provider));
    view.model_name=model_name;
}

static void release_chat_request(BOOL cancel)
{
    if (chat_cancel) {
        if (cancel) SetEvent(chat_cancel);
        CloseHandle(chat_cancel);
        chat_cancel=NULL;
    }
    if (cancel) {
        ++chat_generation;
        view.busy=FALSE;
        SecureZeroMemory(pending,sizeof(pending));
    }
}

static void refresh(void)
{
    view.rounds=history.count;
    InvalidateRect(chat,NULL,FALSE);
}

static BOOL recording_input(void)
{
    return view.voice_phase==VOICE_RECORDING || view.voice_phase==VOICE_FINISHING ||
        view.voice_phase==VOICE_ASR;
}

static void voice_status(VoicePhase phase, const wchar_t *hint)
{
    BOOL was_recording = recording_input();
    view.voice_phase = phase;
    wcsncpy_s(view.voice_hint,_countof(view.voice_hint),hint ? hint : L"",_TRUNCATE);
    if (edit && was_recording != recording_input())
        SendMessageW(edit,EM_SETREADONLY,recording_input(),0);
    refresh();
}

static void stop_voice(void)
{
    Voice_StopPlayback(voice_player);
    voice_player=NULL;
    if (voice_task) {
        Voice_Cancel(voice_task);
        if (view.voice_phase==VOICE_RECORDING || view.voice_phase==VOICE_FINISHING ||
            view.voice_phase==VOICE_STOPPING) {
            voice_status(VOICE_STOPPING,L"正在关闭麦克风…");
            return;
        }
        voice_task=NULL;
    }
    voice_status(VOICE_IDLE,NULL);
}

static void press_voice_button(void)
{
    switch (view.voice_phase) {
    case VOICE_RECORDING:
        Voice_FinishRecording(voice_task);
        voice_status(VOICE_FINISHING,L"正在准备上传录音…");
        return;
    case VOICE_FINISHING:
    case VOICE_ASR:
    case VOICE_TTS:
    case VOICE_PLAYING:
        stop_voice();
        if (view.voice_phase==VOICE_IDLE) voice_status(VOICE_IDLE,L"语音已停止。");
        return;
    case VOICE_STOPPING:
        return;
    default:
        break;
    }
    if (view.busy || composing) return;
    if (!view.has_key) {
        voice_status(VOICE_IDLE,L"请先在 AI 设置中填写 API Key。");
        return;
    }
    if (!voice_notice[provider]) {
        wchar_t prompt[160];
        swprintf_s(prompt,_countof(prompt),L"结束录音后，录音会发送给 %ls 转成文字，并可能计费。继续录音吗？",
                   Ai_Name(provider));
        if (MessageBoxW(chat,prompt,L"语音输入",MB_YESNO|MB_ICONINFORMATION)!=IDYES) return;
        voice_notice[provider]=TRUE;
    }
    voice_task=Voice_Record(chat,provider);
    if (voice_task) voice_status(VOICE_RECORDING,L"录音中 · 点「说完」或满 30 秒后上传 · Esc 取消");
    else voice_status(VOICE_IDLE,L"无法启动录音，请重试。");
}

static void add_transcript(const wchar_t *text)
{
    wchar_t draft[2049];
    size_t existing=(size_t)GetWindowTextW(edit,draft,_countof(draft));
    size_t available=2048-existing;
    size_t gap=existing && !iswspace(draft[existing-1]) ? 1u : 0u;
    if (available <= gap) {
        voice_status(VOICE_IDLE,L"输入框已满，原有草稿已保留。");
        return;
    }

    size_t length=wcslen(text), fit=min(length,available-gap);
    if (fit && fit<length && IS_HIGH_SURROGATE(text[fit-1])) --fit;
    if (!fit) {
        voice_status(VOICE_IDLE,L"草稿没有足够空间，原有内容已保留。");
        return;
    }
    if (gap) draft[existing++]=L' ';
    memcpy(draft+existing,text,fit*sizeof(*text));
    draft[existing+fit]=0;
    SetWindowTextW(edit,draft);
    SendMessageW(edit,EM_SETSEL,(WPARAM)(existing+fit),(LPARAM)(existing+fit));
    SendMessageW(edit,EM_SCROLLCARET,0,0);
    if (IsWindowVisible(chat) && GetForegroundWindow()==chat) SetFocus(edit);
    voice_status(VOICE_IDLE,fit<length ? L"输入框已满，插入了部分识别内容。" :
        L"识别完成 · 检查文字后按 Enter 发送");
}

static void finish_voice(VoiceTask *task, VoiceResult *result)
{
    if (task!=voice_task) return;
    voice_task=NULL;
    if (view.voice_phase==VOICE_STOPPING) {
        voice_status(VOICE_IDLE,L"录音已取消。");
        return;
    }
    if (result->transcript) {
        voice_status(VOICE_IDLE,NULL);
        add_transcript(result->transcript);
    } else if (result->pcm) {
        voice_player=Voice_Play(result->pcm,result->pcm_size,result->sample_rate,result->error);
        if (voice_player) {
            result->pcm=NULL;
            voice_status(VOICE_PLAYING,result->shortened ? L"播报中 · 只读前 5000 字符" :
                L"播报中 · 可点击「停止播报」");
        } else voice_status(VOICE_IDLE,result->error);
    } else {
        voice_status(VOICE_IDLE,*result->error ? result->error : L"语音操作未完成，请重试。");
    }
}

static void clear_bubble(Bubble *bubble)
{
    free(bubble->text);
    free(bubble->sources);
    ZeroMemory(bubble,sizeof(*bubble));
}

static void add(int kind, const wchar_t *text)
{
    if (view.count==MAX_DISPLAY) {
        clear_bubble(&view.items[0]);
        memmove(view.items, view.items+1, (--view.count)*sizeof(Bubble));
    }
    Bubble *b=&view.items[view.count++];
    ZeroMemory(b,sizeof(*b));
    b->kind=kind;
    b->text=_wcsdup(text);
    b->height=0;
    view.scroll=0;
}

static void reset_view(void)
{
    release_chat_request(TRUE);
    stop_voice();
    for (int i=0;i<view.count;++i) clear_bubble(&view.items[i]);
    view.count=0;
    Chat_Clear(&history);
    add(BOT,view.has_key ?
        L"你好，我是小蓝！\n想聊点什么？也可以试试左边的本机工具。" :
        L"你好，我是小蓝！可以直接发送「打开微信」等本机命令。\n使用 AI 对话、联网搜索或语音时，请先打开「AI 设置」填写 API Key。");
    refresh();
}

static void to_pet(void)
{
    stop_voice();
    suppress_reply_voice=TRUE;
    hint_until=GetTickCount64()+5500;
    ShowWindow(chat,SW_HIDE);
    ShowWindow(pet,SW_SHOWNOACTIVATE);
    InvalidateRect(pet,NULL,FALSE);
}

static void to_chat(void)
{
    ShowWindow(pet,SW_HIDE);
    ShowWindow(chat,SW_RESTORE);
    SetForegroundWindow(chat);
    SetFocus(edit);
    refresh();
}

static wchar_t *copyable_reply(const Bubble *bubble)
{
    if (!bubble->text) return NULL;
    if (!bubble->source_count) return _wcsdup(bubble->text);

    const wchar_t heading[] = L"\r\n\r\n网页来源\r\n";
    size_t capacity = wcslen(bubble->text) + _countof(heading);
    for (int i = 0; i < bubble->source_count; ++i) {
        const SearchSource *source = &bubble->sources[i];
        capacity += wcslen(source->title) + wcslen(source->url) + wcslen(source->snippet) + 14;
    }
    wchar_t *text = malloc(capacity*sizeof(*text));
    if (!text) return NULL;

    wcscpy_s(text,capacity,bubble->text);
    wcscat_s(text,capacity,heading);
    for (int i = 0; i < bubble->source_count; ++i) {
        const SearchSource *source = &bubble->sources[i];
        size_t used = wcslen(text);
        swprintf_s(text+used,capacity-used,L"%d. %ls\r\n%ls\r\n%ls\r\n",i+1,
            *source->title ? source->title : L"网页来源",source->snippet,source->url);
    }
    return text;
}

static void copy_reply(void)
{
    if (!view.count || view.busy) return;
    wchar_t *s=copyable_reply(&view.items[view.count-1]);
    if (!s) return;
    if (!OpenClipboard(chat)) { free(s); return; }
    SIZE_T n=(wcslen(s)+1)*sizeof(wchar_t);
    HGLOBAL block=GlobalAlloc(GMEM_MOVEABLE,n);
    void *dst=block ? GlobalLock(block) : NULL;
    if (dst) {
        memcpy(dst,s,n);
        GlobalUnlock(block);
        if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT,block)) block=NULL;
    }
    if (block) GlobalFree(block);
    CloseClipboard();
    free(s);
}

static void send_text(const wchar_t *shortcut)
{
    if (view.busy || composing || recording_input()) return;
    wchar_t raw[2049];
    if (shortcut) wcscpy_s(raw,_countof(raw),shortcut);
    else GetWindowTextW(edit,raw,_countof(raw));
    wchar_t *p=raw;
    while (iswspace(*p)) ++p;
    size_t n=wcslen(p);
    while (n && iswspace(p[n-1])) p[--n]=0;
    if (!n) { SetFocus(edit); return; }
    stop_voice();
    suppress_reply_voice=FALSE;
    if (!shortcut) SetWindowTextW(edit,L"");
    add(USER_MSG,p);
    view.busy=TRUE;
    refresh();
    wchar_t *local=Engine_Local(p,shortcut==NULL);
    if (local) {
        add(LOCAL_MSG,local);
        free(local);
    } else if (!view.has_key) {
        add(ERROR_MSG,L"请在「AI 设置」填写所选服务商的 API Key，或输入 /帮助 使用本机功能。");
    } else {
        wcscpy_s(pending,_countof(pending),p);
        chat_cancel=CreateEventW(NULL,TRUE,FALSE,NULL);
        if (chat_cancel && Chat_Start(chat,&history,p,view.web_search,provider,++chat_generation,chat_cancel)) {
            add(BOT,L"");
            refresh();
            return;
        }
        release_chat_request(TRUE);
        add(ERROR_MSG,L"创建聊天请求失败，请再试一次。");
    }
    view.busy=FALSE;
    refresh();
}

static void handle_button(int button)
{
    if (button==BTN_PET) { to_pet(); return; }
    if (button==BTN_VOICE) { press_voice_button(); return; }
    if (button==BTN_AUTOPLAY) {
        view.autoplay=!view.autoplay;
        if (!view.autoplay && (view.voice_phase==VOICE_TTS || view.voice_phase==VOICE_PLAYING))
            stop_voice();
        refresh();
        return;
    }
    if (button==BTN_SETTINGS) {
        settings_open=TRUE;
        BOOL changed=Ai_ShowSettings(chat);
        settings_open=FALSE;
        if (changed) {
            load_provider();
            SetWindowTextW(edit,L"");
            view.web_search=FALSE;
            reset_view();
        }
        SetFocus(edit);
        return;
    }
    if (view.busy) return;
    switch (button) {
    case BTN_STUDY:
    case BTN_PLAN:
        if (view.count==1 && view.has_key && !GetWindowTextLengthW(edit)) {
            SetWindowTextW(edit,button==BTN_STUDY ? L"用例子讲解 C 语言指针" : L"帮我安排今天的学习计划");
            SendMessageW(edit,EM_SETSEL,(WPARAM)-1,-1);
        }
        break;
    case BTN_TIME: send_text(L"当前时间"); break;
    case BTN_CALC: send_text(L"打开计算器"); break;
    case BTN_NOTE: send_text(L"打开记事本"); break;
    case BTN_HELP: send_text(L"/帮助"); break;
    case BTN_SEND: send_text(NULL); break;
    case BTN_COPY: copy_reply(); break;
    case BTN_SEARCH:
        if (!view.has_key) { handle_button(BTN_SETTINGS); break; }
        if (view.has_key) {
            view.web_search = !view.web_search;
            refresh();
        }
        break;
    case BTN_NEW:
        stop_voice();
        if (view.count<=1 || MessageBoxW(chat,L"清空本次对话和模型记忆？",L"开始新对话",
                MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)==IDYES) reset_view();
        break;
    }
    if (GetForegroundWindow()==chat) SetFocus(edit);
}

static void scroll_by(int delta)
{
    view.scroll=max(0,view.scroll+delta);
    refresh();
}

static LRESULT CALLBACK edit_proc(HWND hwnd,UINT msg,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR data)
{
    (void)id; (void)data;
    if (msg==WM_IME_STARTCOMPOSITION) composing=TRUE;
    if (msg==WM_IME_ENDCOMPOSITION || msg==WM_KILLFOCUS) composing=FALSE;
    if (msg==WM_SETFOCUS || msg==WM_KILLFOCUS) { view.focused=(msg==WM_SETFOCUS); refresh(); }
    if (msg==WM_MOUSEWHEEL && (int)SendMessageW(hwnd,EM_GETLINECOUNT,0,0)<=2) {
        scroll_by(GET_WHEEL_DELTA_WPARAM(w)*3/4);
        return 0;
    }
    return DefSubclassProc(hwnd,msg,w,l);
}

static void append_reply(Bubble *b, const wchar_t *part)
{
    size_t old=b->text ? wcslen(b->text) : 0, size=old+wcslen(part)+1;
    wchar_t *grown=realloc(b->text,size*sizeof(wchar_t));
    if (grown) {
        b->text=grown;
        wcscpy_s(grown+old,size-old,part);
        b->height=0;
    }
}

static void attach_search_sources(Bubble *bubble, const ChatResult *result)
{
    if (!result->source_count) {
        append_reply(bubble,L"\n\n这次回复没有附带可核对的网页来源。");
        return;
    }
    size_t bytes = (size_t)result->source_count*sizeof(SearchSource);
    bubble->sources = malloc(bytes);
    if (!bubble->sources) {
        append_reply(bubble,L"\n\n无法显示网页来源。");
        return;
    }
    memcpy(bubble->sources,result->sources,bytes);
    bubble->source_count = result->source_count;
    bubble->height = 0;
}

static BOOL open_source(HWND window, const wchar_t *url)
{
    if (!SearchSource_IsWebUrl(url)) return FALSE;
    return (INT_PTR)ShellExecuteW(window,L"open",url,NULL,NULL,SW_SHOWNORMAL)>32;
}

static LRESULT CALLBACK chat_proc(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
{
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc=BeginPaint(hwnd,&ps);
        View_Chat(dc,&view);
        EndPaint(hwnd,&ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLORSTATIC:
        if ((HWND)l!=edit) break;
        /* Read-only edit controls use WM_CTLCOLORSTATIC. */
        __fallthrough;
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w,RGB(28,45,76));
        SetBkColor((HDC)w,RGB(255,255,255));
        return (LRESULT)GetStockObject(WHITE_BRUSH);
    case WM_MOUSEWHEEL:
        scroll_by(GET_WHEEL_DELTA_WPARAM(w)*3/4);
        return 0;
    case WM_LBUTTONDOWN: {
        UpdateWindow(hwnd);
        const SearchSource *source = View_SourceAt(&view,GET_X_LPARAM(l),GET_Y_LPARAM(l));
        if (source) {
            wcscpy_s(pressed_source,_countof(pressed_source),source->url);
            SetCapture(hwnd);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        pressed_source[0]=0;
        return 0;
    case WM_LBUTTONUP: {
        if (*pressed_source) {
            UpdateWindow(hwnd);
            const SearchSource *source = View_SourceAt(&view,GET_X_LPARAM(l),GET_Y_LPARAM(l));
            BOOL clicked = source && !wcscmp(source->url,pressed_source);
            ReleaseCapture();
            pressed_source[0]=0;
            if (clicked && !open_source(hwnd,source->url))
                MessageBoxW(hwnd,L"无法打开来源。可以复制最近回复，再手动打开网址。",
                    L"打开网页来源",MB_OK|MB_ICONINFORMATION);
            return 0;
        }
        handle_button(View_Hit(GET_X_LPARAM(l),GET_Y_LPARAM(l)));
        return 0;
    }
    case WM_MOUSEMOVE: {
        int hit=View_Hit(GET_X_LPARAM(l),GET_Y_LPARAM(l));
        if (hit>=BTN_STUDY && (view.count!=1 || !view.has_key)) hit=BTN_NONE;
        if (hit!=view.hover) {
            TRACKMOUSEEVENT event={sizeof(event),TME_LEAVE,hwnd,0};
            TrackMouseEvent(&event);
            view.hover=hit;
            refresh();
        }
        const SearchSource *source = View_SourceAt(&view,GET_X_LPARAM(l),GET_Y_LPARAM(l));
        if (hit || source) SetCursor(LoadCursorW(NULL,IDC_HAND));
        return 0;
    }
    case WM_MOUSELEAVE: view.hover=0; refresh(); return 0;
    case WM_SETFOCUS: if (edit) SetFocus(edit); return 0;
    case WM_TIMER:
        if (voice_player && Voice_PlaybackFinished(voice_player)) {
            Voice_StopPlayback(voice_player);
            voice_player=NULL;
            voice_status(VOICE_IDLE,NULL);
        }
        if (IsWindowVisible(pet)) InvalidateRect(pet,NULL,FALSE);
        else if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
            RECT avatar={0,65,218,285};
            InvalidateRect(hwnd,&avatar,FALSE);
        }
        return 0;
    case VOICE_RECOGNIZING:
        if ((VoiceTask *)w==voice_task && view.voice_phase!=VOICE_STOPPING)
            voice_status(VOICE_ASR,L"识别中 · Esc 取消");
        return 0;
    case VOICE_DONE:
        finish_voice((VoiceTask *)w,(VoiceResult *)l);
        return 0;
    case CHAT_PART:
        if (w==chat_generation && view.busy && view.count && l) {
            append_reply(&view.items[view.count-1],(const wchar_t *)l);
            refresh();
        }
        return 0;
    case CHAT_TOOL: {
        const ToolCall *call=(const ToolCall *)l;
        if (w!=chat_generation || !view.busy || !call || settings_open) return 0;
        if (strcmp(call->name,"open_app")==0 && !IsWindowVisible(hwnd)) to_chat();
        char *out=Engine_ModelCall(call->name,call->arguments);
        cJSON *result=out ? cJSON_Parse(out) : NULL;
        const char *line=cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(result,"result"));
        wchar_t *shown=line ? decode_utf8(line) : NULL;
        if (shown) {
            Bubble *b=&view.items[view.count-1];
            if (b->text && !*b->text) { clear_bubble(b); --view.count; }
            add(LOCAL_MSG,shown);
            add(BOT,L"");
            free(shown);
            refresh();
        }
        cJSON_Delete(result);
        return (LRESULT)out;
    }
    case CHAT_DONE:
        if (w==chat_generation && view.count && view.busy) {
            Bubble *last=&view.items[view.count-1];
            const ChatResult *result = (const ChatResult *)l;
            if (result && result->complete && last->text && *last->text) {
                Chat_Remember(&history,pending,last->text);
                if (view.autoplay && !suppress_reply_voice && !settings_open && IsWindowVisible(hwnd)) {
                    voice_task=Voice_Synthesize(hwnd,last->text,provider);
                    if (voice_task) voice_status(VOICE_TTS,L"正在生成播报…");
                    else voice_status(VOICE_IDLE,L"无法启动语音播报。");
                }
            } else {
                if (last->text && *last->text) append_reply(last,L"\n\n");
                last->kind=result && result->source_count ? BOT : ERROR_MSG;
                append_reply(last,result && *result->error ? result->error : L"未收到回复。");
            }
            if (result && result->source_count) attach_search_sources(last,result);
            release_chat_request(FALSE);
            SecureZeroMemory(pending,sizeof(pending));
            view.busy=FALSE;
            refresh();
        }
        return 0;
    case WM_CLOSE:
        release_chat_request(TRUE);
        stop_voice();
        voice_task=NULL;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd,msg,w,l);
}

static void reset_pet(HWND hwnd)
{
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    SetWindowPos(hwnd,HWND_TOPMOST,work.right-PET_W-35,work.bottom-PET_H-36,
        PET_W,PET_H,SWP_NOACTIVATE);
}

static LRESULT CALLBACK pet_proc(HWND hwnd,UINT msg,WPARAM w,LPARAM l)
{
    static POINT grab;
    static BOOL dragging;
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc=BeginPaint(hwnd,&ps);
        View_Pet(dc,GetTickCount64()<hint_until,view.busy);
        EndPaint(hwnd,&ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
        grab.x=GET_X_LPARAM(l); grab.y=GET_Y_LPARAM(l);
        SetCapture(hwnd);
        dragging=FALSE;
        return 0;
    case WM_MOUSEMOVE:
        if (GetCapture()==hwnd && (w & MK_LBUTTON)) {
            POINT pt;
            GetCursorPos(&pt);
            if (abs(GET_X_LPARAM(l)-grab.x)>4 || abs(GET_Y_LPARAM(l)-grab.y)>4) dragging=TRUE;
            if (dragging) {
                RECT work;
                MONITORINFO m={0}; m.cbSize=sizeof(m);
                GetMonitorInfoW(MonitorFromPoint(pt,MONITOR_DEFAULTTONEAREST),&m);
                work=m.rcWork;
                int x=max(work.left-50,min(pt.x-grab.x,work.right-PET_W+50));
                int y=max(work.top-45,min(pt.y-grab.y,work.bottom-PET_H+10));
                SetWindowPos(hwnd,HWND_TOPMOST,x,y,0,0,SWP_NOSIZE|SWP_NOACTIVATE);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (GetCapture()==hwnd) {
            ReleaseCapture();
            if (!dragging) to_chat();
        }
        return 0;
    case WM_RBUTTONUP: {
        POINT pt;
        GetCursorPos(&pt);
        HMENU menu=CreatePopupMenu();
        AppendMenuW(menu,MF_STRING,1,L"和小蓝聊天");
        AppendMenuW(menu,MF_STRING,2,L"回到右下角");
        AppendMenuW(menu,MF_STRING,3,L"退出精灵");
        SetForegroundWindow(hwnd);
        int action=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,hwnd,NULL);
        DestroyMenu(menu);
        if (action==1) to_chat();
        if (action==2) reset_pet(hwnd);
        if (action==3) PostMessageW(chat,WM_CLOSE,0,0);
        return 0;
    }
    case WM_CLOSE: PostMessageW(chat,WM_CLOSE,0,0); return 0;
    }
    return DefWindowProcW(hwnd,msg,w,l);
}

static BOOL create_windows(HINSTANCE instance, BOOL test_mode)
{
    const wchar_t *chat_class = test_mode ? L"AISprite.Test.Chat" : CHAT_CLASS;
    const wchar_t *pet_class = test_mode ? L"AISprite.Test.Pet" : PET_CLASS;
    WNDCLASSW wc={0};
    wc.hInstance=instance;
    wc.hCursor=LoadCursorW(NULL,IDC_ARROW);
    wc.hIcon=LoadIconW(NULL,IDI_APPLICATION);
    wc.lpszClassName=chat_class;
    wc.lpfnWndProc=chat_proc;
    if (!RegisterClassW(&wc)) return FALSE;
    wc.lpszClassName=pet_class;
    wc.lpfnWndProc=pet_proc;
    if (!RegisterClassW(&wc)) return FALSE;

    DWORD style=WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX|WS_CLIPCHILDREN;
    RECT r={0,0,VIEW_W,VIEW_H}, work;
    AdjustWindowRect(&r,style,FALSE);
    int width=r.right-r.left, height=r.bottom-r.top;
    SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    chat=CreateWindowW(chat_class,L"AI 桌面精灵 · 小蓝 1.5",style,
        max(work.left,(work.left+work.right-width)/2),max(work.top,(work.top+work.bottom-height)/2),
        width,height,NULL,NULL,instance,NULL);
    if (!chat) return FALSE;
    pet=CreateWindowExW(WS_EX_LAYERED|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,pet_class,
        L"小蓝 · 桌宠",WS_POPUP,0,0,PET_W,PET_H,NULL,NULL,instance,NULL);
    if (!pet || !SetLayeredWindowAttributes(pet,PET_KEY,0,LWA_COLORKEY)) return FALSE;
    reset_pet(pet);
    edit=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|ES_MULTILINE|
        ES_AUTOVSCROLL|ES_WANTRETURN,264,511,422,53,chat,(HMENU)100,instance,NULL);
    if (!edit || !SetWindowSubclass(edit,edit_proc,1,0)) return FALSE;
    input_font=CreateFontW(-18,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Microsoft YaHei UI");
    SendMessageW(edit,WM_SETFONT,(WPARAM)input_font,TRUE);
    SendMessageW(edit,EM_SETLIMITTEXT,2048,0);
    Sec_SetOwner(chat);
    SetTimer(chat,1,110,NULL);
    return TRUE;
}

static BOOL check_source_rows(void)
{
    for (int i = 0; i < 12; ++i) add(BOT,L"历史消息");
    add(BOT,L"这里是搜索回复。");
    ChatResult result = {0};
    result.source_count = 1;
    wcscpy_s(result.sources[0].title,SEARCH_TITLE_SIZE,L"Microsoft Learn 文档");
    wcscpy_s(result.sources[0].url,SEARCH_URL_SIZE,L"https://learn.microsoft.com/");
    wcscpy_s(result.sources[0].snippet,SEARCH_SNIPPET_SIZE,L"这里是搜索摘要。");
    Bubble *reply = &view.items[view.count-1];
    attach_search_sources(reply,&result);
    refresh();
    UpdateWindow(chat);

    RECT link = reply->source_rows[0];
    const SearchSource *hit = View_SourceAt(&view,link.left+10,link.top+4);
    if (!hit || wcscmp(hit->url,result.sources[0].url)) return FALSE;
    wchar_t *copy = copyable_reply(reply);
    BOOL copied = copy && wcsstr(copy,result.sources[0].title) && wcsstr(copy,result.sources[0].url) &&
        wcsstr(copy,result.sources[0].snippet);
    free(copy);
    if (!copied) return FALSE;

    scroll_by(1000);
    UpdateWindow(chat);
    if (!IsRectEmpty(&reply->source_rows[0])) return FALSE;
    return View_SourceAt(&view,link.left+10,link.top+4) == NULL;
}

static BOOL check_transcript_draft(void)
{
    VoiceResult result = {0};
    wchar_t transcript[] = L"打开 C 盘";
    result.transcript = transcript;
    VoiceTask *test_task = (VoiceTask *)&result;
    int previous_count = view.count;
    int previous_rounds = history.count;
    SetWindowTextW(edit,L"已有草稿。");
    voice_task=test_task;
    voice_status(VOICE_ASR,L"识别中");
    send_text(NULL);
    SendMessageW(chat,VOICE_DONE,0,(LPARAM)&result);
    if (voice_task!=test_task || view.count!=previous_count) {
        voice_task=NULL;
        return FALSE;
    }
    SendMessageW(chat,VOICE_DONE,(WPARAM)test_task,(LPARAM)&result);
    wchar_t draft[64];
    GetWindowTextW(edit,draft,_countof(draft));
    if (wcscmp(draft,L"已有草稿。 打开 C 盘") || voice_task ||
        view.voice_phase!=VOICE_IDLE || history.count!=previous_rounds ||
        view.count!=previous_count || (GetWindowLongW(edit,GWL_STYLE)&ES_READONLY)) return FALSE;

    result.transcript=NULL;
    wcscpy_s(result.error,_countof(result.error),L"HTTPS 请求失败，请检查网络后重试。");
    voice_task=test_task;
    voice_status(VOICE_ASR,L"识别中");
    SendMessageW(chat,VOICE_DONE,(WPARAM)test_task,(LPARAM)&result);
    GetWindowTextW(edit,draft,_countof(draft));
    return !wcscmp(draft,L"已有草稿。 打开 C 盘") &&
        wcsstr(view.voice_hint,L"检查网络") && view.voice_phase==VOICE_IDLE;
}

/* 冒烟测试与正常输入使用同一套窗口消息和网络接口。 */
static int check_ui(BOOL online, BOOL search)
{
    UpdateWindow(chat);
    if (!IsWindowVisible(chat) || !IsWindowVisible(edit)) return 11;
    if (online && !view.has_key) return 12;
    if (search) {
        SendMessageW(chat,WM_LBUTTONUP,0,MAKELPARAM(583,35));
        if (!view.web_search) return 20;
    }
    const wchar_t *prompt = search ?
        L"请联网查微软官方文档，MSVC 的 /utf-8 选项有什么作用？用一句话回答，并引用该选项的微软官方页面。" :
        online ? L"请只回复四个汉字：连接成功" : L"现在几点了？";
    SetWindowTextW(edit,prompt);
    SendMessageW(chat,WM_LBUTTONUP,0,MAKELPARAM(835,534));
    ULONGLONG limit=GetTickCount64()+45000;
    while (view.busy && GetTickCount64()<limit) {
        MSG m;
        while (PeekMessageW(&m,NULL,0,0,PM_REMOVE)) {
            if (m.message==WM_QUIT) return 13;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(10);
    }
    if (view.busy) return 14;
    UpdateWindow(chat);
    if (GetWindowTextLengthW(edit) || view.count<3) return 15;
    Bubble *last=&view.items[view.count-1];
    if (online && (!history.count || !last->text || last->kind!=BOT || !*last->text)) return 16;
    if (!online && (last->kind!=LOCAL_MSG || !wcsstr(last->text,L"当前时间"))) return 17;
    if (search) {
        BOOL found = FALSE;
        for (int i = 0; i < last->source_count; ++i)
            if (last->sources[i].title[0] && SearchSource_IsWebUrl(last->sources[i].url)) found = TRUE;
        if (!found) return 21;
    }
    SendMessageW(chat,WM_LBUTTONUP,0,MAKELPARAM(712,35));
    UpdateWindow(pet);
    if (!IsWindowVisible(pet) || IsWindowVisible(chat)) return 18;
    SendMessageW(pet,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(100,100));
    SendMessageW(pet,WM_LBUTTONUP,0,MAKELPARAM(100,100));
    if (!IsWindowVisible(chat) || IsWindowVisible(pet)) return 19;
    if (!online && !check_source_rows()) return 22;
    if (!online && !check_transcript_draft()) return 23;
    if (!online && !Ai_CheckSettings(chat)) return 27;
    return 0;
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE prev,PWSTR args,int show)
{
    (void)prev; (void)show;
    Action_InitDefaults();
    if (!wcscmp(args,L"--self-test")) return RunChecks();
    if (GetSystemMetrics(SM_CYSCREEN)<720 || GetSystemMetrics(SM_CXSCREEN)<960) SetProcessDPIAware();
    BOOL force_deepseek = !wcscmp(args,L"--search-test-deepseek") || !wcscmp(args,L"--voice-test-deepseek");
    BOOL force_glm = !wcscmp(args,L"--search-test-glm") || !wcscmp(args,L"--voice-test-glm");
    if (!wcsncmp(args,L"--voice-test-",13) && (force_deepseek || force_glm)) {
        wchar_t error[DS_ERROR_SIZE] = {0};
        int result = Voice_CheckOnline(force_glm ? AI_GLM : AI_DEEPSEEK,error);
        if (result && error[0]) {
            HANDLE output = GetStdHandle(STD_ERROR_HANDLE);
            char *message = encode_utf8(error);
            if (message && output && output!=INVALID_HANDLE_VALUE) {
                DWORD written;
                WriteFile(output,message,(DWORD)strlen(message),&written,NULL);
            }
            free(message);
        }
        return result;
    }
    BOOL search_test = !wcscmp(args,L"--search-test") || force_deepseek || force_glm;
    BOOL online_test = search_test || !wcscmp(args,L"--online-test");
    BOOL test_mode = online_test || !wcscmp(args,L"--ui-test");
    HWND existing = test_mode ? NULL : FindWindowW(CHAT_CLASS,NULL);
    if (existing) {
        ShowWindow(FindWindowW(PET_CLASS,NULL),SW_HIDE);
        ShowWindow(existing,SW_RESTORE);
        SetForegroundWindow(existing);
        return 0;
    }
    INITCOMMONCONTROLSEX cc={sizeof(cc),ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&cc);
    if (!create_windows(instance,test_mode)) {
        MessageBoxW(NULL,L"创建窗口失败，请检查系统图形环境。",L"AI 桌面精灵",MB_ICONERROR);
        return 1;
    }
    load_provider();
    if (force_deepseek || force_glm) {
        AiConnection connection;
        provider=force_glm ? AI_GLM : AI_DEEPSEEK;
        view.has_key=Ai_Load(provider,&connection)!=AI_KEY_NONE;
        SecureZeroMemory(&connection,sizeof(connection));
        view.provider_name=Ai_Name(provider);
        swprintf_s(model_name,_countof(model_name),L"%hs",Ai_Model(provider));
    }
    view.autoplay=!test_mode;
    reset_view();
    to_chat();
    if (test_mode) return check_ui(online_test,search_test);
    MSG msg;
    while (GetMessageW(&msg,NULL,0,0)>0) {
        if (msg.message==WM_KEYDOWN && msg.wParam==VK_ESCAPE && !composing &&
            (msg.hwnd==edit || msg.hwnd==chat) && view.voice_phase!=VOICE_IDLE) {
            stop_voice();
            continue;
        }
        if (msg.hwnd==edit && msg.message==WM_KEYDOWN && !composing) {
            if (msg.wParam==VK_RETURN && !(GetKeyState(VK_SHIFT)&0x8000)) {
                if (!(msg.lParam & (1L<<30))) send_text(NULL);
                continue;
            }
            if (msg.wParam==VK_ESCAPE) { to_pet(); continue; }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    DestroyWindow(pet);
    DeleteObject(input_font);
    Chat_Clear(&history);
    for (int i=0;i<view.count;++i) clear_bubble(&view.items[i]);
    return 0;
}
