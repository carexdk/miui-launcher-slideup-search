package com.carexdk.miui.slideupsearch;

import android.content.Context;
import android.provider.Settings;

import java.util.Map;

import de.robv.android.xposed.IXposedHookLoadPackage;
import de.robv.android.xposed.XC_MethodHook;
import de.robv.android.xposed.XC_MethodReplacement;
import de.robv.android.xposed.XposedBridge;
import de.robv.android.xposed.XposedHelpers;
import de.robv.android.xposed.callbacks.XC_LoadPackage;

/**
 * Restores the "swipe up for global search" gesture that the Chinese build of
 * MIUI/HyperOS Launcher 7.50 removed.
 *
 * Analysis of RELEASE-4.39.9.6369 (old, feature present) vs
 * RELEASE-7.50.06.2610 (new, feature gone) showed the gesture engine is
 * still fully present in the new build:
 *   Workspace.onVerticalFling -> GlobalSearchGestureMonitor.onVerticalFling
 *     -> SearchBarContainer.openSearch("home_up")
 * gated by SearchEdgeLayout.isBottomGlobalSearchEnable(), which in list
 * setting mode is LauncherGestureController.slideUpIsSearch(), i.e. the
 * Settings.System value com.miui.home.preferences.launcher_slideup_gesture
 * equals "global_search".
 *
 * The new Chinese build only removed the feature at three points:
 *   1. GlobalSearchUtil.updateslideUpGestureGlobalSearch() forcibly rewrites
 *      a stored "global_search" slide-up gesture to "no_action" at startup.
 *   2. MiuiHomeSettings (Chinese) no longer offers the global-search entry
 *      in the slide-up gesture list, nor maps it back to "global_search".
 *   3. BaseAllAppsSettingsFragment (Chinese) does the same.
 *
 * This module undoes exactly those three removals, and on first run sets the
 * slide-up gesture to global search once (the value the new build forced to
 * no_action), after which the user can change it freely in launcher settings.
 */
public class MainHook implements IXposedHookLoadPackage {

    private static final String TAG = "SlideUpSearch";
    private static final String LAUNCHER_PACKAGE = "com.miui.home";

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
        // Only the main launcher process hosts the workspace and its settings.
        if (!LAUNCHER_PACKAGE.equals(lpparam.processName)) {
            return;
        }
        ClassLoader cl = lpparam.classLoader;
        hookForcedReset(cl);
        hookSettingsClass(cl, "com.miui.home.settings.MiuiHomeSettings");
        hookSettingsClass(cl, "com.miui.home.settings.BaseAllAppsSettingsFragment");
        XposedBridge.log(TAG + ": hooks installed for " + lpparam.processName);
    }

    /**
     * 1) Stop the startup migration that rewrites global_search -> no_action,
     *    and restore the gesture once so the feature is back immediately.
     */
    private void hookForcedReset(ClassLoader cl) {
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
        } catch (Throwable t) {
            XposedBridge.log(TAG + ": hookForcedReset failed: " + t);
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
                return; // Already restored once; respect the user's later choice.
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

    /**
     * 2) + 3) Put the global-search entry back into the Chinese slide-up
     * gesture settings list and its label -> value map, in the same order
     * the old build used: global search, content center, no action.
     */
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
}
