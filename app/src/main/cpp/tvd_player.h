#pragma once

#include <android/native_window.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <atomic>
#include <cstdint>
#include <future>
#include <thread>
#include <string>
#include <vector>

struct V4l2Buffer {
    void* start = nullptr;
    size_t length = 0;
};

// Все публичные методы вызываются из одного (UI) потока через JNI.
// EGL/GL живут только в рабочем потоке (captureLoop).
class TvdPlayer {
public:
    TvdPlayer();
    ~TvdPlayer();

    // Возвращает байт статуса TVD (bit0 = захват сигнала, bit4 = PAL) или -1 при ошибке.
    int getSignalStatus(const char* devPath, int channel);
    bool start(ANativeWindow* window, const char* devPath, int channel);
    void stop();
    bool isRunning() const { return mRunning.load(); }
    bool setChannel(int channel);
    bool isMockMode() const { return mMockMode; }

private:
    void captureLoop(std::promise<bool> eglReady);
    bool startWorker();
    void stopWorker();

    bool initV4l2(const char* devPath, int channel);
    void closeV4l2();
    int readStatus(int fd, int channel);

    bool initEgl(ANativeWindow* window);
    void closeEgl();
    bool initGl();
    void renderFrameNV12(const uint8_t* data, int width, int height);
    void generateTestPattern(uint8_t* buffer, int width, int height, int frameIndex);

    ANativeWindow* mWindow = nullptr;   // владеем ссылкой (ANativeWindow_fromSurface)
    int mFd = -1;
    int mWidth = 720;
    int mHeight = 576;
    int mCurrentChannel = 0;
    std::string mDevPath = "/dev/video1";
    bool mMockMode = false;

    std::vector<V4l2Buffer> mBuffers;
    std::vector<uint8_t> mFrame;        // копия кадра, чтобы сразу вернуть буфер драйверу

    std::atomic<bool> mRunning{false};
    std::thread mWorkerThread;

    // EGL & GL (только рабочий поток)
    EGLDisplay mEglDisplay = EGL_NO_DISPLAY;
    EGLSurface mEglSurface = EGL_NO_SURFACE;
    EGLContext mEglContext = EGL_NO_CONTEXT;

    GLuint mProgram = 0;
    GLuint mTextureY = 0;
    GLuint mTextureUV = 0;
    int mTexWidth = 0;
    int mTexHeight = 0;
    GLint mLocPos = -1;
    GLint mLocTexCoord = -1;
    GLint mLocSamplerY = -1;
    GLint mLocSamplerUV = -1;
};
