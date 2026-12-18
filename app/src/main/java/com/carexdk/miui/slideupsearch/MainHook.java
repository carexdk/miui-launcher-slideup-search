package com.carexdk.miui.slideupsearch;

import android.app.Activity;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.provider.Settings;
import android.view.MotionEvent;

import java.util.Map;

import de.robv.android.xposed.IXposedHookLoadPackage;
import de.robv.android.xposed.XC_MethodHook;
import de.robv.android.xposed.XC_MethodReplacement;
import de.robv.android.xposed.XposedBridge;
import de.robv.android.xposed.XposedHelpers;
import de.robv.android.xposed.callbacks.XC_LoadPackage;

/**
 * Restores the "swipe up for global search" gesture removed from the Chinese
 * build of MIUI/HyperOS Launcher.
 *
 * Two launcher generations are handled:
 *
 * A) Java launcher (verified on RELEASE-7.50.06.2610): the gesture engine is
 *    intact (Workspace.onVerticalFling -> GlobalSearchGestureMonitor ->
 *    openSearch("home_up"), gated by launcher_slideup_gesture=global_search).
 *    The Chinese build only removed it at three points: a startup migration
 *    rewriting global_search -> no_action, and the two settings pages dropping
 *    the global-search entry. This module undoes those three removals and
 *    restores the gesture once, then respects the user's settings choice.
 *
 * B) Flutter/Rust launcher (verified on RELEASE-8.01.03.1036): no dex, logic
 *    in libapp.so (Dart) + libapp_launcher.so (Rust). The slide-up search code
 *    still exists (openBySlideUp, initSlideUp gates: region=...) and reads the
 *    same Settings.System key, but the region gate disables it for CN even
 *    when the value is global_search (verified on device: value pinned to
 *    global_search, launcher restarted, swipe up does nothing; the global
 *    search intent itself works). So for this generation the module pins the
 *    setting value and detects the swipe-up fling itself on the launcher
 *    activity, then fires the same intent the old launcher fired:
 *    ACTION_SEARCH, qsb://query?ref=home_up, package com.android.quicksearchbox.
 *    Fling thresholds mirror the old GlobalSearchGestureMonitor.
 */
public class MainHook implements IXposedHookLoadPackage {

    private static final String TAG = "SlideUpSearch";
    private static final String LAUNCHER_PACKAGE = "com.miui.home";
    private static final String LAUNCHER_ACTIVITY = "com.miui.home.launcher.Launcher";

    private static final String GESTURE_KEY =
            "com.miui.home.preferences.launcher_slideup_gesture";
    private static final String RESTORED_MARKER_KEY =
            "com.miui.home.preferences.lsp_slideup_search_restored_v1";
    private static final String GLOBAL_SEARCH = "global_search";

    @Override
    public void handleLoadPackage(XC_LoadPackage.LoadPackageParam lpparam) {
        if (!LAUNCHER_PACKAGE.equals(lpparam.packageName)) {
            return;
        }
        if (!LAUNCHER_PACKAGE.equals(lpparam.processName)) {
            return;
        }
        ClassLoader cl = lpparam.classLoader;
        boolean javaLauncher = hookForcedReset(cl);
        if (javaLauncher) {
            hookSettingsClass(cl, "com.miui.home.settings.MiuiHomeSettings");
            hookSettingsClass(cl, "com.miui.home.settings.BaseAllAppsSettingsFragment");
            XposedBridge.log(TAG + ": Java launcher hooks installed");
        } else {
            hookSettingsPin();
            hookSwipeUpDetector();
            XposedBridge.log(TAG + ": Flutter launcher hooks installed");
        }
    }

    // ------------------------------------------------------------------ A

    /** Returns true when the Java launcher classes are present. */
    private boolean hookForcedReset(ClassLoader cl) {
        try {
            Class<?> globalSearchUtil = XposedHelpers.findClass(
                    "com.miui.home.launcher.GlobalSearchUtil", cl);
            XposedBridge.hookAllMethods(globalSearchUtil,
                    "updateslideUpGestureGlobalSearch",
                    XC_MethodReplacement.returnConstant(null));
            XposedBridge.hookAllMethods(globalSearchUtil, "init",
                    new XC_MethodHook() {
                        @Override
                        protected void beforeHookedMethod(MethodHookParam param) {
                            restoreGestureOnce(cl);
                        }
                    });
            return true;
        } catch (Throwable t) {
            XposedBridge.log(TAG + ": no Java launcher classes (" + t + ")");
            return false;
        }
    }

    private void restoreGestureOnce(ClassLoader cl) {
        try {
            Class<?> application = XposedHelpers.findClass(
                    "com.miui.home.launcher.Application", cl);
            Object instance = XposedHelpers.callStaticMethod(application, "getInstance");
            if (!(instance instanceof Context)) {
                return;
            }
            Context context = (Context) instance;
            String marker = Settings.System.getString(
                    context.getContentResolver(), RESTORED_MARKER_KEY);
            if (marker != null) {
                return;
            }
            Settings.System.putString(
                    context.getContentResolver(), GESTURE_KEY, GLOBAL_SEARCH);
            Settings.System.putString(
                    context.getContentResolver(), RESTORED_MARKER_KEY, "1");
            XposedBridge.log(TAG + ": slide-up gesture restored to global_search");
        } catch (Throwable t) {
            XposedBridge.log(TAG + ": restoreGestureOnce failed: " + t);
        }
    }

    private void hookSettingsClass(ClassLoader cl, String className) {
        try {
            Class<?> clazz = XposedHelpers.findClass(className, cl);
            XposedBridge.hookAllMethods(clazz, "getSlideUpEntriesForChinesePhone",
                    new XC_MethodHook() {
                        @Override
                        protected void afterHookedMethod(MethodHookParam param) {
                            Object self = param.thisObject;
                            String globalSearch = (String) XposedHelpers
                                    .getObjectField(self, "KEY_GLOBAL_SEARCH");
                            String contentCenter = (String) XposedHelpers
                                    .getObjectField(self, "KEY_CONTENT_CENTER");
                            String noAction = (String) XposedHelpers
                                    .getObjectField(self, "KEY_NO_ACTION");
                            param.setResult(new String[]{
                                    globalSearch, contentCenter, noAction});
                        }
                    });
            XposedBridge.hookAllMethods(clazz, "initSlideUpContentMapChinese",
                    new XC_MethodHook() {
                        @Override
                        protected void afterHookedMethod(MethodHookParam param) {
                            Object self = param.thisObject;
                            String globalSearch = (String) XposedHelpers
                                    .getObjectField(self, "KEY_GLOBAL_SEARCH");
                            @SuppressWarnings("unchecked")
                            Map<String, String> map = (Map<String, String>)
                                    XposedHelpers.getObjectField(self, "mSlideUpContentMap");
                            if (map != null) {
                                map.put(globalSearch, GLOBAL_SEARCH);
                            }
                        }
                    });
        } catch (Throwable t) {
            XposedBridge.log(TAG + ": hookSettingsClass " + className + " failed: " + t);
        }
    }

    // ------------------------------------------------------------------ B

    /** Pin the slide-up gesture setting to global_search in this process. */
    private void hookSettingsPin() {
        try {
            XposedBridge.hookAllMethods(Settings.System.class, "getString",
                    new XC_MethodHook() {
                        @Override
                        protected void afterHookedMethod(MethodHookParam param) {
                            if (param.args.length == 2
                                    && GESTURE_KEY.equals(param.args[1])) {
                                param.setResult(GLOBAL_SEARCH);
                            }
                        }
                    });
            XposedBridge.hookAllMethods(Settings.System.class, "putString",
                    new XC_MethodHook() {
                        @Override
                        protected void beforeHookedMethod(MethodHookParam param) {
                            if (param.args.length == 3
                                    && GESTURE_KEY.equals(param.args[1])
                                    && !GLOBAL_SEARCH.equals(param.args[2])) {
                                param.args[2] = GLOBAL_SEARCH;
                            }
                        }
                    });
        } catch (Throwable t) {
            XposedBridge.log(TAG + ": hookSettingsPin failed: " + t);
        }
    }

    // Swipe-up fling detection on the launcher activity.
    private float downX;
    private float downY;
    private long downTime;
    private boolean tracking;
    private long lastTriggerTime;

    private void hookSwipeUpDetector() {
        try {
            XposedBridge.hookAllMethods(Activity.class, "dispatchTouchEvent",
                    new XC_MethodHook() {
                        @Override
                        protected void afterHookedMethod(MethodHookParam param) {
                            Activity activity = (Activity) param.thisObject;
                            if (!LAUNCHER_ACTIVITY.equals(
                                    activity.getClass().getName())) {
                                return;
                            }
                            MotionEvent event = (MotionEvent) param.args[0];
                            onTouch(activity, event);
                        }
                    });
        } catch (Throwable t) {
            XposedBridge.log(TAG + ": hookSwipeUpDetector failed: " + t);
        }
    }

    private void onTouch(Activity activity, MotionEvent event) {
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                downX = event.getX();
                downY = event.getY();
                downTime = event.getEventTime();
                tracking = true;
                break;
            case MotionEvent.ACTION_POINTER_DOWN:
                tracking = false;
                break;
            case MotionEvent.ACTION_CANCEL:
                tracking = false;
                break;
            case MotionEvent.ACTION_UP:
                if (!tracking) {
                    return;
                }
                tracking = false;
                float dx = event.getX() - downX;
                float dy = downY - event.getY(); // up is positive
                long dt = event.getEventTime() - downTime;
                if (dt <= 0 || dt > 600) {
                    return;
                }
                float density = activity.getResources()
                        .getDisplayMetrics().density;
                int height = activity.getResources()
                        .getDisplayMetrics().heightPixels;
                float velocity = dy / dt * 1000f; // px/s
                // Thresholds mirror the old GlobalSearchGestureMonitor:
                // fast upward fling, real travel distance, mostly vertical,
                // not starting in the status-bar or system-gesture areas.
                if (dy < 100 * density
                        || velocity < 1600
                        || Math.abs(dx) > dy * 0.5f
                        || downY < height * 0.12f
                        || downY > height * 0.92f) {
                    return;
                }
                long now = event.getEventTime();
                if (now - lastTriggerTime < 800) {
                    return;
                }
                lastTriggerTime = now;
                openGlobalSearch(activity);
                break;
            default:
                break;
        }
    }

    private void openGlobalSearch(Activity activity) {
        try {
            Intent intent = new Intent(Intent.ACTION_SEARCH);
            intent.setData(Uri.parse("qsb://query?ref=home_up"));
            intent.setPackage("com.android.quicksearchbox");
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                    | Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED);
            activity.startActivity(intent);
            XposedBridge.log(TAG + ": swipe-up global search opened");
        } catch (Throwable t) {
            XposedBridge.log(TAG + ": openGlobalSearch failed: " + t);
        }
    }
}
