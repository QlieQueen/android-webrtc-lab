package com.example.androidwebrtclab;

public interface RtcEngineListener {
    /**
     *  Engine 启动成功时出发。
     *  在调用start() 的线程上同步执行。
     *  仅在监听器注册期间接受通知
     */
    void onStarted();

    /**
     *  Engine 停止成功时触发。
     *  在调用 stop() 的线程上同步执行
     *  仅在监听器注册期间接收到通知
     */
     void onStopped();
}
