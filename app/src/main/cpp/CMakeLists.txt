cmake_minimum_required(VERSION 3.22.1)
project(android_werbrtc_lab LANGUAGES CXX)

add_library(rtc_jni SHARED
        native_bridge.cpp
        core/rtc_core.cpp
)

target_compile_features(rtc_jni PRIVATE cxx_std_17)
target_link_libraries(rtc_jni PRIVATE log)