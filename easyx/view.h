#pragma once
#include <windows.h>
#include "search_source.h"

#define VIEW_W 920
#define VIEW_H 620
#define PET_W 200
#define PET_H 258
#define PET_KEY RGB(255,0,255)
#define MAX_DISPLAY 60
enum { BOT, USER_MSG, LOCAL_MSG, ERROR_MSG };
enum { BTN_NONE, BTN_SEND, BTN_NEW, BTN_PET, BTN_TIME, BTN_CALC, BTN_NOTE, BTN_HELP, BTN_COPY, BTN_SEARCH, BTN_VOICE, BTN_AUTOPLAY, BTN_SETTINGS, BTN_STUDY, BTN_PLAN, BTN_COUNT };
typedef struct {
    int kind;
    wchar_t *text;
    wchar_t note[256];
    int width, height, text_height;
    SearchSource *sources;
    int source_count;
    RECT source_rows[SEARCH_SOURCE_LIMIT];
} Bubble;
typedef enum {
    VOICE_IDLE, VOICE_RECORDING, VOICE_FINISHING, VOICE_ASR, VOICE_TTS, VOICE_PLAYING, VOICE_STOPPING
} VoicePhase;

typedef struct {
    Bubble items[MAX_DISPLAY];
    int count, rounds, scroll, hover;
    const wchar_t *provider_name, *model_name;
    BOOL busy, has_key, focused, web_search, autoplay;
    VoicePhase voice_phase;
    wchar_t voice_hint[256];
} View;

#ifdef __cplusplus
extern "C" {
#endif
int View_Hit(int x, int y);
const SearchSource *View_SourceAt(const View *view, int x, int y);
void View_Chat(HDC dc, View *view);
void View_Pet(HDC dc, const wchar_t *message);
#ifdef __cplusplus
}
#endif
