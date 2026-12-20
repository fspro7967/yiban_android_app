package com.yiban.elder;

import android.os.Bundle;
import android.view.WindowManager;

import org.qtproject.qt.android.bindings.QtActivity;

/**
 * 颐伴的主 Activity（AG2 · 常亮主控，审计 PR #18 第三轮 §5）。
 *
 * 手机作为 IoT 设备的主控，屏幕常亮、停在颐伴里。这里加 FLAG_KEEP_SCREEN_ON：
 * 只在 App 处于前台时生效，切到别处 / 退出就自动失效，不需要额外权限。
 * 其余行为全部沿用 QtActivity（Qt 的入口、meta-data、权限回调都不受影响）。
 */
public class YibanActivity extends QtActivity {

    @Override
    public void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        try {
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        } catch (Throwable ignored) {
            // 极少数 ROM 的窗口实现异常：常亮失败不影响其它功能
        }
    }
}
