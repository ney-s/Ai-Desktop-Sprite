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
#include "speech_stream.h"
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
enum {
    PET_CLICK_TIMER=2, PET_EDGE_INSET=12, PET_BUBBLE_MS=4000,
    PET_IDLE_MS=10*60*1000, PET_REMINDER_GAP_MS=30*60*1000
};
static struct {
    POINT grab, start;
    ULONGLONG click_at;
    BOOL pressed, dragging, double_click, menu_open;
} pet_input;
static ULONGLONG pet_since, pet_hint_until, pet_time_until;
static ULONGLONG pet_reminder_until, pet_next_reminder_at;
static size_t pet_reminder_index;
static BOOL pet_reminders=TRUE;
static wchar_t pet_time[20];
static const wchar_t *pet_reminder;

static void pet_cancel_input(HWND hwnd);
static void pet_tick(void);
static wchar_t pending[2049];
static wchar_t pressed_source[SEARCH_URL_SIZE];
static VoiceTask *voice_task;
static VoicePlayer *voice_player;
static VoiceResult ready_speech;
static SpeechStream speech_stream;
static wchar_t speech_segment[SPEECH_SEGMENT_LIMIT+1];
static ULONGLONG cloud_speech_due;
static BOOL speech_task, speech_task_local, speech_local_only;
static BOOL use_local_speech, manual_speech, speech_fell_back;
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
    suppress_reply_voice=TRUE;
    Voice_StopPlayback(voice_player);
    voice_player=NULL;
    free(ready_speech.pcm);
    ZeroMemory(&ready_speech,sizeof(ready_speech));
    ZeroMemory(&speech_stream,sizeof(speech_stream));
    speech_segment[0]=0;
    cloud_speech_due=0;
    speech_task_local=FALSE;
    manual_speech=FALSE;
    speech_fell_back=FALSE;
    if (voice_task) {
        Voice_Cancel(voice_task);
        if (view.voice_phase==VOICE_RECORDING || view.voice_phase==VOICE_FINISHING ||
            view.voice_phase==VOICE_STOPPING) {
            voice_status(VOICE_STOPPING,L"正在关闭麦克风…");
            return;
        }
        voice_task=NULL;
    }
    speech_task=FALSE;
    voice_status(VOICE_IDLE,NULL);
}

static void speech_failure(const wchar_t *message)
{
    suppress_reply_voice=TRUE;
    cloud_speech_due=0;
    speech_segment[0]=0;
    voice_status(voice_player ? VOICE_PLAYING : VOICE_IDLE,message);
}

static BOOL begin_segment(BOOL local)
{
    voice_task=local ? Voice_SynthesizeLocal(chat,speech_segment) :
        Voice_Synthesize(chat,speech_segment,provider);
    speech_task=voice_task!=NULL;
    speech_task_local=speech_task && local;
    cloud_speech_due=speech_task && !local ? GetTickCount64()+5000 : 0;
    return speech_task;
}

static void fallback_to_local(void)
{
    if (voice_task) Voice_Cancel(voice_task);
    voice_task=NULL;
    cloud_speech_due=0;
    use_local_speech=TRUE;
    speech_fell_back=TRUE;
    if (begin_segment(TRUE))
        voice_status(voice_player ? VOICE_PLAYING : VOICE_TTS,L"云端语音不可用，已切换到本地播报");
    else speech_failure(L"无法启动本地语音，文字仍可查看。");
}

static void check_cloud_speech_timeout(ULONGLONG now)
{
    if (speech_task && cloud_speech_due && now>=cloud_speech_due)
        fallback_to_local();
}

static BOOL start_speech_playback(VoiceResult *result)
{
    voice_player=Voice_Play(result->pcm,result->pcm_size,result->sample_rate,result->error);
    if (!voice_player) {
        stop_voice();
        voice_status(VOICE_IDLE,L"无法播放语音，请检查扬声器。文字仍可查看。");
        return FALSE;
    }
    result->pcm=NULL;
    voice_status(VOICE_PLAYING,result->local ?
        (speech_fell_back ? L"本地播报中 · 云端语音不可用" : L"本地播报中 · 可点击「停止播报」") :
        L"云端播报中 · 可点击「停止播报」");
    return TRUE;
}

static void advance_speech(void)
{
    if (suppress_reply_voice || (!view.autoplay && !manual_speech) ||
        settings_open || !IsWindowVisible(chat)) return;
    if (!voice_player && ready_speech.pcm && !start_speech_playback(&ready_speech))
        return;
    if (!voice_task && !ready_speech.pcm && SpeechStream_Next(&speech_stream,speech_segment)) {
        if (!begin_segment(use_local_speech)) {
            if (!use_local_speech) fallback_to_local();
            else speech_failure(L"无法启动本地语音，文字仍可查看。");
            return;
        }
    }
    if (!voice_player && voice_task && speech_task && view.voice_phase!=VOICE_TTS)
        voice_status(VOICE_TTS,speech_task_local ?
            (speech_fell_back ? L"云端语音不可用，已切换到本地播报" : L"正在生成本地语音…") :
            L"正在生成云端语音…");
    else if (!voice_player && !voice_task &&
             (view.voice_phase==VOICE_PLAYING || view.voice_phase==VOICE_TTS))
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
    stop_voice();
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
    if (speech_task) {
        speech_task=FALSE;
        if (suppress_reply_voice) return;
        if (!speech_task_local && (!result->pcm ||
            (cloud_speech_due && GetTickCount64()>=cloud_speech_due))) {
            fallback_to_local();
            return;
        }
        cloud_speech_due=0;
        speech_segment[0]=0;
        if (!result->pcm) {
            speech_failure(*result->error ? result->error : L"无法生成本地语音，文字仍可查看。");
            return;
        }
        ready_speech=*result;
        result->pcm=NULL;
        advance_speech();
    } else if (view.voice_phase==VOICE_STOPPING) {
        voice_status(VOICE_IDLE,L"录音已取消。");
    } else if (result->transcript) {
        voice_status(VOICE_IDLE,NULL);
        add_transcript(result->transcript);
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
    pet_since=GetTickCount64();
    pet_hint_until=pet_since+PET_BUBBLE_MS;
    pet_time_until=0;
    pet_reminder_until=0;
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
    const wchar_t *body=bubble->text ? bubble->text : L"";
    if (!bubble->source_count) return *body ? _wcsdup(body) : NULL;

    const wchar_t heading[] = L"\r\n\r\n网页来源\r\n";
    size_t capacity = wcslen(body) + _countof(heading);
    for (int i = 0; i < bubble->source_count; ++i) {
        const SearchSource *source = &bubble->sources[i];
        capacity += wcslen(source->title) + wcslen(source->url) + wcslen(source->snippet) + 14;
    }
    wchar_t *text = malloc(capacity*sizeof(*text));
    if (!text) return NULL;

    wcscpy_s(text,capacity,body);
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

enum { TEXT_COPY=1, TEXT_READ_DRAFT, TEXT_READ_REPLY, TEXT_CLOUD_FIRST, TEXT_LOCAL_ONLY };

static const wchar_t *latest_reply_body(void)
{
    for (int i=view.count-1;i>0;--i)
        if (view.items[i].kind==BOT && view.items[i].text && *view.items[i].text)
            return view.items[i].text;
    return NULL;
}

static void read_text_locally(const wchar_t *text)
{
    if (recording_input() || view.voice_phase==VOICE_STOPPING || view.busy) return;
    if (!text || !text[wcsspn(text,L" \t\r\n")]) {
        voice_status(view.voice_phase,L"没有可朗读的文字。");
        return;
    }
    stop_voice();
    manual_speech=TRUE;
    use_local_speech=TRUE;
    suppress_reply_voice=FALSE;
    SpeechStream_Append(&speech_stream,text);
    speech_stream.finished=TRUE;
    advance_speech();
    if (!suppress_reply_voice && !voice_task && !voice_player)
        voice_status(VOICE_IDLE,L"没有可朗读的文字。");
}

static void text_command(int command)
{
    switch (command) {
    case TEXT_COPY:
        copy_reply();
        break;
    case TEXT_READ_DRAFT: {
        if (composing) return;
        wchar_t draft[2049];
        GetWindowTextW(edit,draft,_countof(draft));
        read_text_locally(draft);
        break;
    }
    case TEXT_READ_REPLY:
        read_text_locally(latest_reply_body());
        break;
    case TEXT_CLOUD_FIRST:
    case TEXT_LOCAL_ONLY: {
        BOOL local_only=command==TEXT_LOCAL_ONLY;
        if (local_only==speech_local_only) return;
        if (!Voice_SaveLocalOnly(local_only)) {
            voice_status(view.voice_phase,L"无法保存播报方式。");
            return;
        }
        speech_local_only=local_only;
        if (!recording_input() && view.voice_phase!=VOICE_STOPPING) {
            stop_voice();
            voice_status(VOICE_IDLE,local_only ? L"播报方式：仅本地" : L"播报方式：云端优先");
        }
        break;
    }
    }
}

static void show_text_menu(void)
{
    HMENU menu=CreatePopupMenu();
    if (!menu) return;
    UINT readable=MF_STRING;
    if (recording_input() || view.voice_phase==VOICE_STOPPING) readable|=MF_GRAYED;
    AppendMenuW(menu,MF_STRING,TEXT_COPY,L"复制最近回复");
    AppendMenuW(menu,readable,TEXT_READ_DRAFT,L"用本地语音朗读输入框");
    AppendMenuW(menu,readable,TEXT_READ_REPLY,L"用本地语音朗读最近回复");
    AppendMenuW(menu,MF_SEPARATOR,0,NULL);
    AppendMenuW(menu,MF_STRING | (speech_local_only ? MF_UNCHECKED : MF_CHECKED),
                TEXT_CLOUD_FIRST,L"播报方式：云端优先");
    AppendMenuW(menu,MF_STRING | (speech_local_only ? MF_CHECKED : MF_UNCHECKED),
                TEXT_LOCAL_ONLY,L"播报方式：仅本地");
    POINT anchor={899,581};
    ClientToScreen(chat,&anchor);
    int command=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTALIGN|TPM_BOTTOMALIGN,
                              anchor.x,anchor.y,0,chat,NULL);
    DestroyMenu(menu);
    text_command(command);
}


static void send_text(const wchar_t *shortcut)
{
    if (view.busy || composing || recording_input() || view.voice_phase==VOICE_STOPPING) return;
    wchar_t raw[2049];
    if (shortcut) wcscpy_s(raw,_countof(raw),shortcut);
    else GetWindowTextW(edit,raw,_countof(raw));
    wchar_t *p=raw;
    while (iswspace(*p)) ++p;
    size_t n=wcslen(p);
    while (n && iswspace(p[n-1])) p[--n]=0;
    if (!n) { SetFocus(edit); return; }
    stop_voice();
    suppress_reply_voice=!view.autoplay;
    use_local_speech=speech_local_only || !view.has_key;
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

static void set_reply_note(Bubble *bubble,const wchar_t *note)
{
    wcsncpy_s(bubble->note,_countof(bubble->note),note,_TRUNCATE);
    bubble->height=0;
}

static void stop_generation(void)
{
    if (!view.busy || !chat_cancel) return;
    release_chat_request(TRUE);
    stop_voice();
    if (view.count) set_reply_note(&view.items[view.count-1],L"已停止生成");
    if (GetForegroundWindow()==chat) SetFocus(edit);
    refresh();
}

static void handle_button(int button)
{
    if (button==BTN_SEND && view.busy) { stop_generation(); return; }
    if (button==BTN_PET) { to_pet(); return; }
    if (button==BTN_VOICE) { press_voice_button(); return; }
    if (button==BTN_AUTOPLAY) {
        view.autoplay=!view.autoplay;
        if (!view.autoplay && !manual_speech && (view.busy || speech_task || voice_player || ready_speech.pcm) &&
            !recording_input() && view.voice_phase!=VOICE_STOPPING) stop_voice();
        refresh();
        return;
    }
    if (button==BTN_SETTINGS) {
        stop_voice();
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
    if (button==BTN_NEW) {
        if (view.count<=1 || MessageBoxW(chat,L"清空本次对话和模型记忆？",L"开始新对话",
                MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)==IDYES) reset_view();
        if (GetForegroundWindow()==chat) SetFocus(edit);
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
    case BTN_COPY: show_text_menu(); break;
    case BTN_SEARCH:
        if (!view.has_key) { handle_button(BTN_SETTINGS); break; }
        if (view.has_key) {
            view.web_search = !view.web_search;
            refresh();
        }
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
    if (!result->source_count || bubble->source_count) return;
    size_t bytes = (size_t)result->source_count*sizeof(SearchSource);
    bubble->sources = malloc(bytes);
    if (!bubble->sources) {
        set_reply_note(bubble,L"无法显示网页来源。");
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
        check_cloud_speech_timeout(GetTickCount64());
        if (voice_player && Voice_PlaybackFinished(voice_player)) {
            Voice_StopPlayback(voice_player);
            voice_player=NULL;
            if (suppress_reply_voice) {
                view.voice_phase=VOICE_IDLE;
                refresh();
            } else advance_speech();
        }
        if (IsWindowVisible(pet)) pet_tick();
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
            const wchar_t *part=(const wchar_t *)l;
            append_reply(&view.items[view.count-1],part);
            if (!suppress_reply_voice) {
                SpeechStream_Append(&speech_stream,part);
                advance_speech();
            }
            refresh();
        }
        return 0;
    case CHAT_SOURCES:
        if (w==chat_generation && view.busy && view.count && l) {
            attach_search_sources(&view.items[view.count-1],(const ChatResult *)l);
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
            /* Keep the streamed reply as the active bubble across tool calls. */
            Bubble reply=view.items[--view.count];
            add(LOCAL_MSG,shown);
            add(BOT,L"");
            Bubble *b=&view.items[view.count-1];
            clear_bubble(b);
            *b=reply;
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
                speech_stream.finished=TRUE;
            } else {
                stop_voice();
                set_reply_note(last,result && *result->error ? result->error : L"未收到回复。");
            }
            if (result && result->source_count) attach_search_sources(last,result);
            release_chat_request(FALSE);
            SecureZeroMemory(pending,sizeof(pending));
            view.busy=FALSE;
            advance_speech();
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

static BOOL pet_work_area(HMONITOR monitor, RECT *work)
{
    MONITORINFO info={0};
    info.cbSize=sizeof(info);
    if (!GetMonitorInfoW(monitor,&info)) return FALSE;
    *work=info.rcWork;
    return TRUE;
}

static int pet_clamp(int value,int first,int last)
{
    return max(first,min(value,last));
}

static POINT pet_position(const RECT *work,int width,int height,POINT requested,BOOL dock)
{
    int right=max(work->left,work->right-width);
    int bottom=max(work->top,work->bottom-height);
    POINT pos={pet_clamp(requested.x,work->left,right),
               pet_clamp(requested.y,work->top,bottom)};
    if (dock) {
        int inset=min(PET_EDGE_INSET,(right-work->left)/2);
        BOOL left=pos.x-work->left <= right-pos.x;
        pos.x=left ? work->left+inset : right-inset;
    }
    return pos;
}

static void move_pet(HWND hwnd,const RECT *work,POINT requested,BOOL dock)
{
    RECT bounds;
    if (!GetWindowRect(hwnd,&bounds)) return;
    POINT pos=pet_position(work,bounds.right-bounds.left,bounds.bottom-bounds.top,requested,dock);
    SetWindowPos(hwnd,HWND_TOPMOST,pos.x,pos.y,0,0,SWP_NOSIZE|SWP_NOACTIVATE);
}

static void constrain_pet(HWND hwnd)
{
    RECT work, bounds;
    if (!GetWindowRect(hwnd,&bounds) ||
        !pet_work_area(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&work)) return;
    POINT pos={bounds.left,bounds.top};
    move_pet(hwnd,&work,pos,FALSE);
}

static void reset_pet(HWND hwnd)
{
    RECT work, bounds;
    if (!GetWindowRect(hwnd,&bounds) ||
        !pet_work_area(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&work)) return;
    POINT pos={work.right-(bounds.right-bounds.left)-PET_EDGE_INSET,
               work.bottom-(bounds.bottom-bounds.top)-PET_EDGE_INSET};
    move_pet(hwnd,&work,pos,FALSE);
}

static void pet_cancel_click(HWND hwnd)
{
    pet_input.click_at=0;
    KillTimer(hwnd,PET_CLICK_TIMER);
}

static void pet_cancel_input(HWND hwnd)
{
    pet_cancel_click(hwnd);
    pet_input.pressed=FALSE;
    pet_input.dragging=FALSE;
    pet_input.double_click=FALSE;
    if (GetCapture()==hwnd) ReleaseCapture();
}

static void pet_show_time(HWND hwnd)
{
    if (!IsWindowVisible(hwnd)) return;
    SYSTEMTIME time;
    GetLocalTime(&time);
    swprintf_s(pet_time,_countof(pet_time),L"现在 %02d:%02d",(int)time.wHour,(int)time.wMinute);
    pet_time_until=GetTickCount64()+PET_BUBBLE_MS;
    pet_reminder_until=0;
    InvalidateRect(hwnd,NULL,FALSE);
}

static BOOL pet_reminder_due(ULONGLONG now,DWORD idle)
{
    return pet_reminders && !pet_input.pressed && !pet_input.click_at && !pet_input.menu_open &&
        !view.busy && now>=pet_time_until && now>=pet_hint_until &&
        now-pet_since>=PET_IDLE_MS && idle>=PET_IDLE_MS &&
        now>=pet_next_reminder_at;
}

static void pet_tick(void)
{
    ULONGLONG now=GetTickCount64();
    LASTINPUTINFO input={0};
    input.cbSize=sizeof(input);
    if (GetLastInputInfo(&input) && pet_reminder_due(now,GetTickCount()-input.dwTime)) {
        static const wchar_t *const reminders[]={L"喝口水吧",L"起来活动一下"};
        pet_reminder=reminders[pet_reminder_index++ % _countof(reminders)];
        pet_reminder_until=now+PET_BUBBLE_MS;
        pet_next_reminder_at=now+PET_REMINDER_GAP_MS;
    }
    InvalidateRect(pet,NULL,FALSE);
}

static const wchar_t *pet_bubble(ULONGLONG now)
{
    if (pet_input.dragging || pet_input.menu_open) return NULL;
    if (now<pet_time_until) return pet_time;
    if (view.busy) return L"小蓝正在回复…";
    if (now<pet_hint_until) return L"单击查时间 · 双击聊天";
    if (pet_reminders && now<pet_reminder_until) return pet_reminder;
    return NULL;
}

static POINT pet_mouse_point(HWND hwnd,LPARAM l)
{
    POINT point={GET_X_LPARAM(l),GET_Y_LPARAM(l)};
    ClientToScreen(hwnd,&point);
    return point;
}

static void pet_move_with_pointer(HWND hwnd,POINT cursor,BOOL dock)
{
    RECT work;
    if (!pet_work_area(MonitorFromPoint(cursor,MONITOR_DEFAULTTONEAREST),&work)) return;
    POINT pos={cursor.x-pet_input.grab.x,cursor.y-pet_input.grab.y};
    move_pet(hwnd,&work,pos,dock);
}

static BOOL pet_drag_threshold(POINT cursor)
{
    return abs(cursor.x-pet_input.start.x)>max(4,GetSystemMetrics(SM_CXDRAG)/2) ||
           abs(cursor.y-pet_input.start.y)>max(4,GetSystemMetrics(SM_CYDRAG)/2);
}

enum { PET_CHAT=1, PET_TIME, PET_RESET, PET_REMINDERS, PET_EXIT };

static void pet_menu_command(HWND hwnd,int action)
{
    switch (action) {
    case PET_CHAT: to_chat(); break;
    case PET_TIME: pet_show_time(hwnd); break;
    case PET_RESET: reset_pet(hwnd); break;
    case PET_REMINDERS:
        pet_reminders=!pet_reminders;
        pet_reminder_until=0;
        InvalidateRect(hwnd,NULL,FALSE);
        break;
    case PET_EXIT: PostMessageW(chat,WM_CLOSE,0,0); break;
    }
}

static void pet_menu(HWND hwnd,POINT point)
{
    pet_cancel_input(hwnd);
    HMENU menu=CreatePopupMenu();
    if (!menu) return;
    pet_input.menu_open=TRUE;
    pet_reminder_until=0;
    InvalidateRect(hwnd,NULL,FALSE);
    AppendMenuW(menu,MF_STRING,PET_CHAT,L"和小蓝聊天");
    AppendMenuW(menu,MF_STRING,PET_TIME,L"查看时间");
    AppendMenuW(menu,MF_STRING,PET_RESET,L"回到右下角");
    AppendMenuW(menu,MF_STRING | (pet_reminders ? MF_CHECKED : MF_UNCHECKED),
                PET_REMINDERS,L"空闲提醒");
    AppendMenuW(menu,MF_SEPARATOR,0,NULL);
    AppendMenuW(menu,MF_STRING,PET_EXIT,L"退出精灵");
    SetForegroundWindow(hwnd);
    int action=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,point.x,point.y,0,hwnd,NULL);
    PostMessageW(hwnd,WM_NULL,0,0);
    DestroyMenu(menu);
    pet_input.menu_open=FALSE;
    pet_menu_command(hwnd,action);
    InvalidateRect(hwnd,NULL,FALSE);
}

static LRESULT CALLBACK pet_proc(HWND hwnd,UINT msg,WPARAM w,LPARAM l)
{
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc=BeginPaint(hwnd,&ps);
        View_Pet(dc,pet_bubble(GetTickCount64()));
        EndPaint(hwnd,&ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        pet_cancel_click(hwnd);
        pet_reminder_until=0;
        pet_input.grab=(POINT){GET_X_LPARAM(l),GET_Y_LPARAM(l)};
        pet_input.start=pet_mouse_point(hwnd,l);
        pet_input.double_click=msg==WM_LBUTTONDBLCLK;
        pet_input.dragging=FALSE;
        pet_input.pressed=TRUE;
        SetCapture(hwnd);
        return 0;
    case WM_MOUSEMOVE:
        if (pet_input.pressed && GetCapture()==hwnd && (w & MK_LBUTTON)) {
            POINT cursor=pet_mouse_point(hwnd,l);
            if (!pet_input.dragging && pet_drag_threshold(cursor)) {
                pet_input.dragging=TRUE;
                SetForegroundWindow(hwnd);
            }
            if (pet_input.dragging) pet_move_with_pointer(hwnd,cursor,FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (pet_input.pressed && GetCapture()==hwnd) {
            POINT cursor=pet_mouse_point(hwnd,l);
            BOOL dragging=pet_input.dragging || pet_drag_threshold(cursor);
            BOOL double_click=pet_input.double_click;
            pet_cancel_input(hwnd);
            if (dragging) pet_move_with_pointer(hwnd,cursor,TRUE);
            else if (double_click) to_chat();
            else {
                UINT delay=GetDoubleClickTime();
                pet_input.click_at=GetTickCount64()+delay;
                if (!SetTimer(hwnd,PET_CLICK_TIMER,delay,NULL)) pet_input.click_at=0;
            }
            InvalidateRect(hwnd,NULL,FALSE);
        }
        return 0;
    case WM_TIMER:
        if (w==PET_CLICK_TIMER) {
            if (pet_input.click_at && GetTickCount64()>=pet_input.click_at) {
                pet_cancel_click(hwnd);
                if (!pet_input.pressed && !pet_input.menu_open) pet_show_time(hwnd);
            }
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        if (pet_input.pressed && (HWND)l!=hwnd) pet_cancel_input(hwnd);
        return 0;
    case WM_CANCELMODE:
        pet_cancel_input(hwnd);
        return 0;
    case WM_SHOWWINDOW:
        if (!w) pet_cancel_input(hwnd);
        break;
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
        constrain_pet(hwnd);
        return 0;
    case WM_RBUTTONUP:
        pet_menu(hwnd,pet_mouse_point(hwnd,l));
        return 0;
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
    wc.style=CS_DBLCLKS;
    if (!RegisterClassW(&wc)) return FALSE;

    DWORD style=WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX|WS_CLIPCHILDREN;
    RECT r={0,0,VIEW_W,VIEW_H}, work;
    AdjustWindowRect(&r,style,FALSE);
    int width=r.right-r.left, height=r.bottom-r.top;
    SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    chat=CreateWindowW(chat_class,L"AI 桌面精灵 · 小蓝 v1.5.3",style,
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
static BOOL check_pet_position_and_reminders(void)
{
    const RECT work={-1280,32,-16,1024};
    POINT wanted={-2000,780};
    POINT pos=pet_position(&work,PET_W,PET_H,wanted,TRUE);
    if (pos.x!=work.left+PET_EDGE_INSET || pos.y!=work.bottom-PET_H) return FALSE;
    wanted=(POINT){-100,140};
    pos=pet_position(&work,PET_W,PET_H,wanted,TRUE);
    if (pos.x!=work.right-PET_W-PET_EDGE_INSET || pos.y!=140) return FALSE;
    wanted=(POINT){-100,0};
    pos=pet_position(&work,PET_W,PET_H,wanted,FALSE);
    if (pos.x!=work.right-PET_W || pos.y!=work.top) return FALSE;

    const ULONGLONG now=GetTickCount64()+PET_IDLE_MS+1000;
    pet_since=now-PET_IDLE_MS;
    if (pet_reminder_due(now,PET_IDLE_MS-1) || !pet_reminder_due(now,PET_IDLE_MS))
        return FALSE;
    pet_next_reminder_at=now+PET_REMINDER_GAP_MS;
    if (pet_reminder_due(pet_next_reminder_at-1,PET_IDLE_MS) ||
        !pet_reminder_due(pet_next_reminder_at,PET_IDLE_MS)) return FALSE;
    pet_reminders=FALSE;
    if (pet_reminder_due(pet_next_reminder_at,PET_IDLE_MS)) return FALSE;
    pet_reminders=TRUE;
    pet_next_reminder_at=0;
    return TRUE;
}

static int check_pet_ui(void)
{
    const LPARAM hit=MAKELPARAM(100,100);
    const wchar_t *draft=L"这句还没发送";
    int rounds=history.count, bubbles=view.count;
    SetWindowTextW(edit,draft);
    to_pet();
    UpdateWindow(pet);
    if (!IsWindowVisible(pet) || IsWindowVisible(chat)) return 18;

    SendMessageW(pet,WM_LBUTTONDOWN,MK_LBUTTON,hit);
    SendMessageW(pet,WM_LBUTTONUP,0,hit);
    if (!pet_input.click_at || pet_time_until) return 29;
    pet_input.click_at=GetTickCount64();
    SendMessageW(pet,WM_TIMER,PET_CLICK_TIMER,0);
    if (pet_input.click_at || GetTickCount64()>=pet_time_until ||
        wcsncmp(pet_time,L"现在 ",3) || IsWindowVisible(chat) || !IsWindowVisible(pet))
        return 30;

    pet_time_until=0;
    SendMessageW(pet,WM_LBUTTONDOWN,MK_LBUTTON,hit);
    SendMessageW(pet,WM_CANCELMODE,0,0);
    SendMessageW(pet,WM_LBUTTONUP,0,hit);
    if (pet_input.pressed || pet_input.click_at) return 31;

    RECT work,bounds;
    GetWindowRect(pet,&bounds);
    if (!pet_work_area(MonitorFromWindow(pet,MONITOR_DEFAULTTONEAREST),&work)) return 32;
    POINT drop={work.left+30,work.top+150};
    ScreenToClient(pet,&drop);
    SendMessageW(pet,WM_LBUTTONDOWN,MK_LBUTTON,hit);
    SendMessageW(pet,WM_LBUTTONUP,0,MAKELPARAM(drop.x,drop.y));
    GetWindowRect(pet,&bounds);
    if (bounds.left!=work.left+PET_EDGE_INSET || bounds.top!=work.top+50 ||
        pet_input.click_at || pet_time_until || IsWindowVisible(chat)) return 32;

    pet_menu_command(pet,PET_RESET);
    GetWindowRect(pet,&bounds);
    if (bounds.right!=work.right-PET_EDGE_INSET || bounds.bottom!=work.bottom-PET_EDGE_INSET)
        return 33;
    pet_menu_command(pet,PET_TIME);
    if (GetTickCount64()>=pet_time_until || IsWindowVisible(chat)) return 34;

    pet_time_until=0;
    SendMessageW(pet,WM_LBUTTONDOWN,MK_LBUTTON,hit);
    SendMessageW(pet,WM_LBUTTONUP,0,hit);
    if (!pet_input.click_at) return 35;
    SendMessageW(pet,WM_LBUTTONDBLCLK,MK_LBUTTON,hit);
    if (pet_input.click_at || IsWindowVisible(chat)) return 35;
    SendMessageW(pet,WM_LBUTTONUP,0,hit);
    SendMessageW(pet,WM_TIMER,PET_CLICK_TIMER,0);
    wchar_t actual[32];
    GetWindowTextW(edit,actual,_countof(actual));
    if (!IsWindowVisible(chat) || IsWindowVisible(pet) || wcscmp(actual,draft) ||
        view.count!=bubbles || history.count!=rounds || pet_time_until) return 19;
    SetWindowTextW(edit,L"");
    return check_pet_position_and_reminders() ? 0 : 36;
}



/* Exercise the real window message handlers without hitting either service. */
static int check_stream_ui(void)
{
    ChatResult result={0};
    int rounds=history.count;
    result.source_count=1;
    wcscpy_s(result.sources[0].title,SEARCH_TITLE_SIZE,L"微软文档");
    wcscpy_s(result.sources[0].url,SEARCH_URL_SIZE,L"https://learn.microsoft.com/");
    for (int scenario=0;scenario<3;++scenario) {
        add(USER_MSG,L"解释一下指针");
        add(BOT,L"");
        view.busy=TRUE;
        suppress_reply_voice=TRUE;
        WPARAM generation=++chat_generation;
        chat_cancel=CreateEventW(NULL,TRUE,FALSE,NULL);
        HANDLE observed=NULL;
        if (!chat_cancel || !DuplicateHandle(GetCurrentProcess(),chat_cancel,GetCurrentProcess(),
                &observed,0,FALSE,DUPLICATE_SAME_ACCESS)) return 37;
        if (scenario) {
            ToolCall stale={0};
            strcpy_s(stale.name,_countof(stale.name),"get_current_time");
            strcpy_s(stale.arguments,_countof(stale.arguments),"{}");
            SendMessageW(chat,CHAT_PART,generation-1,(LPARAM)L"旧请求迟到的文字。");
            SendMessageW(chat,CHAT_SOURCES,generation-1,(LPARAM)&result);
            SendMessageW(chat,CHAT_DONE,generation-1,(LPARAM)&result);
            char *stale_result=(char *)SendMessageW(chat,CHAT_TOOL,generation-1,(LPARAM)&stale);
            if (stale_result || !view.busy || *view.items[view.count-1].text ||
                view.items[view.count-1].source_count || view.items[view.count-1].note[0]) {
                free(stale_result);
                CloseHandle(observed);
                stop_generation();
                return 48;
            }
            SendMessageW(chat,CHAT_SOURCES,generation,(LPARAM)&result);
            SendMessageW(chat,CHAT_PART,generation,(LPARAM)L"指针保存地址。");
            SendMessageW(chat,CHAT_PART,generation,(LPARAM)L"第二句。");
        }
        if (scenario==2) {
            wcscpy_s(result.error,_countof(result.error),L"回复不完整，请重试。");
            SendMessageW(chat,CHAT_DONE,generation,(LPARAM)&result);
        } else {
            SetWindowTextW(edit,L"未发送草稿");
            SendMessageW(chat,WM_LBUTTONUP,0,MAKELPARAM(835,534));
        }
        DWORD signalled=WaitForSingleObject(observed,0);
        CloseHandle(observed);
        if (view.busy || chat_cancel || history.count!=rounds ||
            signalled!=(scenario==2 ? WAIT_TIMEOUT : WAIT_OBJECT_0)) return 38;

        SendMessageW(chat,CHAT_PART,generation,(LPARAM)L"迟到的内容。");
        SendMessageW(chat,CHAT_SOURCES,generation,(LPARAM)&result);
        SendMessageW(chat,CHAT_DONE,generation,(LPARAM)&result);
        Bubble *reply=&view.items[view.count-1];
        if (wcscmp(reply->text,scenario ? L"指针保存地址。第二句。" : L"") ||
            wcscmp(reply->note,scenario==2 ? result.error : L"已停止生成") ||
            reply->source_count!=(scenario ? 1 : 0)) return 39;
        wchar_t *copy=copyable_reply(reply);
        BOOL copied=scenario ? copy && wcsstr(copy,L"指针保存地址。第二句。") &&
            wcsstr(copy,L"https://learn.microsoft.com/") && !wcsstr(copy,reply->note) : !copy;
        free(copy);
        if (!copied) return 40;
        if (scenario<2) {
            wchar_t draft[32];
            GetWindowTextW(edit,draft,_countof(draft));
            if (wcscmp(draft,L"未发送草稿")) return 41;
        }
    }
    SetWindowTextW(edit,L"");
    return 0;
}

static BOOL service_test_events(void)
{
    MSG msg;
    while (PeekMessageW(&msg,NULL,0,0,PM_REMOVE)) {
        if (msg.message==WM_QUIT) return FALSE;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    Sleep(10);
    return TRUE;
}

static BOOL wait_for_local_playback(void)
{
    ULONGLONG deadline=GetTickCount64()+18000;
    while (GetTickCount64()<deadline) {
        if (voice_player && wcsstr(view.voice_hint,L"本地播报中")) return TRUE;
        if (!voice_task && !ready_speech.pcm) return FALSE;
        if (!service_test_events()) return FALSE;
    }
    return FALSE;
}

/* This exercise never dispatches a cloud task. Synthetic results emulate the
   errors, while the local queue uses the real SAPI and waveOut paths. */
static int check_local_voice(void)
{
    const wchar_t *sample=L"你好，我是小蓝。这句话由 Windows 本地语音朗读。";
    wchar_t draft[128];
    int before=view.count, rounds=history.count;
    view.has_key=FALSE;
    view.autoplay=FALSE;
    SetWindowTextW(edit,sample);
    text_command(TEXT_READ_DRAFT);
    if (!wait_for_local_playback()) return 50;
    GetWindowTextW(edit,draft,_countof(draft));
    if (wcscmp(draft,sample) || view.count!=before || history.count!=rounds ||
        !manual_speech || !use_local_speech || cloud_speech_due) return 51;
    press_voice_button();
    if (voice_task || voice_player || ready_speech.pcm || !suppress_reply_voice) return 52;

    add(BOT,L"这是一段已有的回复。");
    text_command(TEXT_READ_REPLY);
    if (!wait_for_local_playback()) return 53;
    VoicePlayer *previous=voice_player;
    VoiceResult failed={0};
    VoiceTask *synthetic=(VoiceTask *)&failed;
    wcscpy_s(speech_segment,_countof(speech_segment),L"云端失败后，本地继续播报这一句。");
    voice_task=synthetic;
    speech_task=TRUE;
    speech_task_local=FALSE;
    use_local_speech=FALSE;
    cloud_speech_due=GetTickCount64()+5000;
    SendMessageW(chat,VOICE_DONE,(WPARAM)synthetic,(LPARAM)&failed);
    if (voice_player!=previous || !speech_fell_back || !speech_task_local ||
        wcscmp(speech_segment,L"云端失败后，本地继续播报这一句。")) return 54;

    VoiceTask *retry=voice_task;
    SendMessageW(chat,VOICE_DONE,(WPARAM)synthetic,(LPARAM)&failed);
    if (voice_task!=retry || !wait_for_local_playback()) return 55;
    stop_voice();

    manual_speech=TRUE;
    suppress_reply_voice=FALSE;
    use_local_speech=FALSE;
    wcscpy_s(speech_segment,_countof(speech_segment),L"超过等待时间后，本地接着读。");
    /* A real cancellable local worker stands in for the slow cloud worker.
       It cannot publish a callback synchronously on this window thread. */
    voice_task=Voice_SynthesizeLocal(chat,speech_segment);
    if (!voice_task) return 56;
    VoiceTask *slow=voice_task;
    speech_task=TRUE;
    speech_task_local=FALSE;
    cloud_speech_due=GetTickCount64();
    check_cloud_speech_timeout(cloud_speech_due);
    if (!voice_task || voice_task==slow || !speech_fell_back || cloud_speech_due ||
        !speech_task_local || wcscmp(speech_segment,L"超过等待时间后，本地接着读。")) return 56;
    if (!wait_for_local_playback()) return 57;
    stop_voice();
    return voice_task || voice_player || ready_speech.pcm ? 58 : 0;
}


/* A real TTS request with controlled text arrival, keeping text in flight
   until the first sentence has started playing. */
static int check_stream_voice(void)
{
    if (!view.has_key) return 12;
    view.autoplay=TRUE;
    use_local_speech=FALSE;
    suppress_reply_voice=FALSE;
    add(USER_MSG,L"分句播报测试");
    add(BOT,L"");
    view.busy=TRUE;
    chat_cancel=CreateEventW(NULL,TRUE,FALSE,NULL);
    if (!chat_cancel) return 42;
    WPARAM generation=++chat_generation;
    SendMessageW(chat,CHAT_PART,generation,(LPARAM)L"你好，我是小蓝。");
    ULONGLONG deadline=GetTickCount64()+45000;
    while (!voice_player && voice_task && GetTickCount64()<deadline)
        if (!service_test_events()) return 13;
    if (!voice_player || !view.busy || speech_fell_back) { stop_generation(); return 43; }
    SendMessageW(chat,CHAT_PART,generation,(LPARAM)L"这是第二句。最后一段");
    if (!voice_task || !speech_task) { stop_generation(); return 44; }
    SendMessageW(chat,WM_LBUTTONUP,0,MAKELPARAM(743,534));
    if (!view.busy || voice_task || voice_player || ready_speech.pcm || !suppress_reply_voice) {
        stop_generation();
        return 45;
    }
    SendMessageW(chat,CHAT_PART,generation,(LPARAM)L"仍然能收到。");
    if (voice_task || voice_player ||
        !wcsstr(view.items[view.count-1].text,L"仍然能收到。")) {
        stop_generation();
        return 46;
    }
    SendMessageW(chat,WM_LBUTTONUP,0,MAKELPARAM(835,534));
    return view.busy || voice_task || voice_player || ready_speech.pcm ? 47 : 0;
}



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
    int pet_check=check_pet_ui();
    if (pet_check) return pet_check;
    if (!online && !check_source_rows()) return 22;
    if (!online && !check_transcript_draft()) return 23;
    if (!online && !Ai_CheckSettings(chat)) return 27;
    return online ? 0 : check_stream_ui();
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE prev,PWSTR args,int show)
{
    (void)prev; (void)show;
    Action_InitDefaults();
    if (!wcscmp(args,L"--self-test")) return RunChecks();
    if (GetSystemMetrics(SM_CYSCREEN)<720 || GetSystemMetrics(SM_CXSCREEN)<960) SetProcessDPIAware();
    BOOL stream_deepseek=!wcscmp(args,L"--stream-voice-test-deepseek");
    BOOL stream_glm=!wcscmp(args,L"--stream-voice-test-glm");
    BOOL stream_voice_test=stream_deepseek || stream_glm;
    BOOL force_deepseek = stream_deepseek || !wcscmp(args,L"--search-test-deepseek") || !wcscmp(args,L"--voice-test-deepseek");
    BOOL force_glm = stream_glm || !wcscmp(args,L"--search-test-glm") || !wcscmp(args,L"--voice-test-glm");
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
    BOOL search_test = !wcscmp(args,L"--search-test") ||
        !wcscmp(args,L"--search-test-deepseek") || !wcscmp(args,L"--search-test-glm");
    BOOL online_test = search_test || !wcscmp(args,L"--online-test");
    BOOL local_voice_test=!wcscmp(args,L"--local-voice-test");
    BOOL test_mode = local_voice_test || stream_voice_test || online_test || !wcscmp(args,L"--ui-test");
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
    speech_local_only=Voice_LocalOnly();
    reset_view();
    to_chat();
    if (local_voice_test) {
        int result=check_local_voice();
        const wchar_t *hint=view.voice_hint;
        if (result && *hint) {
            HANDLE output=GetStdHandle(STD_ERROR_HANDLE);
            char *message=encode_utf8(hint);
            if (message && output && output!=INVALID_HANDLE_VALUE) {
                DWORD written;
                WriteFile(output,message,(DWORD)strlen(message),&written,NULL);
            }
            free(message);
        }
        stop_voice();
        return result;
    }
    if (stream_voice_test) return check_stream_voice();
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
