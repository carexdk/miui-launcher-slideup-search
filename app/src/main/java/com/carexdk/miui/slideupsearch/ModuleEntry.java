package com.carexdk.miui.slideupsearch;

import android.util.Log;

import io.github.libxposed.api.XposedModule;

/**
 * Modern Xposed API (libxposed 102) entry.
 *
 * LSPosed only invokes a module's native_init when the module itself dlopens
 * the library declared in META-INF/xposed/native_init.list inside the target
 * process, so this entry loads libSlideUpSearch.so explicitly. The library
 * does the actual work (patching the 8.01 Dart launcher); no Java hook is
 * installed because the HyperOS Runtime launcher has no ART Activity.
 */
public class ModuleEntry extends XposedModule {

    private static final String TAG = "SlideUpSearch";
    private static final String LIBRARY = "SlideUpSearch";

    @Override
    public void onModuleLoaded(ModuleLoadedParam param) {
        log(Log.INFO, TAG, "java entry loaded in " + param.getProcessName());
        loadNativeLibrary();
    }

    private void loadNativeLibrary() {
        try {
            System.loadLibrary(LIBRARY);
            log(Log.INFO, TAG, "native library loaded");
            return;
        } catch (Throwable first) {
            log(Log.WARN, TAG, "System.loadLibrary failed: " + first);
        }
        try {
            String directory = getModuleApplicationInfo().nativeLibraryDir;
            if (directory != null && !directory.isEmpty()) {
                System.load(directory + "/lib" + LIBRARY + ".so");
                log(Log.INFO, TAG, "native library loaded from " + directory);
                return;
            }
        } catch (Throwable second) {
            log(Log.ERROR, TAG, "absolute native library load failed: " + second);
        }
        log(Log.ERROR, TAG, "native library could not be loaded");
    }
}
