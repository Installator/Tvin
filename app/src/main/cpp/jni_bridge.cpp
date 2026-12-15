#include <jni.h>
#include <android/native_window_jni.h>
#include "tvd_player.h"

static TvdPlayer* gPlayer = nullptr;

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeStart(JNIEnv *env, jobject thiz, jobject surface, jstring dev_path, jint channel) {
    if (!gPlayer) {
        gPlayer = new TvdPlayer();
    }
    ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
    if (!window) return JNI_FALSE;

    const char* pathStr = env->GetStringUTFChars(dev_path, nullptr);
    bool res = gPlayer->start(window, pathStr, channel);
    env->ReleaseStringUTFChars(dev_path, pathStr);

    return res ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeStop(JNIEnv *env, jobject thiz) {
    if (gPlayer) {
        gPlayer->stop();
        delete gPlayer;
        gPlayer = nullptr;
    }
}

extern "C" JNIEXPORT jint JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeGetSignalStatus(JNIEnv *env, jobject thiz, jstring dev_path, jint channel) {
    if (!gPlayer) {
        gPlayer = new TvdPlayer();
    }
    const char* pathStr = env->GetStringUTFChars(dev_path, nullptr);
    int status = gPlayer->getSignalStatus(pathStr, channel);
    env->ReleaseStringUTFChars(dev_path, pathStr);
    return status;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeSetChannel(JNIEnv *env, jobject thiz, jint channel) {
    if (gPlayer) {
        return gPlayer->setChannel(channel) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_vedmid_sunxi_1tvin_TvdPlayer_nativeIsMockMode(JNIEnv *env, jobject thiz) {
    if (gPlayer) {
        return gPlayer->isMockMode() ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}
