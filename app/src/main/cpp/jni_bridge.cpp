#include <jni.h>
#include <android/native_window_jni.h>
#include <mutex>
#include "tvd_player.h"

static TvdPlayer* gPlayer = nullptr;
static std::mutex gJniMutex;

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeStart(JNIEnv *env, jobject thiz, jobject surface, jstring dev_path, jint channel, jint pixel_format, jboolean uv_swap) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (!gPlayer) {
        gPlayer = new TvdPlayer();
    }
    ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
    if (!window) return JNI_FALSE;

    const char* pathStr = env->GetStringUTFChars(dev_path, nullptr);
    bool res = gPlayer->start(window, pathStr, channel, (uint32_t)pixel_format, (bool)uv_swap);
    env->ReleaseStringUTFChars(dev_path, pathStr);

    return res ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeStop(JNIEnv *env, jobject thiz) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        gPlayer->stop();
        delete gPlayer;
        gPlayer = nullptr;
    }
}

extern "C" JNIEXPORT jint JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeGetSignalStatus(JNIEnv *env, jobject thiz, jstring dev_path, jint channel) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (!gPlayer) {
        gPlayer = new TvdPlayer();
    }
    const char* pathStr = env->GetStringUTFChars(dev_path, nullptr);
    int status = gPlayer->getSignalStatus(pathStr, channel);
    env->ReleaseStringUTFChars(dev_path, pathStr);
    return status;
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeGetTelemetry(JNIEnv *env, jobject thiz, jstring dev_path, jint channel) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (!gPlayer) {
        gPlayer = new TvdPlayer();
    }
    const char* pathStr = env->GetStringUTFChars(dev_path, nullptr);
    TvdTelemetry t;
    bool success = gPlayer->getTelemetry(pathStr, channel, &t);
    env->ReleaseStringUTFChars(dev_path, pathStr);

    jintArray result = env->NewIntArray(9);
    if (!result) return nullptr;

    jint fill[9];
    if (success) {
        fill[0] = t.hasSignal ? 1 : 0;
        fill[1] = t.isPal ? 1 : 0;
        fill[2] = t.combFilter;
        fill[3] = t.agcEnabled ? 1 : 0;
        fill[4] = t.colorKiller ? 1 : 0;
        fill[5] = t.syncMode;
        fill[6] = t.uvSwap ? 1 : 0;
        fill[7] = (jint)t.underruns;
        fill[8] = (jint)t.rawStatus;
    } else {
        fill[0] = -1;
        for (int i = 1; i < 9; ++i) fill[i] = 0;
    }

    env->SetIntArrayRegion(result, 0, 9, fill);
    return result;
}

extern "C" JNIEXPORT jfloatArray JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeGetFpsStats(JNIEnv *env, jobject thiz) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    jfloatArray result = env->NewFloatArray(3);
    if (!result) return nullptr;

    jfloat fill[3] = {0.0f, 0.0f, 0.0f};
    if (gPlayer) {
        TvdFpsStats stats = gPlayer->getFpsStats();
        fill[0] = stats.currentFps;
        fill[1] = stats.avgFps;
        fill[2] = stats.low01Fps;
    }

    env->SetFloatArrayRegion(result, 0, 3, fill);
    return result;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeSetChannel(JNIEnv *env, jobject thiz, jint channel) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        return gPlayer->setChannel(channel) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeSetPixelFormat(JNIEnv *env, jobject thiz, jint format) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        return gPlayer->setPixelFormat((uint32_t)format) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeSetUvSwap(JNIEnv *env, jobject thiz, jboolean swap) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        return gPlayer->setUvSwap((bool)swap) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeSetDeinterlace(JNIEnv *env, jobject thiz, jboolean enabled) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        return gPlayer->setDeinterlace((bool)enabled) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeSetCropTop(JNIEnv *env, jobject thiz, jfloat crop_percent) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        return gPlayer->setCropTop((float)crop_percent) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeIsMockMode(JNIEnv *env, jobject thiz) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        return gPlayer->isMockMode() ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeStartRecordingAvi(JNIEnv *env, jobject thiz, jstring filepath) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (!gPlayer || !filepath) return JNI_FALSE;
    const char* pathStr = env->GetStringUTFChars(filepath, nullptr);
    bool res = gPlayer->startRecordingAvi(pathStr);
    env->ReleaseStringUTFChars(filepath, pathStr);
    return res ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeStopRecordingAvi(JNIEnv *env, jobject thiz) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        gPlayer->stopRecordingAvi();
    }
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeSetCombFilter(JNIEnv *env, jobject thiz, jint mode) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        return gPlayer->setCombFilter((int)mode) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeSetAgc(JNIEnv *env, jobject thiz, jboolean enabled, jboolean color_killer) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        return gPlayer->setAgc((bool)enabled, (bool)color_killer) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeSetSyncMode(JNIEnv *env, jobject thiz, jint mode) {
    std::lock_guard<std::mutex> lock(gJniMutex);
    if (gPlayer) {
        return gPlayer->setSyncMode((int)mode) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}
