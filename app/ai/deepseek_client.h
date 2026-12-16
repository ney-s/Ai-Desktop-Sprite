#ifndef SPRITE_DEEPSEEK_CLIENT_H
#define SPRITE_DEEPSEEK_CLIENT_H
#include <stddef.h>
#include "ai_config.h"
#include "search_source.h"
#ifdef __cplusplus
extern "C" {
#endif
#define DS_ERROR_SIZE 256

/* UTF-8 与 Windows UTF-16 互转，调用者 free 结果。 */
char *encode_utf8(const wchar_t *s);
wchar_t *decode_utf8(const char *s);

int Ai_TestConnection(const AiConnection *connection, wchar_t error[DS_ERROR_SIZE]);
int Ai_Search(const AiConnection *connection, const wchar_t *query, HANDLE cancel,
              SearchSource sources[SEARCH_SOURCE_LIMIT], int *count, wchar_t error[DS_ERROR_SIZE]);
int Ai_Transcribe(const AiConnection *connection, const void *wav, size_t size, HANDLE cancel,
                  wchar_t **text, wchar_t error[DS_ERROR_SIZE]);
int Ai_Synthesize(const AiConnection *connection, const wchar_t *text, HANDLE cancel,
                  char **pcm, size_t *size, DWORD *sample_rate, wchar_t error[DS_ERROR_SIZE]);
int Ai_TestFormats(void);

/* Blocking chat completion using a UTF-8 JSON body with stream:true.
   The callbacks return 1 to continue or 0 to stop. Non-200 responses
   are reported through on_status; their bodies are not delivered. */
typedef int (*DeepSeekStatusSink)(unsigned long status, void *context);
typedef int (*DeepSeekChunkSink)(const char *bytes, size_t length, void *context);
int Ai_StreamChat(const AiConnection *connection, const char *request_json, HANDLE cancel,
                         DeepSeekStatusSink on_status, DeepSeekChunkSink on_chunk,
                         void *context, wchar_t error[DS_ERROR_SIZE]);
#ifdef __cplusplus
}
#endif
#endif
