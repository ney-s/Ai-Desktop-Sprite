#pragma once
#include "voice.h"

BOOL Voice_SynthesizeSapi(const wchar_t *text,HANDLE cancel,VoiceResult *result);
