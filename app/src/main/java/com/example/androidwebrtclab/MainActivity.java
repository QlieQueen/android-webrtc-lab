package com.example.androidwebrtclab;

import android.os.Bundle;

import androidx.appcompat.app.AppCompatActivity;
import androidx.core.graphics.Insets;
import androidx.core.view.ViewCompat;
import androidx.core.view.WindowCompat;
import androidx.core.view.WindowInsetsCompat;
import android.widget.TextView;
import android.util.Log;

public class MainActivity extends AppCompatActivity {
    private static final String TAG = "RtcEngineLab";
    private long engineHandle = 0;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        WindowCompat.enableEdgeToEdge(getWindow());
        setContentView(R.layout.activity_main);
        TextView messageView = findViewById(R.id.message_text);
        //messageView.setText(R.string.hello_from_java);
        String messageFromCpp = NativeBridge.helloFromCpp();
        messageView.setText(messageFromCpp);
        engineHandle = NativeBridge.createEngine();
        Log.i(TAG, "createEngine handle=" + engineHandle);
        if (engineHandle > 0) {
            int status;

            // 第一次启动
            status = NativeBridge.startEngine(engineHandle);
            Log.i(TAG, "startEngine status=" + status);

            status = NativeBridge.startEngine(engineHandle);
            Log.i(TAG, "startEngine again status=" + status);

            // 第一次停止
            status = NativeBridge.stopEngine(engineHandle);
            Log.i(TAG, "stopEngine status=" + status);

            // 重复停止
            status = NativeBridge.stopEngine(engineHandle);
            Log.i(TAG, "stopEngine status=" + status);

            // 停止后重新启动
            status = NativeBridge.startEngine(engineHandle);
            Log.i(TAG, "restartEngine status=" + status);

            // 再次停止
            status = NativeBridge.stopEngine(engineHandle);
            Log.i(TAG, "stopEngine status=" + status);


        }

        messageView.setOnClickListener(view->finish());

        ViewCompat.setOnApplyWindowInsetsListener(findViewById(R.id.main), (v, insets) -> {
            Insets systemBars = insets.getInsets(WindowInsetsCompat.Type.systemBars());
            v.setPadding(systemBars.left, systemBars.top, systemBars.right, systemBars.bottom);
            return insets;
        });
    }

    @Override
    protected void onDestroy() {
        if (engineHandle != 0) {
            int status = NativeBridge.destroyEngine(engineHandle);
            Log.i(TAG, "destroyEngine handle=" + engineHandle + " status=" + status);

            if (status == 0) {
                engineHandle = 0;
            }
        }
        super.onDestroy();
    }

}