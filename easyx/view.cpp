/* EasyX 离屏图形层。两个 Win32 窗口共用绘图代码，消息循环在 app/main.c。 */
#pragma warning(push)
#pragma warning(disable:4201)  // EasyX 的 ExMessage 匿名联合
#include <graphics.h>
#pragma warning(pop)
#include <math.h>
#include <stdio.h>
#include "view.h"

static const COLORREF ink = RGB(28,45,76), muted = RGB(90,109,137);
static const COLORREF blue = RGB(51,91,216), paper = RGB(248,250,255);
static const COLORREF white = RGB(255,255,255), edge = RGB(216,226,244);
static const RECT buttons[BTN_COUNT] = {
    {0,0,0,0}, {806,510,882,562}, {781,17,894,52}, {654,17,769,52},
    {20,332,198,376}, {20,384,198,428}, {20,436,198,480}, {20,488,198,532},
    {751,581,899,610}, {527,17,643,52}, {700,510,794,562},
    {615,581,744,610}, {414,17,517,52}, {248,382,559,440}, {573,382,884,440}
};
static const wchar_t *labels[] = {L"",L"发送",L"新对话",L"桌宠模式",
    L"查看时间",L"打开计算器",L"打开记事本",L"更多指令",L"复制最近回复",L"联网搜索",L"语音输入",L"自动播报",L"AI 设置"};

int View_Hit(int x, int y)
{
    POINT p = {x,y};
    for (int i=1; i<BTN_COUNT; ++i) if (PtInRect(buttons+i, p)) return i;
    return BTN_NONE;
}

const SearchSource *View_SourceAt(const View *v, int x, int y)
{
    POINT point = {x,y};
    for (int i = 0; i < v->count; ++i) {
        const Bubble *bubble = &v->items[i];
        for (int j = 0; j < bubble->source_count; ++j)
            if (PtInRect(&bubble->source_rows[j],point)) return &bubble->sources[j];
    }
    return nullptr;
}

static void box(int x,int y,int w,int h,int r,COLORREF c)
{
    setfillcolor(c);
    solidroundrect(x,y,x+w-1,y+h-1,r*2,r*2);
}

static void font(int size,COLORREF color,int weight=400)
{
    settextstyle(-size,0,L"Microsoft YaHei UI",0,0,weight,false,false,false,
        DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH);
    settextcolor(color);
    setbkmode(TRANSPARENT);
}

static void label(int x, int y, const wchar_t *s, int size, COLORREF color, int weight=400)
{
    font(size,color,weight);
    outtextxy(x,y,s);
}

static void star(int x,int y,int r,COLORREF color)
{
    POINT p[]={{x,y-r},{x+r/3,y-r/3},{x+r,y},{x+r/3,y+r/3},
        {x,y+r},{x-r/3,y+r/3},{x-r,y},{x-r/3,y-r/3}};
    setfillcolor(color);
    solidpolygon(p,8);
}

static void icon(int type, int x, int y)
{
    setlinecolor(blue);
    setlinestyle(PS_SOLID,2);
    if(type==BTN_TIME) {
        circle(x,y,9); line(x,y-5,x,y); line(x,y,x+4,y+2);
    } else if(type==BTN_CALC) {
        roundrect(x-8,y-10,x+8,y+10,5,5);
        line(x-4,y-5,x+4,y-5);
        setfillcolor(blue);
        for(int j=0;j<2;++j) for(int i=-1;i<=1;++i) solidcircle(x+i*4,y+j*5,1);
    } else if(type==BTN_NOTE) {
        roundrect(x-8,y-9,x+8,y+9,4,4);
        for(int i=-1;i<=1;++i) line(x-4,y+i*4,x+4,y+i*4);
    } else if(type==BTN_HELP) {
        line(x-8,y-4,x-3,y); line(x-3,y,x-8,y+4); line(x,y+5,x+7,y+5);
    }
}

/* 桌宠与聊天头像复用同一组人形、呼吸和眨眼帧。 */
#define BODY_CX 109
static void DrawIdleSprite(ULONGLONG elapsed_ms)
{
    /* 8 帧循环：每 120ms 换一帧，约 0.96 秒一个呼吸周期 */
    static const int bob[8]  = { 0, -1, -2, -3, -2, -1, 0, 1 };
    static const int grow[8] = { 0,  0,  1,  2,  2,  1, 1, 0 };

    int frame = (int)((elapsed_ms / 120) % 8);
    int g = grow[frame] / 2;
    int blink = ((elapsed_ms + 1200) % 3600) < 150;
    int look  = (int)(sinf(elapsed_ms / 900.0f) * 2.0f);

    COLORREF skin  = RGB(255, 224, 200);
    COLORREF hair  = RGB(76, 132, 205);
    COLORREF shirt = RGB(122, 205, 255);
    COLORREF pants = RGB(86, 150, 218);
    COLORREF shoe  = RGB(52, 80, 120);
    COLORREF outline   = RGB(52, 62, 92);
    COLORREF blush = RGB(255, 168, 190);

    int cx = BODY_CX;
    int dy = bob[frame];
    int head_cy = 120 + dy;
    int head_r = 40 + g;
    int hair_r = head_r + 5;
    int body_top = head_cy + 38;
    int body_bottom = body_top + 72;
    int body_left = cx - 34 - g;
    int body_right = cx + 34 + g;

    /* --- 腿和鞋（先画，上半部分会被身体盖住） --- */
    setfillcolor(pants);
    solidroundrect(cx - 18, body_bottom - 4, cx - 4, body_bottom + 22, 12, 12);
    solidroundrect(cx + 4, body_bottom - 4, cx + 18, body_bottom + 22, 12, 12);

    setfillcolor(shoe);
    solidellipse(cx - 22, body_bottom + 16, cx - 2, body_bottom + 30);
    solidellipse(cx + 2, body_bottom + 16, cx + 22, body_bottom + 30);

    /* --- 手臂 --- */
    setfillcolor(shirt);
    solidroundrect(body_left - 14, body_top + 8,
                   body_left + 4, body_top + 50, 18, 18);
    solidroundrect(body_right - 4, body_top + 8,
                   body_right + 14, body_top + 50, 18, 18);

    setfillcolor(skin);
    solidcircle(body_left - 5, body_top + 56, 7);
    solidcircle(body_right + 5, body_top + 56, 7);

    /* --- 身体 --- */
    setfillcolor(shirt);
    solidroundrect(body_left, body_top, body_right, body_bottom, 26, 26);

    setfillcolor(RGB(190, 235, 255));
    solidellipse(cx - 16, body_top + 2, cx + 16, body_top + 14);

    box(cx-18,body_top+39,36,20,8,RGB(96,178,239));
    star(cx,body_top+28,9,white);
    star(cx+10,body_top+21,4,RGB(255,223,112));

    /* --- 头发（后层） --- */
    setfillcolor(hair);
    solidcircle(cx, head_cy - 6, hair_r);

    /* --- 脸 --- */
    setfillcolor(skin);
    solidellipse(cx - head_r, head_cy - head_r + 12,
                 cx + head_r, head_cy + head_r);

    /* 两侧头发 */
    setfillcolor(hair);
    solidellipse(cx - hair_r, head_cy - 12, cx - head_r + 4, head_cy + 28);
    solidellipse(cx + head_r - 4, head_cy - 12, cx + hair_r, head_cy + 28);

    solidellipse(cx-38,head_cy-34,cx+4,head_cy-18);
    solidellipse(cx-4,head_cy-34,cx+31,head_cy-20);
    setfillcolor(RGB(111,171,232));
    solidellipse(cx-20,head_cy-39,cx-7,head_cy-35);
    solidellipse(cx-5,head_cy-40,cx+3,head_cy-36);

    /* 发夹 */
    setfillcolor(RGB(255, 214, 92));
    star(cx + 30, head_cy - 30, 9, RGB(255,214,92));

    /* --- 眼睛 --- */
    if (blink) {
        setlinecolor(outline);
        setlinestyle(PS_SOLID, 3);
        line(cx - 22, head_cy + 2, cx - 8, head_cy + 2);
        line(cx + 8, head_cy + 2, cx + 22, head_cy + 2);
    } else {
        setfillcolor(RGB(255, 255, 255));
        solidellipse(cx - 24, head_cy - 10, cx - 8, head_cy + 10);
        solidellipse(cx + 8, head_cy - 10, cx + 24, head_cy + 10);

        setfillcolor(outline);
        solidcircle(cx - 15 + look, head_cy + 1, 5);
        solidcircle(cx + 15 + look, head_cy + 1, 5);

        setfillcolor(RGB(255, 255, 255));
        solidcircle(cx - 17 + look, head_cy - 2, 2);
        solidcircle(cx + 13 + look, head_cy - 2, 2);
    }

    /* --- 腮红 --- */
    setfillcolor(blush);
    solidellipse(cx - 36, head_cy + 12, cx - 24, head_cy + 22);
    solidellipse(cx + 24, head_cy + 12, cx + 36, head_cy + 22);

    /* --- 微笑 --- */
    setlinecolor(outline);
    setlinestyle(PS_SOLID, 3);
    line(cx - 8, head_cy + 18, cx, head_cy + 25);
    line(cx, head_cy + 25, cx + 8, head_cy + 18);
}



static void draw_buttons(const View *v)
{
    for (int i=1; i<=BTN_SETTINGS; ++i) {
        const RECT &r = buttons[i];
        int x = r.left, y = r.top, w=r.right-x, h=r.bottom-y;
        bool hot=v->hover==i, disabled=v->busy && i!=BTN_PET && i!=BTN_SETTINGS && i!=BTN_NEW;
        COLORREF color = disabled ? RGB(140,153,176) : ink;
        const wchar_t *s=labels[i];
        if (i==BTN_SEND) {
            disabled = !v->busy && (v->voice_phase==VOICE_RECORDING ||
                v->voice_phase==VOICE_FINISHING || v->voice_phase==VOICE_ASR ||
                v->voice_phase==VOICE_STOPPING);
            if (v->busy) s=L"停止生成";
            else if (disabled) s=L"等待中";
            COLORREF fill=v->busy ? (hot ? RGB(147,48,58) : RGB(172,57,69)) :
                (disabled ? RGB(139,161,218) : hot ? RGB(35,68,189) : blue);
            box(x,y,w,h,13,fill);
            color=white;
        } else if (i==BTN_SEARCH) {
            disabled = disabled || !v->has_key;
            bool enabled = v->web_search && v->has_key;
            s = enabled ? L"联网搜索 · 开" : L"联网搜索 · 关";
            box(x,y,w,h,10,enabled ? blue : hot && !disabled ? RGB(216,229,255) : RGB(233,240,254));
            color = enabled ? white : disabled ? muted : blue;
        } else if (i==BTN_VOICE) {
            bool recording = v->voice_phase==VOICE_RECORDING;
            bool playing = v->voice_phase==VOICE_PLAYING || v->voice_phase==VOICE_TTS;
            bool cancel = v->voice_phase==VOICE_ASR || v->voice_phase==VOICE_FINISHING;
            bool stopping = v->voice_phase==VOICE_STOPPING;
            s = recording ? L"说完" : playing ? L"停止播报" :
                cancel ? L"取消识别" : stopping ? L"正在停止" : L"语音输入";
            disabled = stopping || (v->busy && !playing);
            box(x,y,w,h,12,recording ? RGB(168,52,60) :
                hot && !disabled ? RGB(216,229,255) : RGB(233,240,254));
            color = recording ? white : disabled ? muted : blue;
        } else if (i==BTN_AUTOPLAY) {
            s = v->autoplay ? L"自动播报 · 开" : L"自动播报 · 关";
            box(x,y,w,h,8,v->autoplay ? RGB(222,234,255) :
                hot ? RGB(227,236,252) : RGB(239,244,253));
            color = v->autoplay ? blue : muted;
        } else if (i==BTN_SETTINGS) {
            box(r.left,r.top,r.right-r.left,r.bottom-r.top,10,hot ? RGB(221,232,255) : RGB(233,240,254));
        } else if (i==BTN_COPY) {
            color=hot ? blue : muted;
        } else if (i>=BTN_TIME) {
            box(x,y,w,h,11,hot&&!disabled ? RGB(215,229,255) : white);
            icon(i,x+24,y+h/2);
            label(x+48,y+10,s,17,color,500);
            label(x+w-25,y+8,L"›",20,muted);
            continue;
        } else {
            box(x,y,w,h,10,hot ? RGB(216,229,255) : RGB(233,240,254));
            color=disabled ? muted : blue;
        }
        font(i==BTN_COPY || i==BTN_AUTOPLAY ? 15:17,color,500);
        outtextxy(x+(w-textwidth(s))/2,y+(h-textheight(s))/2,s);
    }
}

static void sidebar(const View *v)
{
    setfillcolor(RGB(233,241,255)); solidrectangle(0,0,217,VIEW_H);
    box(22,20,32,32,10,blue);
    star(38,36,10,white);
    label(65,24,L"AI 桌面精灵",19,ink,700);
    setfillcolor(RGB(216,231,255)); solidcircle(109,168,84);
    setlinecolor(white); setlinestyle(PS_SOLID,2); circle(109,168,77);
    star(45,111,11,RGB(255,180,64)); star(175,187,9,white);
    star(166,98,7,blue);
    setfillcolor(RGB(197,215,246)); solidellipse(65,254,153,265);
    DrawIdleSprite(GetTickCount64());
    label(22,296,L"本机工具",16,muted,600);
    setfillcolor(v->has_key ? RGB(19,162,127) : RGB(214,137,29)); solidcircle(28,571,5);
    label(42,560,v->has_key ? v->provider_name : L"本地模式",18,ink,600);
    label(22,586,v->has_key ? v->model_name : L"未设置 API Key",15,muted);
}

/* 按像素宽度分行，长英文和 UTF-16 代理对也能正常显示。 */
static void layout_text(HDC dc, Bubble *b, int x, int y, bool draw)
{
    const wchar_t *p=b->text && b->text[0] ? b->text : b->note[0] ? L"" : L"正在思考…";
    int rows=0, widest=0;
    while (*p) {
        int len=(int)wcscspn(p,L"\r\n");
        if (!len) ++rows;
        while (len>0) {
            int fit=0;
            SIZE px={};
            GetTextExtentExPointW(dc,p,min(len,540),524,&fit,NULL,&px);
            if (fit<1) fit=1;
            if (fit<len && IS_HIGH_SURROGATE(p[fit-1])) fit=fit>1 ? fit-1 : 2;
            GetTextExtentPoint32W(dc,p,fit,&px);
            widest=max(widest,(int)px.cx);
            if (draw && y+rows*26>=44 && y+rows*26<485)
                TextOutW(dc,x,y+rows*26,p,fit);
            ++rows;
            len-=fit;
            p+=fit;
        }
        if (*p==L'\r') ++p;
        if (*p==L'\n') ++p;
    }
    if (!draw) {
        b->width=widest+32;
        b->text_height=rows*26+19;
    }
}

static const int source_heading_height = 27;
static int source_row_height(const SearchSource *source)
{
    return source->snippet[0] ? 74 : 31;
}
static const RECT chat_clip = {230,72,912,481};

static int reply_note(HDC dc, const Bubble *b, int x, int y, bool draw)
{
    if (!b->note[0]) return 0;
    font(15,muted,500);
    RECT note={x,y,x+b->width-32,y};
    UINT format=DT_WORDBREAK|DT_NOPREFIX;
    int height=DrawTextW(dc,b->note,-1,&note,format|DT_CALCRECT);
    if (draw && height) {
        RECT bounds={x,y,x+b->width-32,y+height};
        SetTextColor(dc,muted);
        DrawTextW(dc,b->note,-1,&bounds,format);
    }
    return height;
}

static void draw_sources(HDC dc, Bubble *b, int left, int top)
{
    font(16,muted);
    SetTextColor(dc,muted);
    SetBkMode(dc,TRANSPARENT);
    TextOutW(dc,left+16,top,L"网页来源",4);
    int y = top + source_heading_height;
    for (int i = 0; i < b->source_count; ++i) {
        const SearchSource *source = &b->sources[i];
        RECT row = {left+13,y,left+b->width-13,y+source_row_height(source)-3};
        y += source_row_height(source);
        if (!IntersectRect(&b->source_rows[i],&row,&chat_clip)) continue;
        box(row.left,row.top,row.right-row.left,row.bottom-row.top,6,RGB(235,241,254));
        SetTextColor(dc,blue);
        RECT title_bounds = {row.left+8,row.top,row.right-28,row.top+28};
        font(16,blue);
        wchar_t title[SEARCH_TITLE_SIZE+8];
        swprintf_s(title,_countof(title),L"%d. %ls",i+1,
            *source->title ? source->title : L"打开来源网页");
        DrawTextW(dc,title,-1,&title_bounds,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        RECT arrow_bounds = {row.right-26,row.top,row.right-2,row.top+28};
        DrawTextW(dc,L"↗",1,&arrow_bounds,DT_CENTER|DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX);
        if (source->snippet[0]) {
            font(14,muted);
            RECT snippet_bounds={row.left+8,row.top+29,row.right-8,row.bottom-5};
            DrawTextW(dc,source->snippet,-1,&snippet_bounds,
                      DT_WORDBREAK|DT_END_ELLIPSIS|DT_NOPREFIX|DT_EDITCONTROL);
        }
        font(18,ink);
    }
}

static void messages(HDC dc, View *v)
{
    const int area=396;
    font(18,ink);
    int total=0;
    for(int i=0;i<v->count;++i) {
        Bubble *b=&v->items[i];
        ZeroMemory(b->source_rows,sizeof(b->source_rows));
        if (!b->height) {
            font(18,ink);
            layout_text(dc,b,0,0,false);
            b->height=b->text_height;
            if (b->note[0] || b->source_count) b->width=max(420,b->width);
            if (b->note[0]) b->height+=reply_note(dc,b,0,0,false)+6;
            if (b->source_count) {
                b->height+=source_heading_height+9;
                for (int j=0;j<b->source_count;++j)
                    b->height+=source_row_height(&b->sources[j]);
            }
        }
        total+=b->height+15;
    }
    int over=max(0,total-area);
    v->scroll=min(max(0,v->scroll),over);
    int y=84-over+v->scroll;
    int state=SaveDC(dc);
    IntersectClipRect(dc,chat_clip.left,chat_clip.top,chat_clip.right,chat_clip.bottom);
    for(int i=0;i<v->count;++i) {
        Bubble *b=&v->items[i];
        bool user=b->kind==USER_MSG, error=b->kind==ERROR_MSG, local=b->kind==LOCAL_MSG;
        int x=user ? 890-b->width : 248;
        if (y+b->height>72 && y<481) {
            COLORREF bg=user ? blue : error ? RGB(255,235,234) : local ? RGB(224,246,241) : white;
            COLORREF fg=user ? white : error ? RGB(168,48,55) : local ? RGB(21,106,94) : ink;
            box(x-1,y-1,b->width+2,b->height+3,15,user ? blue : edge);
            box(x,y,b->width,b->height,14,bg);
            font(18,fg);
            SetTextColor(dc,fg);
            SetBkMode(dc,TRANSPARENT);
            layout_text(dc,b,x+16,y+11,true);
            int bottom=y+b->text_height;
            if (b->note[0]) {
                int note_y=b->text && *b->text ? bottom-3 : y+9;
                bottom+=reply_note(dc,b,x+16,note_y,true)+6;
            }
            if (b->source_count) draw_sources(dc,b,x,bottom);
        }
        y+=b->height+15;
    }
    RestoreDC(dc,state);
    if (over>0) {
        int h=max(24,area*area/total);
        box(907,79+(area-h)*(over-v->scroll)/over,4,h,2,RGB(189,205,230));
    }
}

void View_Chat(HDC dc, View *v)
{
    static IMAGE frame(VIEW_W,VIEW_H);
    SetWorkingImage(&frame);
    setbkcolor(paper);
    cleardevice();
    sidebar(v);
    label(248,19,L"小蓝",24,ink,700);
    wchar_t status[64];
    swprintf_s(status,64,L"%ls   ·   记忆 %d / 10 轮",
        v->busy ? (v->web_search ? L"检索中" : L"正在回复") :
        v->has_key ? L"AI 对话" : L"本机助手",v->rounds);
    label(250,47,status,13,muted);
    setlinecolor(edge); setlinestyle(PS_SOLID,1); line(246,67,891,67);
    HDC src=GetImageHDC(&frame);
    messages(src,v);
    if (v->count==1 && v->has_key) {
        label(248,349,L"试着问我",15,muted,600);
        const wchar_t *examples[]={L"用例子讲解 C 语言指针",L"帮我安排今天的学习计划"};
        for (int i=0;i<2;++i) {
            int x=248+i*325;
            box(x,382,311,58,13,v->hover==BTN_STUDY+i ? RGB(222,234,255) : RGB(235,241,253));
            label(x+16,399,examples[i],16,ink);
            label(x+271,396,L"↗",20,blue);
        }
    }
    box(245,493,653,85,17,v->focused ? blue : edge);
    box(247,495,649,81,15,white);
    font(15,muted);
    RECT input_hint = {249,581,608,616};
    const wchar_t *hint = *v->voice_hint ? v->voice_hint : L"Enter 发送  ·  Shift + Enter 换行";
    UINT hint_style = *v->voice_hint ? DT_WORDBREAK|DT_EDITCONTROL : DT_VCENTER|DT_SINGLELINE;
    DrawTextW(src,hint,-1,&input_hint,hint_style|DT_END_ELLIPSIS|DT_NOPREFIX);
    draw_buttons(v);
    BitBlt(dc,0,0,VIEW_W,VIEW_H,src,0,0,SRCCOPY);
    SetWorkingImage(NULL);
}

void View_Pet(HDC dc, const wchar_t *message)
{
    static IMAGE pet(PET_W,PET_H);
    SetWorkingImage(&pet);
    setbkcolor(PET_KEY);
    cleardevice();
    setorigin(-9,-12);
    DrawIdleSprite(GetTickCount64());
    setorigin(0,0);
    if (message && *message) {
        box(7,5,186,38,14,white);
        setfillcolor(white);
        const POINT tail[]={{93,40},{107,40},{100,49}};
        solidpolygon(tail,_countof(tail));
        font(16,blue,600);
        outtextxy((PET_W-textwidth(message))/2,15,message);
    }
    BitBlt(dc,0,0,PET_W,PET_H,GetImageHDC(&pet),0,0,SRCCOPY);
    SetWorkingImage(NULL);
}
