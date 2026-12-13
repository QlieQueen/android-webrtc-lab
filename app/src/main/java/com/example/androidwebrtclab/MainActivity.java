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
    private RtcEngine engine;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        WindowCompat.enableEdgeToEdge(getWindow());
        setContentView(R.layout.activity_main);
        TextView messageView = findViewById(R.id.message_text);
        //messageView.setText(R.string.hello_from_java);
        String messageFromCpp = NativeBridge.helloFromCpp();
        messageView.setText(messageFromCpp);

        try {
            engine = new RtcEngine();
            Log.i(TAG, "Engine created");
        } catch (IllegalStateException e) {
            Log.e(TAG, "Failed to create engine", e);
            finish();
            return;
        }

        int status;

        // 第一次启动
        status = engine.start();
        Log.i(TAG, "start status=" + status);

        // 重复启动
        status = engine.start();
        Log.i(TAG, "start again status=" + status);

        // 第一次停止
        status = engine.stop();
        Log.i(TAG, "stop status=" + status);

        // 重复停止
        status = engine.stop();
        Log.i(TAG, "stop again status=" + status);

        // 重新启动
        status = engine.start();
        Log.i(TAG, "restart status=" + status);

        // 再次停止
        status = engine.stop();
        Log.i(TAG, "stop status=" + status);

        messageView.setOnClickListener(view->finish());

        ViewCompat.setOnApplyWindowInsetsListener(findViewById(R.id.main), (v, insets) -> {
            Insets systemBars = insets.getInsets(WindowInsetsCompat.Type.systemBars());
            v.setPadding(systemBars.left, systemBars.top, systemBars.right, systemBars.bottom);
            return insets;
        });
    }

    @Override
    protected void onDestroy() {
        try {
            if (engine != null) {
                engine.close();
                engine = null;

                Log.i(TAG, "Engine closed");
            }
        } catch (IllegalStateException e) {
            Log.e(TAG, "Failed to close engine", e);
        } finally {
            super.onDestroy();
        }
    }

}