/* SAPI runs on the synthesis worker. The public player never owns COM objects. */
#define COBJMACROS
#include <windows.h>
#include <objidl.h>
#include <sapi.h>
#include <stdlib.h>
#include <wchar.h>
#include "voice_sapi.h"

enum { LocalSampleRate=22050, LocalPcmLimit=8*1024*1024 };

static BOOL has_han(const wchar_t *text)
{
    for (; *text; ++text)
        if ((*text>=0x3400 && *text<=0x9fff) || (*text>=0xf900 && *text<=0xfaff))
            return TRUE;
    return FALSE;
}

static HRESULT select_voice(ISpVoice *voice, BOOL chinese)
{
    ISpObjectTokenCategory *category=NULL;
    IEnumSpObjectTokens *tokens=NULL;
    HRESULT hr=CoCreateInstance(&CLSID_SpObjectTokenCategory,NULL,CLSCTX_INPROC_SERVER,
                                &IID_ISpObjectTokenCategory,(void **)&category);
    if (SUCCEEDED(hr)) hr=ISpObjectTokenCategory_SetId(category,SPCAT_VOICES,FALSE);
    if (SUCCEEDED(hr)) {
        /* Restrict this offline path to the legacy Microsoft voices. */
        const wchar_t *required=chinese ? L"Vendor=Microsoft;Language=804" : L"Vendor=Microsoft";
        hr=ISpObjectTokenCategory_EnumTokens(category,required,chinese ? NULL : L"Language=409",&tokens);
    }
    if (SUCCEEDED(hr)) {
        ISpObjectToken *token=NULL;
        ULONG fetched=0;
        hr=IEnumSpObjectTokens_Next(tokens,1,&token,&fetched);
        if (hr==S_OK) {
            hr=ISpVoice_SetVoice(voice,token);
            ISpObjectToken_Release(token);
        } else if (hr==S_FALSE) {
            hr=HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        }
    }
    if (tokens) IEnumSpObjectTokens_Release(tokens);
    if (category) ISpObjectTokenCategory_Release(category);
    return hr;
}

static HRESULT copy_pcm(IStream *source,VoiceResult *result)
{
    STATSTG info={0};
    HRESULT hr=IStream_Stat(source,&info,STATFLAG_NONAME);
    if (FAILED(hr)) return hr;
    if (!info.cbSize.QuadPart || info.cbSize.QuadPart>LocalPcmLimit || (info.cbSize.QuadPart & 1))
        return E_FAIL;
    ULONG count=(ULONG)info.cbSize.QuadPart, got=0;
    char *pcm=malloc(count);
    if (!pcm) return E_OUTOFMEMORY;
    LARGE_INTEGER start={0};
    hr=IStream_Seek(source,start,STREAM_SEEK_SET,NULL);
    if (SUCCEEDED(hr)) hr=IStream_Read(source,pcm,count,&got);
    if (FAILED(hr) || got!=count) { free(pcm); return FAILED(hr) ? hr : E_FAIL; }
    result->pcm=pcm;
    result->pcm_size=count;
    result->sample_rate=LocalSampleRate;
    return S_OK;
}

BOOL Voice_SynthesizeSapi(const wchar_t *text,HANDLE cancel,VoiceResult *result)
{
    if (WaitForSingleObject(cancel,0)==WAIT_OBJECT_0) return FALSE;
    HRESULT hr=CoInitializeEx(NULL,COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        wcscpy_s(result->error,DS_ERROR_SIZE,L"无法初始化 Windows 本地语音。");
        return FALSE;
    }
    ISpVoice *voice=NULL;
    ISpStream *stream=NULL;
    IStream *memory=NULL;
    BOOL chinese=has_han(text);
    hr=CoCreateInstance(&CLSID_SpVoice,NULL,CLSCTX_INPROC_SERVER,&IID_ISpVoice,(void **)&voice);
    if (SUCCEEDED(hr)) hr=select_voice(voice,chinese);
    if (hr==HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
        wcscpy_s(result->error,DS_ERROR_SIZE,chinese ?
            L"未找到中文旧语音，请在 Windows「语音」设置中添加简体中文语音。" :
            L"未找到 Windows 本地语音，请在「语音」设置中添加旧语音。");
    }
    WAVEFORMATEX format={WAVE_FORMAT_PCM,1,LocalSampleRate,LocalSampleRate*2,2,16,0};
    if (SUCCEEDED(hr)) hr=CreateStreamOnHGlobal(NULL,TRUE,&memory);
    if (SUCCEEDED(hr)) hr=CoCreateInstance(&CLSID_SpStream,NULL,CLSCTX_INPROC_SERVER,
                                           &IID_ISpStream,(void **)&stream);
    if (SUCCEEDED(hr)) hr=ISpStream_SetBaseStream(stream,memory,&SPDFID_WaveFormatEx,&format);
    if (SUCCEEDED(hr)) hr=ISpVoice_SetOutput(voice,(IUnknown *)stream,FALSE);
    BOOL stopped=WaitForSingleObject(cancel,0)==WAIT_OBJECT_0;
    if (SUCCEEDED(hr) && !stopped) {
        hr=ISpVoice_Speak(voice,text,SPF_ASYNC|SPF_IS_NOT_XML,NULL);
        if (SUCCEEDED(hr)) {
            const ULONGLONG deadline=GetTickCount64()+15000;
            do {
                hr=ISpVoice_WaitUntilDone(voice,50);
                stopped=WaitForSingleObject(cancel,0)==WAIT_OBJECT_0;
            } while (hr==S_FALSE && !stopped && GetTickCount64()<deadline);
            if (stopped || hr==S_FALSE)
                ISpVoice_Speak(voice,NULL,SPF_ASYNC|SPF_PURGEBEFORESPEAK,NULL);
            if (!stopped && hr==S_OK) hr=copy_pcm(memory,result);
            else if (!stopped && hr==S_FALSE)
                wcscpy_s(result->error,DS_ERROR_SIZE,L"本地语音合成超时，请重试。");
        }
    }
    if (!stopped && !result->pcm && !*result->error)
        swprintf_s(result->error,DS_ERROR_SIZE,L"本地语音合成失败（0x%08lX）。",
                   (unsigned long)hr);
    if (voice) ISpVoice_Release(voice);
    if (stream) ISpStream_Release(stream);
    if (memory) IStream_Release(memory);
    CoUninitialize();
    return result->pcm!=NULL;
}
