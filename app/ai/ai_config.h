
#pragma once
#include <windows.h>

typedef enum { AI_DEEPSEEK, AI_GLM, AI_PROVIDER_COUNT } AiProvider;
typedef enum { AI_KEY_NONE, AI_KEY_SAVED, AI_KEY_ENV } AiKeySource;
typedef struct {
    AiProvider provider;
    wchar_t key[512];
} AiConnection;

const wchar_t *Ai_Name(AiProvider provider);
const char *Ai_Model(AiProvider provider);
const wchar_t *Ai_Host(AiProvider provider);
AiProvider Ai_SelectedProvider(void);
BOOL Ai_SelectProvider(AiProvider provider);
BOOL Ai_ValidKey(const wchar_t *key);
AiKeySource Ai_Load(AiProvider provider, AiConnection *connection);
BOOL Ai_SaveKey(const AiConnection *connection);
BOOL Ai_DeleteKey(AiProvider provider);
/* Returns TRUE when a saved preference or credential may have changed. */
BOOL Ai_ShowSettings(HWND owner);

BOOL Ai_CheckSettings(HWND owner);
