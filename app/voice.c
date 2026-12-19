#include "voice.h"
#include "voice_sapi.h"
#include <mmsystem.h>
#include <process.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

enum { RecordingSeconds = 30, InputBuffers = 4, WaveHeaderSize = 44, SpeechTextLimit = 5000 };

struct VoiceTask {
    AiConnection connection;
    HWND owner;
    HANDLE cancel, finish;
    wchar_t *speech;
    BOOL shortened, local;
};

struct VoicePlayer {
    HWAVEOUT device;
    WAVEHDR header;
};

static BOOL cancelled(const VoiceTask *task)
{
    return WaitForSingleObject(task->cancel,0) == WAIT_OBJECT_0;
}

static void set_error(wchar_t *error, const wchar_t *message)
{
    wcscpy_s(error,DS_ERROR_SIZE,message);
}

static WAVEFORMATEX pcm_format(DWORD samples_per_second)
{
    WAVEFORMATEX format = {0};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 1;
    format.nSamplesPerSec = samples_per_second;
    format.wBitsPerSample = 16;
    format.nBlockAlign = 2;
    format.nAvgBytesPerSec = 2*samples_per_second;
    return format;
}

static void write_le(char *out, DWORD number, unsigned length)
{
    for (unsigned i=0;i<length;++i) out[i]=(char)((number>>(8u*i)) & 255u);
}

static void wav_header(char *out, DWORD rate, DWORD pcm_size)
{
    memcpy(out,"RIFF",4);
    write_le(out+4,36+pcm_size,4);
    memcpy(out+8,"WAVEfmt ",8);
    write_le(out+16,16,4);
    write_le(out+20,1,2);
    write_le(out+22,1,2);
    write_le(out+24,rate,4);
    write_le(out+28,rate*2,4);
    write_le(out+32,2,2);
    write_le(out+34,16,2);
    memcpy(out+36,"data",4);
    write_le(out+40,pcm_size,4);
}

static BOOL has_audio(const char *data, size_t size)
{
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i=0;i+1<size;i+=2) {
        unsigned value = p[i] | ((unsigned)p[i+1]<<8);
        /* Signed PCM centered at zero. Ignore near-silence and DC levels close to zero. */
        if (value >= 96u && value <= 65536u-96u) return TRUE;
    }
    return FALSE;
}

static MMRESULT open_input(HWAVEIN *device, WAVEFORMATEX *format, HANDLE done)
{
    const DWORD rates[] = {16000,48000,44100};
    MMRESULT code = WAVERR_BADFORMAT;
    for (size_t i=0;i<_countof(rates) && code==WAVERR_BADFORMAT;++i) {
        *format = pcm_format(rates[i]);
        code = waveInOpen(device,WAVE_MAPPER,format,(DWORD_PTR)done,0,CALLBACK_EVENT);
    }
    return code;
}

static void capture_error(wchar_t *error, MMRESULT code)
{
    if (code == MMSYSERR_NODRIVER || code == MMSYSERR_BADDEVICEID || code == MMSYSERR_NOTENABLED) {
        set_error(error,L"没有可用的麦克风。请检查设备和 Windows 麦克风权限。");
    } else if (code == MMSYSERR_ALLOCATED) {
        set_error(error,L"麦克风正在被其他程序使用，请稍后再试。");
    } else {
        swprintf_s(error,DS_ERROR_SIZE,L"无法录音（音频错误 %u）。请检查麦克风和 Windows 权限。",code);
    }
}

static char *capture_wav(const VoiceTask *task, size_t *wav_size, wchar_t *error)
{
    HANDLE event = CreateEventW(NULL,FALSE,FALSE,NULL);
    HWAVEIN device = NULL;
    WAVEFORMATEX format;
    WAVEHDR buffers[InputBuffers] = {0};
    unsigned prepared = 0, next = 0;
    char *wav = NULL, *storage = NULL;
    size_t used = 0, limit = 0;
    BOOL ready = FALSE;
    if (!event) {
        set_error(error,L"无法启动麦克风录音。");
        return NULL;
    }

    MMRESULT code = open_input(&device,&format,event);
    if (code != MMSYSERR_NOERROR) goto audio_error;

    DWORD buffer_size = format.nAvgBytesPerSec/10;
    limit = format.nAvgBytesPerSec*RecordingSeconds;
    wav = malloc(WaveHeaderSize+limit);
    storage = malloc((size_t)buffer_size*InputBuffers);
    if (!wav || !storage) {
        set_error(error,L"可用内存不足，无法录音。");
        goto cleanup;
    }
    for (unsigned i=0;i<InputBuffers;++i) {
        buffers[i].lpData = storage+(size_t)i*buffer_size;
        buffers[i].dwBufferLength = buffer_size;
        code = waveInPrepareHeader(device,&buffers[i],sizeof(buffers[i]));
        if (code) goto audio_error;
        ++prepared;
        code = waveInAddBuffer(device,&buffers[i],sizeof(buffers[i]));
        if (code) goto audio_error;
    }
    if (cancelled(task)) goto cleanup;
    code = waveInStart(device);
    if (code) goto audio_error;

    HANDLE handles[] = {task->cancel,task->finish,event};
    ULONGLONG deadline = GetTickCount64()+1000u*RecordingSeconds;
    while (used < limit) {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) break;
        DWORD wait = WaitForMultipleObjects(_countof(handles),handles,FALSE,(DWORD)(deadline-now));
        if (wait == WAIT_OBJECT_0) goto cleanup;
        if (wait == WAIT_OBJECT_0+1 || wait == WAIT_TIMEOUT) break;
        if (wait != WAIT_OBJECT_0+2) {
            set_error(error,L"录音意外中断，请重试。");
            goto cleanup;
        }
        for (unsigned i=0;i<InputBuffers && used<limit;++i) {
            WAVEHDR *buffer = &buffers[next];
            if (!(buffer->dwFlags & WHDR_DONE)) break;
            size_t bytes = min((size_t)buffer->dwBytesRecorded,limit-used);
            memcpy(wav+WaveHeaderSize+used,buffer->lpData,bytes);
            used += bytes;
            next = (next+1)%InputBuffers;
            buffer->dwBytesRecorded = 0;
            code = waveInAddBuffer(device,buffer,sizeof(*buffer));
            if (code) goto audio_error;
        }
    }

    /* Reset returns queued buffers, including the final partially filled buffer. */
    code = waveInReset(device);
    if (code) goto audio_error;
    for (unsigned i=0;i<InputBuffers && used<limit;++i) {
        WAVEHDR *buffer = &buffers[(next+i)%InputBuffers];
        size_t bytes = min((size_t)buffer->dwBytesRecorded,limit-used);
        memcpy(wav+WaveHeaderSize+used,buffer->lpData,bytes);
        used += bytes;
    }
    used &= ~(size_t)1;
    if (used < format.nAvgBytesPerSec/5 || !has_audio(wav+WaveHeaderSize,used)) {
        set_error(error,L"录音太短或没有声音，请靠近麦克风再试。");
        goto cleanup;
    }
    wav_header(wav,format.nSamplesPerSec,(DWORD)used);
    *wav_size = WaveHeaderSize+used;
    ready = !cancelled(task);
    goto cleanup;

audio_error:
    capture_error(error,code);
cleanup:
    if (device) {
        waveInReset(device);
        for (unsigned i=0;i<prepared;++i)
            waveInUnprepareHeader(device,&buffers[i],sizeof(buffers[i]));
        waveInClose(device);
    }
    if (storage) SecureZeroMemory(storage,(size_t)format.nAvgBytesPerSec/10*InputBuffers);
    free(storage);
    CloseHandle(event);
    if (ready) return wav;
    if (wav) SecureZeroMemory(wav,WaveHeaderSize+limit);
    free(wav);
    return NULL;
}

static BOOL url_start(const wchar_t *text)
{
    return !_wcsnicmp(text,L"https://",8) || !_wcsnicmp(text,L"http://",7);
}

static wchar_t *spoken_text(const wchar_t *reply, BOOL *shortened)
{
    wchar_t *text = malloc((SpeechTextLimit+1)*sizeof(*text));
    if (!text) return NULL;
    size_t length = 0;
    const wchar_t *p = reply;
    while (*p && length < SpeechTextLimit) {
        if (url_start(p)) {
            while (*p && !iswspace(*p) && !wcschr(L")]>\"，。；！？）",*p)) ++p;
            continue;
        }
        if (IS_HIGH_SURROGATE(*p) && length+1 == SpeechTextLimit) break;
        text[length++] = *p++;
    }
    *shortened = *p != 0;
    text[length] = 0;
    return text;
}

static void free_task(VoiceTask *task)
{
    if (task->cancel) CloseHandle(task->cancel);
    if (task->finish) CloseHandle(task->finish);
    free(task->speech);
    SecureZeroMemory(&task->connection,sizeof(task->connection));
    free(task);
}

static unsigned __stdcall voice_worker(void *context)
{
    VoiceTask *task = context;
    VoiceResult result = {0};
    if (task->speech) {
        result.shortened = task->shortened;
        result.local = task->local;
        if (task->local) Voice_SynthesizeSapi(task->speech,task->cancel,&result);
        else Ai_Synthesize(&task->connection,task->speech,task->cancel,&result.pcm,
                           &result.pcm_size,&result.sample_rate,result.error);
    } else {
        size_t size = 0;
        char *wav = capture_wav(task,&size,result.error);
        if (wav) {
            if (!cancelled(task)) {
                SendMessageW(task->owner,VOICE_RECOGNIZING,(WPARAM)task,0);
                if (!cancelled(task))
                    Ai_Transcribe(&task->connection,wav,size,task->cancel,&result.transcript,result.error);
            }
            SecureZeroMemory(wav,size);
            free(wav);
        }
    }
    SendMessageW(task->owner,VOICE_DONE,(WPARAM)task,(LPARAM)&result);
    free(result.transcript);
    free(result.pcm);
    free_task(task);
    return 0;
}

static VoiceTask *start_task(HWND owner, const wchar_t *speech, AiProvider provider, BOOL local)
{
    VoiceTask *task = calloc(1,sizeof(*task));
    if (!task) return NULL;
    task->owner = owner;
    task->local = local;
    if (!local && !Ai_Load(provider,&task->connection)) { free_task(task); return NULL; }
    task->cancel = CreateEventW(NULL,TRUE,FALSE,NULL);
    if (speech) task->speech = spoken_text(speech,&task->shortened);
    else task->finish = CreateEventW(NULL,TRUE,FALSE,NULL);
    if (!task->cancel || (speech ? !task->speech : !task->finish)) {
        free_task(task);
        return NULL;
    }
    uintptr_t thread = _beginthreadex(NULL,0,voice_worker,task,0,NULL);
    if (!thread) {
        free_task(task);
        return NULL;
    }
    CloseHandle((HANDLE)thread);
    return task;
}

VoiceTask *Voice_Record(HWND owner, AiProvider provider) { return start_task(owner,NULL,provider,FALSE); }
VoiceTask *Voice_Synthesize(HWND owner, const wchar_t *reply, AiProvider provider)
{
    return start_task(owner,reply,provider,FALSE);
}

VoiceTask *Voice_SynthesizeLocal(HWND owner, const wchar_t *reply)
{
    return start_task(owner,reply,AI_DEEPSEEK,TRUE);
}

static const wchar_t voice_settings[]=L"Software\\AISprite";

BOOL Voice_LocalOnly(void)
{
    DWORD value=0, size=sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER,voice_settings,L"VoiceLocalOnly",RRF_RT_REG_DWORD,
                        NULL,&value,&size)==ERROR_SUCCESS && value==1;
}

BOOL Voice_SaveLocalOnly(BOOL local_only)
{
    DWORD value=local_only ? 1 : 0;
    return RegSetKeyValueW(HKEY_CURRENT_USER,voice_settings,L"VoiceLocalOnly",REG_DWORD,
                           &value,sizeof(value))==ERROR_SUCCESS;
}

void Voice_FinishRecording(VoiceTask *task)
{
    if (task && task->finish) SetEvent(task->finish);
}

void Voice_Cancel(VoiceTask *task)
{
    if (task) SetEvent(task->cancel);
}

VoicePlayer *Voice_Play(char *pcm, size_t size, DWORD sample_rate, wchar_t error[DS_ERROR_SIZE])
{
    VoicePlayer *player = calloc(1,sizeof(*player));
    if (!player) {
        set_error(error,L"内存不足，无法播放语音。");
        return NULL;
    }
    WAVEFORMATEX format = pcm_format(sample_rate);
    MMRESULT code = waveOutOpen(&player->device,WAVE_MAPPER,&format,0,0,CALLBACK_NULL);
    if (!code) {
        player->header.lpData = pcm;
        player->header.dwBufferLength = (DWORD)size;
        code = waveOutPrepareHeader(player->device,&player->header,sizeof(player->header));
        if (!code) {
            code = waveOutWrite(player->device,&player->header,sizeof(player->header));
            if (!code) return player;
            waveOutUnprepareHeader(player->device,&player->header,sizeof(player->header));
        }
        waveOutClose(player->device);
    }
    free(player);
    swprintf_s(error,DS_ERROR_SIZE,L"无法播放语音（音频错误 %u）。请检查扬声器。",code);
    return NULL;
}

BOOL Voice_PlaybackFinished(const VoicePlayer *player)
{
    return player && (player->header.dwFlags & WHDR_DONE) != 0;
}

void Voice_StopPlayback(VoicePlayer *player)
{
    if (!player) return;
    waveOutReset(player->device);
    waveOutUnprepareHeader(player->device,&player->header,sizeof(player->header));
    waveOutClose(player->device);
    free(player->header.lpData);
    free(player);
}

BOOL Voice_Test(void)
{
    char wav[WaveHeaderSize];
    wav_header(wav,16000,32000);
    WAVEFORMATEX expected = pcm_format(16000);
    const char quiet[] = {0,0,1,0};
    const char speech[] = {0,1,0,0};
    BOOL shortened;
    wchar_t *text = spoken_text(L"你好。见 https://example.com/a?b=1。下一句。",&shortened);
    BOOL ok = !memcmp(wav,"RIFF",4) && !memcmp(wav+8,"WAVEfmt ",8) &&
        !memcmp(wav+36,"data",4) && (unsigned char)wav[24]==128 && wav[25]==62 &&
        expected.nAvgBytesPerSec==32000 && !has_audio(quiet,sizeof(quiet)) &&
        has_audio(speech,sizeof(speech)) && text && !wcsstr(text,L"https:") &&
        wcsstr(text,L"下一句") && !shortened;
    free(text);
    wchar_t error[DS_ERROR_SIZE];
    capture_error(error,MMSYSERR_NOTENABLED);
    return ok && wcsstr(error,L"权限") != NULL;
}

int Voice_CheckOnline(AiProvider provider, wchar_t error[DS_ERROR_SIZE])
{
    AiConnection connection;
    if (!Ai_Load(provider,&connection)) {
        set_error(error,L"没有可用于语音测试的密钥。");
        return 24;
    }
    char *pcm = NULL, *wav = NULL;
    wchar_t *text = NULL;
    size_t size = 0;
    DWORD rate = 0;
    int code = 25;
    if (Ai_Synthesize(&connection,L"你好，我是小蓝。",NULL,&pcm,&size,&rate,error)) {
        code = 26;
        wav = malloc(WaveHeaderSize+size);
        if (wav && size <= 7u*1024*1024) {
            wav_header(wav,rate,(DWORD)size);
            memcpy(wav+WaveHeaderSize,pcm,size);
            if (Ai_Transcribe(&connection,wav,WaveHeaderSize+size,NULL,&text,error) &&
                text && wcsstr(text,L"你好"))
                code = 0;
        }
    }
    SecureZeroMemory(&connection,sizeof(connection));
    free(pcm);
    free(wav);
    free(text);
    return code;
}
