//
// Created by qq284 on 2026/12/7.
//
#include <new>

#include "rtc_core.h"

const char* rtc_core_greeting(void) {
    return "Hello from RTC Core";
}

struct rtc_engine {
    bool running = false;
};

int32_t rtc_engine_create(rtc_engine** out_engine) {
    if (out_engine == nullptr) {
        return RTC_E_ARGUMENT; // 调用方没有提供接收句柄的位置
    }

    *out_engine = new (std::nothrow) rtc_engine{};
    if (*out_engine == nullptr) {
        return RTC_E_INTERNAL; // 对象分配失败，输出句柄已经是空指针
    }

    return RTC_OK;
}

int32_t rtc_engine_start(rtc_engine* engine) {
    if (engine == nullptr) {
        return RTC_E_ARGUMENT;
    }

    if (engine->running) {
        return RTC_E_STATE;
    }

    engine->running = true;

    return RTC_OK;
}

int32_t rtc_engine_stop(rtc_engine* engine) {
    if (engine == nullptr) {
        return RTC_E_ARGUMENT;
    }

    if (!engine->running) {
        return RTC_E_STATE;
    }

    engine->running = false;

    return RTC_OK;
}


int32_t rtc_engine_destroy(rtc_engine* engine) {
    delete engine;
    return 0;
}
