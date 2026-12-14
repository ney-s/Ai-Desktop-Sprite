#ifndef SPRITE_DEEPSEEK_CLIENT_H
#define SPRITE_DEEPSEEK_CLIENT_H
#include <stddef.h>
#include <windows.h>
#ifdef __cplusplus
extern "C" {
#endif
#define DS_ERROR_SIZE 256

/* UTF-8 与 Windows UTF-16 互转，调用者 free 结果。 */
char *encode_utf8(const wchar_t *s);
wchar_t *decode_utf8(const char *s);

/* Blocking, single-turn call. Use one worker at a time.
   On success (1), *reply owns a wide string; release with deepseek_free_reply.
   On failure (0), *reply is NULL and error holds a diagnostic. */
int deepseek_chat(const wchar_t *question, wchar_t **reply, wchar_t error[DS_ERROR_SIZE]);
void deepseek_free_reply(wchar_t *reply);

/* Voice calls run on a worker. Output buffers belong to the caller on success. */
int deepseek_transcribe_wav(const void *wav, size_t size, HANDLE cancel,
                            wchar_t **text, wchar_t error[DS_ERROR_SIZE]);
int deepseek_synthesize_pcm(const wchar_t *text, HANDLE cancel,
                            char **pcm, size_t *size, wchar_t error[DS_ERROR_SIZE]);
int deepseek_test_voice(void);

/* Blocking chat completion using a UTF-8 JSON body with stream:true.
   The callbacks return 1 to continue or 0 to stop. Non-200 responses
   are reported through on_status; their bodies are not delivered. */
typedef int (*DeepSeekStatusSink)(unsigned long status, void *context);
typedef int (*DeepSeekChunkSink)(const char *bytes, size_t length, void *context);
int deepseek_stream_chat(const char *request_json,
                         DeepSeekStatusSink on_status, DeepSeekChunkSink on_chunk,
                         void *context, wchar_t error[DS_ERROR_SIZE]);
#ifdef __cplusplus
}
#endif
#endif
