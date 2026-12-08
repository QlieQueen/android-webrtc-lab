//
// Created by qq284 on 2026/12/7.
//
#include <new>

#include "rtc_core.h"

const char* rtc_core_greeting(void) {
    return "Hello from RTC Core";
}

struct rtc_engine {};

int32_t rtc_engine_create(rtc_engine** out_engine) {
    if (out_engine == nullptr) {
        return -1; // 调用方没有提供接收句柄的位置
    }

    *out_engine = new (std::nothrow) rtc_engine{};
    if (*out_engine == nullptr) {
        return -3; // 对象分配失败，输出句柄已经是空指针
    }

    return 0;
}

int32_t rtc_engine_destroy(rtc_engine* engine) {
    delete engine;
    return 0;
}
