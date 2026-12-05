#pragma once
#include "deepseek_client.h"
#include <chrono>
#include <future>
#include <memory>
#include <string>

// Keep one SpriteChatJobs object for the lifetime of the chat window.
// Call send and poll only from its UI thread.
class SpriteChatJobs {
    std::future<std::wstring> pending;
public:
    bool send(const std::wstring& question) {
        if (question.empty() || pending.valid()) return false;
        pending = std::async(std::launch::async, [question]() -> std::wstring {
            wchar_t error[DS_ERROR_SIZE] = {};
            wchar_t* raw = nullptr;
            if (!deepseek_chat(question.c_str(), &raw, error)) return error;
            std::unique_ptr<wchar_t, decltype(&deepseek_free_reply)> reply(raw, deepseek_free_reply);
            return std::wstring(reply.get());
        });
        return true;
    }
    bool poll(std::wstring& bubble) {
        if (!pending.valid() || pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return false;
        bubble = pending.get();
        return true;
    }
};
