#pragma once
#include <windows.h>
#include "deepseek_client.h"

#define VOICE_RECOGNIZING (WM_APP + 4)
#define VOICE_DONE (WM_APP + 5)

typedef struct VoiceTask VoiceTask;
typedef struct VoicePlayer VoicePlayer;

typedef struct {
    wchar_t *transcript;
    char *pcm;
    size_t pcm_size;
    DWORD sample_rate;
    BOOL shortened, local;
    wchar_t error[DS_ERROR_SIZE];
} VoiceResult;

/* Window callbacks are synchronous. VOICE_DONE passes a VoiceResult valid until the handler returns. */
VoiceTask *Voice_Record(HWND owner, AiProvider provider);
VoiceTask *Voice_Synthesize(HWND owner, const wchar_t *reply, AiProvider provider);
VoiceTask *Voice_SynthesizeLocal(HWND owner, const wchar_t *reply);
BOOL Voice_LocalOnly(void);
BOOL Voice_SaveLocalOnly(BOOL local_only);
void Voice_FinishRecording(VoiceTask *task);
void Voice_Cancel(VoiceTask *task);

/* On success the player owns the PCM buffer, and playback is asynchronous. */
VoicePlayer *Voice_Play(char *pcm, size_t size, DWORD sample_rate, wchar_t error[DS_ERROR_SIZE]);
BOOL Voice_PlaybackFinished(const VoicePlayer *player);
void Voice_StopPlayback(VoicePlayer *player);
BOOL Voice_Test(void);

int Voice_CheckOnline(AiProvider provider, wchar_t error[DS_ERROR_SIZE]);
