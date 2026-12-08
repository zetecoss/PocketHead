package com.pockethead.app;

/** Native audio engine (see cpp/audio.cpp). */
final class Engine {
    static {
        System.loadLibrary("pockethead");
    }

    static native String start(int inputId, int outputId, int channel, int bursts);
    static native void stop();
    static native void set(int param, float value);
    static native String loadModel(String path);
    static native String loadIr(String path);
    static native void clearIr();
    static native void clearModel();
    static native String status(boolean wantPitch);
    static native float saveRiff(String wetPath, String dryPath);
}
