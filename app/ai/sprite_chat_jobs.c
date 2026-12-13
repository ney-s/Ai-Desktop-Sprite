/* ============================================================
 * SpriteChatJobs 实现（纯 C，Win32 线程）
 * ============================================================ */

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <process.h>

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "sprite_chat_jobs.h"

struct SpriteChatJobs {
    HANDLE   thread;     /* 后台线程，空闲时为 NULL */
    HANDLE   done;       /* 手动重置事件：结果就绪时置位 */
    wchar_t* question;   /* 线程独占的问题副本 */
    wchar_t* reply;      /* 结果，完成后由界面线程取走并释放 */
};

/* 复制一个宽字符串到堆上 */
static wchar_t* DuplicateWide(const wchar_t* text)
{
    size_t length;
    wchar_t* copy;

    if (text == NULL) {
        text = L"";
    }
    length = wcslen(text) + 1;
    copy = (wchar_t*)malloc(length * sizeof(wchar_t));
    if (copy != NULL) {
        memcpy(copy, text, length * sizeof(wchar_t));
    }
    return copy;
}

/* 后台线程：调用阻塞接口，把回复或错误写入 jobs->reply */
static unsigned __stdcall ChatWorker(void* arg)
{
    SpriteChatJobs* jobs = (SpriteChatJobs*)arg;
    wchar_t error[DS_ERROR_SIZE];
    wchar_t* raw = NULL;

    error[0] = L'\0';

    if (deepseek_chat(jobs->question, &raw, error)) {
        jobs->reply = raw;
    } else {
        jobs->reply = DuplicateWide(error[0] != L'\0' ? error : L"请求失败");
    }

    free(jobs->question);
    jobs->question = NULL;

    SetEvent(jobs->done);
    return 0;
}

SpriteChatJobs* sprite_chat_jobs_create(void)
{
    SpriteChatJobs* jobs = (SpriteChatJobs*)calloc(1, sizeof(SpriteChatJobs));

    if (jobs == NULL) {
        return NULL;
    }

    jobs->done = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (jobs->done == NULL) {
        free(jobs);
        return NULL;
    }

    return jobs;
}

void sprite_chat_jobs_destroy(SpriteChatJobs* jobs)
{
    if (jobs == NULL) {
        return;
    }

    /* 与文档约定一致：退出时若请求仍在进行，等待它结束 */
    if (jobs->thread != NULL) {
        WaitForSingleObject(jobs->thread, INFINITE);
        CloseHandle(jobs->thread);
        jobs->thread = NULL;
    }

    free(jobs->question);
    free(jobs->reply);
    CloseHandle(jobs->done);
    free(jobs);
}

int sprite_chat_jobs_send(SpriteChatJobs* jobs, const wchar_t* question)
{
    wchar_t* copy;

    if (jobs == NULL || question == NULL || question[0] == L'\0') {
        return 0;
    }
    if (jobs->thread != NULL) {
        return 0;
    }

    copy = DuplicateWide(question);
    if (copy == NULL) {
        return 0;
    }

    jobs->question = copy;
    jobs->reply = NULL;
    ResetEvent(jobs->done);

    jobs->thread = (HANDLE)_beginthreadex(NULL, 0, ChatWorker, jobs, 0, NULL);
    if (jobs->thread == NULL) {
        free(jobs->question);
        jobs->question = NULL;
        return 0;
    }

    return 1;
}

int sprite_chat_jobs_poll(SpriteChatJobs* jobs, wchar_t* bubble, size_t bubble_count)
{
    if (jobs == NULL || jobs->thread == NULL) {
        return 0;
    }
    if (WaitForSingleObject(jobs->done, 0) != WAIT_OBJECT_0) {
        return 0;
    }

    WaitForSingleObject(jobs->thread, INFINITE);
    CloseHandle(jobs->thread);
    jobs->thread = NULL;

    if (jobs->reply == NULL) {
        ResetEvent(jobs->done);
        return 0;
    }

    if (bubble != NULL && bubble_count > 0) {
        wcsncpy(bubble, jobs->reply, bubble_count - 1);
        bubble[bubble_count - 1] = L'\0';
    }

    free(jobs->reply);
    jobs->reply = NULL;
    ResetEvent(jobs->done);
    return 1;
}
