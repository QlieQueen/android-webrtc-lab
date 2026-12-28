//
// Created by qq284 on 2026/12/7.
//

#ifndef ANDROIDWEBRTCLAB_RTC_CORE_H
#define ANDROIDWEBRTCLAB_RTC_CORE_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#define RTC_API __declspec(dllexport)
#else
#define RTC_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

    // 返回核心库持有的只读字符串，在库加载期间有效
    RTC_API const char* rtc_core_greeting(void);

    typedef struct rtc_engine rtc_engine;

    enum {
        RTC_OK = 0,
        RTC_E_ARGUMENT = -1,
        RTC_E_STATE = -2,
        RTC_E_INTERNAL = -3
    };

    enum {
        RTC_EVENT_STARTED = 1,
        RTC_EVENT_STOPPED = 2,
        RTC_EVENT_DATA = 3
    };

    /* 所有事件都在 engine 自己的工作线程上到达。
    * data 为借用指针，仅在回调返回前有效，如需异步保存必须拷贝。
    * 回调必须快速返回，且不能在回调内部调用 rtc_engine_destroy 销毁自身。
    * destroy 会 join 工作线程；destroy 返回后不会再有任何事件回调。
    * start/send/stop 返回 RTC_OK 表示命令已入队，不代表异步事件已完成。 */
    typedef void(*rtc_event_fn) (
            void* user,
            int32_t event,
            const uint8_t* data,
            size_t size);

    RTC_API int32_t rtc_engine_create(
            rtc_event_fn callback,
            void* user,
            rtc_engine** out_engine);

    RTC_API int32_t rtc_engine_start(rtc_engine* engine);
    RTC_API int32_t rtc_engine_send(rtc_engine* engine, const uint8_t* data, size_t size);
    RTC_API int32_t rtc_engine_stop(rtc_engine* engine);
    RTC_API int32_t rtc_engine_destroy(rtc_engine* engine);

#ifdef __cplusplus
}
#endif

#endif //ANDROIDWEBRTCLAB_RTC_CORE_H
