package com.milo.app;

import android.os.Bundle;

import org.huxerui.HuxerUIActivity;

public final class MainActivity extends HuxerUIActivity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        BleBridge.init(this);
    }

    @Override
    protected void onDestroy() {
        BleBridge.onDestroy(this);
        super.onDestroy();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        BleBridge.onRequestPermissionsResult(requestCode, grantResults);
    }
}
