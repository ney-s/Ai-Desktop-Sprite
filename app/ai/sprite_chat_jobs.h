/* ============================================================
 * SpriteChatJobs —— 桌面精灵聊天任务（纯 C 接口）
 * ------------------------------------------------------------
 * 把 deepseek_client 的阻塞调用包成"发送 + 轮询"两步，
 * 方便在 C 语言的窗口程序里使用：
 *   1. 发送按钮/回车时调用 sprite_chat_jobs_send
 *   2. 每帧调用 sprite_chat_jobs_poll，有新回复时刷新气泡
 *
 * 界面线程只调用 send 和 poll，网络请求在后台线程完成。
 * 同一个 SpriteChatJobs 只允许同时存在一个请求。
 * ============================================================ */

#ifndef SPRITE_CHAT_JOBS_H
#define SPRITE_CHAT_JOBS_H

#include <stddef.h>
#include <wchar.h>

#include "deepseek_client.h"

/* 不透明结构体，内部实现见 sprite_chat_jobs.c */
typedef struct SpriteChatJobs SpriteChatJobs;

/* 创建/销毁任务对象，一个聊天窗口对应一个 */
SpriteChatJobs* sprite_chat_jobs_create(void);
void sprite_chat_jobs_destroy(SpriteChatJobs* jobs);

/*
 * 提交一个问题，成功返回 1。
 * 上一次请求还没结束时返回 0，调用方可以忽略这次点击。
 */
int sprite_chat_jobs_send(SpriteChatJobs* jobs, const wchar_t* question);

/*
 * 查询结果，有新结果返回 1，并把回复写入 bubble（含失败原因）。
 * 没有新结果返回 0，bubble 保持原样。
 */
int sprite_chat_jobs_poll(SpriteChatJobs* jobs, wchar_t* bubble, size_t bubble_count);

#endif /* SPRITE_CHAT_JOBS_H */
