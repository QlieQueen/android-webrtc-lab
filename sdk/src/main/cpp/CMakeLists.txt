cmake_minimum_required(VERSION 3.22.1)
project(android_webrtc_lab LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(rtc_core SHARED
        core/rtc_core.cpp
)
set_target_properties(rtc_core PROPERTIES
        CXX_VISIBILITY_PRESET hidden
)

add_library(rtc_jni SHARED
        native_bridge.cpp
)
target_link_libraries(rtc_jni PRIVATE rtc_core log)
set_target_properties(rtc_jni PROPERTIES
        CXX_VISIBILITY_PRESET hidden
)