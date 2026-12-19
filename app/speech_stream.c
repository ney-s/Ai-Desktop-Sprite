#include "speech_stream.h"
#include <wchar.h>
#include <wctype.h>

void SpeechStream_Append(SpeechStream *stream,const wchar_t *part)
{
    if (stream->finished || stream->limited) return;
    size_t length=wcslen(part);
    size_t room=SPEECH_REPLY_LIMIT-stream->length;
    size_t count=min(room,length);
    if (count && count<length && IS_HIGH_SURROGATE(part[count-1])) --count;
    memcpy(stream->text+stream->length,part,count*sizeof(*part));
    stream->length+=count;
    stream->text[stream->length]=0;
    stream->limited=count<length;
}

/* A prefix at the end of a network chunk can still turn into a URL. */
static int url_prefix(const wchar_t *p,size_t remaining,BOOL final)
{
    static const wchar_t *const prefixes[]={L"https://",L"http://"};
    for (size_t i=0;i<_countof(prefixes);++i) {
        size_t length=wcslen(prefixes[i]);
        if (!_wcsnicmp(p,prefixes[i],min(length,remaining))) {
            if (remaining>=length) return (int)length;
            if (!final) return -1;
        }
    }
    return 0;
}

static BOOL url_end(wchar_t ch)
{
    return iswspace(ch) || wcschr(L")]>，。；！？）\"",ch)!=NULL;
}

static BOOL content_char(wchar_t ch)
{
    return !iswspace(ch) && !iswpunct(ch) &&
        !wcschr(L"，。；！？、：“”‘’（）【】《》…",ch);
}

static BOOL sentence_end(const SpeechStream *stream,size_t i,BOOL final,BOOL *wait)
{
    wchar_t ch=stream->text[i];
    if (wcschr(L"。！？；!?\r\n",ch)) return TRUE;
    if (ch!=L'.') return FALSE;
    if (i+1==stream->length && !final) { *wait=TRUE; return FALSE; }
    wchar_t before=i ? stream->text[i-1] : 0;
    wchar_t after=stream->text[i+1];
    /* Keep decimal numbers and periods inside words such as e.g. together. */
    return !((before>=L'0' && before<=L'9' && after>=L'0' && after<=L'9') ||
             (((before>=L'a' && before<=L'z') || (before>=L'A' && before<=L'Z')) &&
              ((after>=L'a' && after<=L'z') || (after>=L'A' && after<=L'Z'))));
}

BOOL SpeechStream_Next(SpeechStream *stream,wchar_t segment[SPEECH_SEGMENT_LIMIT+1])
{
    BOOL final=stream->finished || stream->limited;
    size_t i=stream->position, used=0, split_at=0, split_used=0;
    BOOL fenced=stream->fenced, inline_code=stream->inline_code, split_inline=FALSE;
    BOOL meaningful=FALSE, split_meaningful=FALSE, boundary=FALSE;
    while (i<stream->length) {
        const wchar_t *p=stream->text+i;
        size_t remaining=stream->length-i;
        wchar_t ch=*p;
        if (ch==L'\x60') {
            size_t count=1;
            while (count<remaining && p[count]==L'\x60') ++count;
            if (count==remaining && count<3 && !final) break;
            if (count>=3) { fenced=!fenced; inline_code=FALSE; }
            else if (!fenced) inline_code=!inline_code;
            i+=count;
            if (fenced && used && !iswspace(segment[used-1]) && used<SPEECH_SEGMENT_LIMIT)
                segment[used++]=L' ';
            continue;
        }
        if (fenced) { ++i; continue; }
        if (ch==L'h' || ch==L'H') {
            int prefix=url_prefix(p,remaining,final);
            if (prefix<0) break;
            if (prefix) {
                size_t end=i+(size_t)prefix;
                while (end<stream->length && !url_end(stream->text[end])) ++end;
                if (end==stream->length && !final) break;
                i=end;
                continue;
            }
        }
        BOOL wait=FALSE;
        BOOL end=!inline_code && sentence_end(stream,i,final,&wait);
        if (wait) break;

        size_t units=IS_HIGH_SURROGATE(ch) && remaining>1 && IS_LOW_SURROGATE(p[1]) ? 2u : 1u;
        if (used+units>SPEECH_SEGMENT_LIMIT) {
            if (split_at && split_meaningful) {
                i=split_at;
                used=split_used;
                inline_code=split_inline;
            }
            boundary=TRUE;
            break;
        }
        if (used || (!iswspace(ch) && (meaningful || content_char(ch))))
            for (size_t j=0;j<units;++j) segment[used++]=p[j];
        if (content_char(ch)) meaningful=TRUE;
        i+=units;
        if (end && meaningful) { boundary=TRUE; break; }
        if (!fenced && used>=SPEECH_SEGMENT_LIMIT*3/4 &&
            (iswspace(ch) || ch==L'，' || ch==L',' || ch==L'、')) {
            split_at=i;
            split_used=used;
            split_inline=inline_code;
            split_meaningful=meaningful;
        }
    }

    if (!boundary && !(final && i==stream->length)) {
        if (!used) {
            stream->position=i;
            stream->fenced=fenced;
            stream->inline_code=inline_code;
        }
        segment[0]=0;
        return FALSE;
    }
    stream->position=i;
    stream->fenced=fenced;
    stream->inline_code=inline_code;
    while (used && iswspace(segment[used-1])) --used;
    segment[used]=0;
    return meaningful && used>0;
}

BOOL SpeechStream_Test(void)
{
    SpeechStream stream={0};
    wchar_t out[SPEECH_SEGMENT_LIMIT+1];
    SpeechStream_Append(&stream,L"这是第一句。数值是3.");
    if (!SpeechStream_Next(&stream,out) || wcscmp(out,L"这是第一句。") ||
        SpeechStream_Next(&stream,out)) return FALSE;
    SpeechStream_Append(&stream,L"14。\x60\x60");
    if (!SpeechStream_Next(&stream,out) || wcscmp(out,L"数值是3.14。")) return FALSE;
    if (SpeechStream_Next(&stream,out)) return FALSE;
    SpeechStream_Append(&stream,L"\x60\ncode();\n\x60\x60\x60\n见 htt");
    if (SpeechStream_Next(&stream,out)) return FALSE;
    SpeechStream_Append(&stream,L"ps://example.com/a?x=1。最后");
    if (!SpeechStream_Next(&stream,out) || wcscmp(out,L"见 。")) return FALSE;
    if (SpeechStream_Next(&stream,out)) return FALSE;
    stream.finished=TRUE;
    if (!SpeechStream_Next(&stream,out) || wcscmp(out,L"最后") ||
        SpeechStream_Next(&stream,out)) return FALSE;

    ZeroMemory(&stream,sizeof(stream));
    wchar_t long_text[240];
    wmemset(long_text,L'字',_countof(long_text)-1);
    long_text[139]=L'，';
    long_text[239]=0;
    SpeechStream_Append(&stream,long_text);
    if (!SpeechStream_Next(&stream,out) || wcslen(out)!=140 || out[139]!=L'，') return FALSE;
    stream.finished=TRUE;
    if (!SpeechStream_Next(&stream,out) || wcslen(out)!=99) return FALSE;

    ZeroMemory(&stream,sizeof(stream));
    wmemset(long_text,L'字',_countof(long_text)-1);
    long_text[179]=(wchar_t)0xd83d;
    long_text[180]=(wchar_t)0xde03;
    SpeechStream_Append(&stream,long_text);
    if (!SpeechStream_Next(&stream,out) || wcslen(out)!=179) return FALSE;
    stream.finished=TRUE;
    if (!SpeechStream_Next(&stream,out) || !IS_HIGH_SURROGATE(out[0]) ||
        !IS_LOW_SURROGATE(out[1])) return FALSE;
    return !SpeechStream_Next(&stream,out);
}
