#pragma once

#include <android/native_window.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <string>
#include <vector>

struct V4l2Buffer {
    void* start = nullptr;
    size_t length = 0;
};

class TvdPlayer {
public:
    TvdPlayer();
    ~TvdPlayer();

    int getSignalStatus(const char* devPath, int channel);
    bool start(ANativeWindow* window, const char* devPath, int channel);
    void stop();
    bool isRunning() const { return mRunning.load(); }
    void setChannel(int channel);
    bool isMockMode() const { return mMockMode; }

private:
    void captureLoop();
    bool initV4l2(const char* devPath, int channel);
    void closeV4l2();
    bool initEgl(ANativeWindow* window);
    void closeEgl();
    bool initGl();
    void renderFrameNV12(const uint8_t* data, int width, int height);
    void generateTestPattern(uint8_t* buffer, int width, int height, int frameIndex);

    ANativeWindow* mWindow = nullptr;
    int mFd = -1;
    int mWidth = 720;
    int mHeight = 576;
    int mCurrentChannel = 0;
    std::string mDevPath = "/dev/video1";
    bool mMockMode = false;

    std::vector<V4l2Buffer> mBuffers;

    std::atomic<bool> mRunning{false};
    std::thread mWorkerThread;

    // EGL & GL
    EGLDisplay mEglDisplay = EGL_NO_DISPLAY;
    EGLSurface mEglSurface = EGL_NO_SURFACE;
    EGLContext mEglContext = EGL_NO_CONTEXT;

    GLuint mProgram = 0;
    GLuint mTextureY = 0;
    GLuint mTextureUV = 0;
    GLint mLocPos = -1;
    GLint mLocTexCoord = -1;
    GLint mLocSamplerY = -1;
    GLint mLocSamplerUV = -1;
};
