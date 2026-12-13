//
// Created by qq284 on 2026/12/7.
//

#ifndef ANDROIDWEBRTCLAB_RTC_CORE_H
#define ANDROIDWEBRTCLAB_RTC_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
    // 返回核心库持有的只读字符串，在库加载期间有效
    const char* rtc_core_greeting(void);

    typedef struct rtc_engine rtc_engine;

    enum {
        RTC_OK = 0,
        RTC_E_ARGUMENT = -1,
        RTC_E_STATE = -2,
        RTC_E_INTERNAL = -3
    };

    // 成功返回0，并将新建的engine句柄写入*out_engine。
    // 失败返回负数。若out_engine 有效，则将*out_engine置空。
    int32_t rtc_engine_create(rtc_engine** out_engine);

    // 将 stopped 状态的 Engine 切换为 running
    int32_t rtc_engine_start(rtc_engine* engine);

    // 将 running 状态的 Engine 切换为 stopped
    int32_t rtc_engine_stop(rtc_engine* engine);

    // 释放由create创建的Engine，成功返回0
    // 每个有效句柄只销毁一次，销毁后所有只想它的句柄副本都失效
    int32_t rtc_engine_destroy(rtc_engine* engine);

#ifdef __cplusplus
}
#endif

#endif //ANDROIDWEBRTCLAB_RTC_CORE_H
