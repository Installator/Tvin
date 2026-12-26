#pragma once

#include <android/native_window.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <linux/videodev2.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

#ifndef V4L2_PIX_FMT_NV16
#define V4L2_PIX_FMT_NV16 v4l2_fourcc('N', 'V', '1', '6')
#endif

struct V4l2Buffer {
    void* start = nullptr;
    size_t length = 0;
};

struct TvdTelemetry {
    bool hasSignal = false;
    bool isPal = false;
    int combFilter = 0; // 0=3D/Auto, 1=2D Comb, 2=Notch
    bool agcEnabled = true;
    bool colorKiller = true;
    int syncMode = 0;    // 0=Normal, 1=Fast VCR
    bool uvSwap = true;
    uint32_t underruns = 0;
    uint32_t rawStatus = 0;
};

struct TvdFpsStats {
    float currentFps = 0.0f;
    float avgFps = 0.0f;
    float low01Fps = 0.0f;
};

class TvdPlayer {
public:
    TvdPlayer();
    ~TvdPlayer();

    int getSignalStatus(const char* devPath, int channel);
    bool getTelemetry(const char* devPath, int channel, TvdTelemetry* outTelem);
    TvdFpsStats getFpsStats();
    bool start(ANativeWindow* window, const char* devPath, int channel, uint32_t pixelFormat = V4L2_PIX_FMT_NV12, bool uvSwap = true);
    void stop();
    bool isRunning() const { return mRunning.load(); }
    bool setChannel(int channel);
    bool setPixelFormat(uint32_t format);
    bool setUvSwap(bool swap);
    bool setDeinterlace(bool enabled);
    bool setCropTop(float cropPercent);
    bool setCombFilter(int mode);
    bool setAgc(bool enabled, bool colorKiller);
    bool setSyncMode(int mode);
    bool isMockMode() const { return mMockMode; }

    bool startRecordingAvi(const char* filepath);
    void stopRecordingAvi();
    bool isRecordingAvi() const { return mAviRecording.load(); }

private:
    void captureLoop();
    void renderLoop(std::promise<bool> eglReady);
    bool startWorker();
    void stopWorker();

    bool initV4l2(const char* devPath, int channel);
    void closeV4l2();
    int readStatus(int fd, int channel);

    bool initEgl(ANativeWindow* window);
    void closeEgl();
    bool initGl();
    void renderFrame(const uint8_t* data, int width, int height);
    void renderFrameNV12(const uint8_t* data, int width, int height);
    void renderFrameNV16(const uint8_t* data, int width, int height);
    void generateTestPattern(uint8_t* buffer, int width, int height, int frameIndex);

    ANativeWindow* mWindow = nullptr;
    int mFd = -1;
    int mWidth = 720;
    int mHeight = 576;
    int mCurrentChannel = 0;
    uint32_t mPixelFormat = V4L2_PIX_FMT_NV12;
    bool mUvSwap = true;
    bool mDeinterlace = true;
    float mCropTop = 0.05f; // 5% obrezka сверху
    std::string mDevPath = "/dev/video1";
    bool mMockMode = false;

    std::vector<V4l2Buffer> mBuffers;

    // Triple-buffering: захват пишет в один из 3 буферов, рендер читает из другого.
    // Атомарный индекс готового кадра исключает гонки без мьютекса на копирование.
    static constexpr int kNumBuffers = 3;
    std::vector<std::vector<uint8_t>> mFrameBuffers;
    std::atomic<int> mWriteIdx{0};
    std::atomic<int> mReadyIdx{-1};  // индекс готового кадра, -1 = нет
    std::atomic<bool> mFrameConsumed{true};  // рендер забрал кадр

    std::atomic<bool> mRunning{false};
    std::thread mWorkerThread;  // поток V4L2 захвата
    std::thread mRenderThread;  // поток OpenGL рендеринга

    // EGL & GL (только рабочий поток рендеринга)
    EGLDisplay mEglDisplay = EGL_NO_DISPLAY;
    EGLSurface mEglSurface = EGL_NO_SURFACE;
    EGLContext mEglContext = EGL_NO_CONTEXT;
    EGLConfig  mEglConfig = nullptr;

    // AVI MJPEG / RGB Recording
    std::atomic<bool> mAviRecording{false};
    std::string mAviPendingPath;
    std::mutex mAviMutex;
    void* mAviWriter = nullptr;
    std::vector<uint8_t> mRgbBuffer;
    void processAviRecording(const uint8_t* data, int width, int height);

    // FPS Statistics tracking
    mutable std::mutex mFpsMutex;
    std::chrono::steady_clock::time_point mStreamStartTime;
    std::chrono::steady_clock::time_point mLastFrameTime;
    uint64_t mTotalRenderedFrames = 0;
    std::vector<std::chrono::steady_clock::time_point> mFrameTimestamps;
    std::vector<double> mFrameDurationsMs;

    mutable std::mutex mStateMutex;

    GLuint mProgramNV12 = 0;
    GLuint mProgramNV16 = 0;
    GLuint mTextureY = 0;
    GLuint mTextureUV = 0;
    int mTexWidth = 0;
    int mTexHeight = 0;
    uint32_t mTexFormat = 0;
    EGLint mCachedSurfaceW = -1;
    EGLint mCachedSurfaceH = -1;

    GLint mLocPosNV12 = -1;
    GLint mLocTexCoordNV12 = -1;
    GLint mLocSamplerYNV12 = -1;
    GLint mLocSamplerUVNV12 = -1;
    GLint mLocUvSwapNV12 = -1;
    GLint mLocDeinterlaceNV12 = -1;
    GLint mLocCropTopNV12 = -1;
    GLint mLocTexHeightNV12 = -1;

    GLint mLocPosNV16 = -1;
    GLint mLocTexCoordNV16 = -1;
    GLint mLocSamplerYNV16 = -1;
    GLint mLocSamplerUVNV16 = -1;
    GLint mLocUvSwapNV16 = -1;
    GLint mLocDeinterlaceNV16 = -1;
    GLint mLocCropTopNV16 = -1;
    GLint mLocTexHeightNV16 = -1;
};
