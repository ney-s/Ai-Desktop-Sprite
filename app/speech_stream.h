#pragma once
#include <windows.h>

enum { SPEECH_REPLY_LIMIT=5000, SPEECH_SEGMENT_LIMIT=180 };

typedef struct {
    wchar_t text[SPEECH_REPLY_LIMIT+1];
    size_t length, position;
    BOOL fenced, inline_code, finished, limited;
} SpeechStream;

void SpeechStream_Append(SpeechStream *stream,const wchar_t *part);
BOOL SpeechStream_Next(SpeechStream *stream,wchar_t segment[SPEECH_SEGMENT_LIMIT+1]);
BOOL SpeechStream_Test(void);
