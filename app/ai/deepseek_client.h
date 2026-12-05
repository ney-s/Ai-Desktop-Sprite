#ifndef SPRITE_DEEPSEEK_CLIENT_H
#define SPRITE_DEEPSEEK_CLIENT_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define DS_ERROR_SIZE 256

/* Blocking, single-turn call. Use one worker at a time.
   On success (1), *reply owns a wide string; release with deepseek_free_reply.
   On failure (0), *reply is NULL and error holds a diagnostic. */
int deepseek_chat(const wchar_t *question, wchar_t **reply, wchar_t error[DS_ERROR_SIZE]);
void deepseek_free_reply(wchar_t *reply);
#ifdef __cplusplus
}
#endif
#endif
