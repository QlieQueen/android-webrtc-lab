//
// Created by qq284 on 2026/12/7.
//
#include "rtc_core.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

const char* rtc_core_greeting(void) {
    return "Hello from RTC Core";
}

struct rtc_engine {
    struct Command {
        int32_t kind;
        std::vector<uint8_t> data;
    };

    rtc_event_fn callback;
    void* user;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Command> commands;
    bool closing = false;
    std::thread worker;

    rtc_engine(rtc_event_fn cb, void* ctx) : callback(cb), user(ctx) {}

    void Run() {
        for (;;) {
            Command command;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [&] { return closing || !commands.empty(); });
                if (closing) {
                    return; // 销毁时直接推出，取消尚未取出的待处理命令
                }
                command = std::move(commands.front());
                commands.pop_front();
            }

            // 严禁锁回调外部代码，外部回调可能会再次入队新命令
            try {
                callback(user, command.kind, command.data.data(), command.data.size());
            } catch (...) {
                // C 回调契约禁止抛出 C++ 一场，兜底防止工作线程崩掉
            }
        }
    }
};

static int32_t Enqueue(rtc_engine* e, int32_t kind, const uint8_t* data, size_t size) {
    if (!e || (size > 0 && !data) || size > 1024 * 1024) {
        return RTC_E_ARGUMENT;
    }

    try {
        rtc_engine::Command command {kind, {}};
        if (size > 0) {
            command.data.assign(data, data + size);
        }

        {
            std::lock_guard<std::mutex> lock(e->mutex);
            if (e->closing) {
                return RTC_E_STATE;
            }

            if (e->commands.size() >= 64) {
                return RTC_E_STATE;
            }
            e->commands.push_back(std::move(command));
        }
        e->changed.notify_one();
        return RTC_OK;
    } catch (...) {
        return RTC_E_INTERNAL;
    }
}

extern "C" {

int32_t rtc_engine_create(rtc_event_fn cb, void* user, rtc_engine** out_engine) {
    if (!out_engine || !cb) {
        return RTC_E_ARGUMENT;
    }
    *out_engine = nullptr;

    rtc_engine* e = nullptr;
    try {
        e = new rtc_engine(cb, user);
        e->worker = std::thread([e] { e->Run(); });
        *out_engine = e;
        return RTC_OK;
    } catch (...) {
        delete e;
        return RTC_E_INTERNAL;
    }
}

int32_t rtc_engine_start(rtc_engine* engine) {
    return Enqueue(engine, RTC_EVENT_STARTED, nullptr, 0);
}

int32_t rtc_engine_send(rtc_engine* engine, const uint8_t* data, size_t size) {
    return Enqueue(engine, RTC_EVENT_DATA, data, size);
}

int32_t rtc_engine_stop(rtc_engine* engine) {
    return Enqueue(engine, RTC_EVENT_STOPPED, nullptr, 0);
}

int32_t rtc_engine_destroy(rtc_engine* engine) {
    if (!engine) {
        return RTC_OK;
    }

    // 禁止在工作线程自身回调里同步 destroy，否则 join 自己必定死锁
    if (engine->worker.get_id() == std::this_thread::get_id()) {
        return RTC_E_STATE;
    }

    {
        std::lock_guard<std::mutex> lock(engine->mutex);
        engine->closing = true;
    }
    engine->changed.notify_one();
    if (engine->worker.joinable()) {
        engine->worker.join();
    }

    delete engine;
    return RTC_OK;
}

} // extern "C"

