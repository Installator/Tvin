#include "tvd_player.h"
#include <android/log.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <linux/videodev2.h>
#include <cstring>
#include <cerrno>
#include <cstdlib>
#include <chrono>

#define LOG_TAG "TvdPlayer"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#ifndef V4L2_BUF_TYPE_PRIVATE
#define V4L2_BUF_TYPE_PRIVATE 0x80
#endif

#define TVD_UV_SWAP 0

// Драйвер кладёт статус канала i в raw_data[16 + i]:
// bit0 = сигнал захвачен, bit4 = PAL (см. TVD_get_status в bsp_tvd.c)
#define PRIV_STATUS(ch) (16 + (ch))
#define STATUS_LOCKED (1 << 0)
#define STATUS_PAL    (1 << 4)
#define MAX_CHANNELS  4

typedef EGLBoolean (EGLAPIENTRYP PFNEGLPRESENTATIONTIMEANDROIDPROC) (EGLDisplay dpy, EGLSurface surface, EGLnsecsANDROID time);
static PFNEGLPRESENTATIONTIMEANDROIDPROC gEglPresentationTimeANDROID = nullptr;

static int xioctl(int fd, unsigned long request, void *arg) {
    int r;
    do {
        r = ioctl(fd, request, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

static const char* VERTEX_SHADER = R"(
attribute vec4 aPosition;
attribute vec2 aTexCoord;
varying vec2 vTexCoord;
void main() {
    gl_Position = aPosition;
    vTexCoord = aTexCoord;
}
)";

static const char* FRAGMENT_SHADER_NV12 = R"(
precision mediump float;
varying vec2 vTexCoord;
uniform sampler2D uTextureY;
uniform sampler2D uTextureUV;
uniform float uUvSwap;
uniform float uDeinterlace;
uniform float uCropTop;
uniform float uTexHeight;

void main() {
    vec2 tc = vTexCoord;
    if (uCropTop > 0.001) {
        tc.y = uCropTop + vTexCoord.y * (1.0 - uCropTop);
    }

    float dy = 1.0 / max(uTexHeight, 1.0);
    float y;
    vec2 rawUV;

    if (uDeinterlace > 0.5) {
        float yCenter = texture2D(uTextureY, tc).r;
        float yTop    = texture2D(uTextureY, tc + vec2(0.0, -dy)).r;
        float yBottom = texture2D(uTextureY, tc + vec2(0.0,  dy)).r;
        y = 0.5 * yCenter + 0.25 * (yTop + yBottom);

        vec2 uvCenter = texture2D(uTextureUV, tc).ra;
        vec2 uvTop    = texture2D(uTextureUV, tc + vec2(0.0, -dy)).ra;
        vec2 uvBottom = texture2D(uTextureUV, tc + vec2(0.0,  dy)).ra;
        rawUV = (0.5 * uvCenter + 0.25 * (uvTop + uvBottom)) - vec2(0.5, 0.5);
    } else {
        y = texture2D(uTextureY, tc).r;
        rawUV = texture2D(uTextureUV, tc).ra - vec2(0.5, 0.5);
    }

    vec2 uv = (uUvSwap > 0.5) ? vec2(rawUV.y, rawUV.x) : rawUV;
    float r = y + 1.402 * uv.y;
    float g = y - 0.34414 * uv.x - 0.71414 * uv.y;
    float b = y + 1.772 * uv.x;
    gl_FragColor = vec4(r, g, b, 1.0);
}
)";

static const char* FRAGMENT_SHADER_NV16 = R"(
precision mediump float;
varying vec2 vTexCoord;
uniform sampler2D uTextureY;
uniform sampler2D uTextureUV;
uniform float uUvSwap;
uniform float uDeinterlace;
uniform float uCropTop;
uniform float uTexHeight;

void main() {
    vec2 tc = vTexCoord;
    if (uCropTop > 0.001) {
        tc.y = uCropTop + vTexCoord.y * (1.0 - uCropTop);
    }

    float dy = 1.0 / max(uTexHeight, 1.0);
    float y;
    vec2 rawUV;

    if (uDeinterlace > 0.5) {
        float yCenter = texture2D(uTextureY, tc).r;
        float yTop    = texture2D(uTextureY, tc + vec2(0.0, -dy)).r;
        float yBottom = texture2D(uTextureY, tc + vec2(0.0,  dy)).r;
        y = 0.5 * yCenter + 0.25 * (yTop + yBottom);

        vec2 uvCenter = texture2D(uTextureUV, tc).ra;
        vec2 uvTop    = texture2D(uTextureUV, tc + vec2(0.0, -dy)).ra;
        vec2 uvBottom = texture2D(uTextureUV, tc + vec2(0.0,  dy)).ra;
        rawUV = (0.5 * uvCenter + 0.25 * (uvTop + uvBottom)) - vec2(0.5, 0.5);
    } else {
        y = texture2D(uTextureY, tc).r;
        rawUV = texture2D(uTextureUV, tc).ra - vec2(0.5, 0.5);
    }

    vec2 uv = (uUvSwap > 0.5) ? vec2(rawUV.y, rawUV.x) : rawUV;
    float r = y + 1.402 * uv.y;
    float g = y - 0.34414 * uv.x - 0.71414 * uv.y;
    float b = y + 1.772 * uv.x;
    gl_FragColor = vec4(r, g, b, 1.0);
}
)";

static const GLfloat VERTICES[] = {
    -1.0f, -1.0f,
     1.0f, -1.0f,
    -1.0f,  1.0f,
     1.0f,  1.0f
};

static const GLfloat TEX_COORDS[] = {
    0.0f, 1.0f,
    1.0f, 1.0f,
    0.0f, 0.0f,
    1.0f, 0.0f
};

TvdPlayer::TvdPlayer() {}

TvdPlayer::~TvdPlayer() {
    stop();
}

// ---------------------------------------------------------------- V4L2

int TvdPlayer::readStatus(int fd, int channel) {
    if (channel < 0 || channel >= MAX_CHANNELS) return -1;

    struct v4l2_format f;
    memset(&f, 0, sizeof(f));
    f.type = V4L2_BUF_TYPE_PRIVATE;
    if (xioctl(fd, VIDIOC_G_FMT, &f) < 0) {
        LOGE("VIDIOC_G_FMT(private) failed: %s", strerror(errno));
        return -1;
    }
    return f.fmt.raw_data[PRIV_STATUS(channel)];
}

int TvdPlayer::getSignalStatus(const char* devPath, int channel) {
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (mMockMode) {
        return STATUS_LOCKED | STATUS_PAL;
    }
    if (mFd >= 0) {
        return readStatus(mFd, channel);
    }

    int fd = open(devPath, O_RDWR | O_NONBLOCK, 0);
    if (fd < 0) {
        LOGE("open %s for status failed: %s", devPath, strerror(errno));
        return -1;
    }
    int st = readStatus(fd, channel);
    close(fd);
    return st;
}

bool TvdPlayer::getTelemetry(const char* devPath, int channel, TvdTelemetry* outTelem) {
    if (!outTelem) return false;
    std::lock_guard<std::mutex> lock(mStateMutex);

    if (mMockMode) {
        outTelem->hasSignal = true;
        outTelem->isPal = true;
        outTelem->combFilter = 0;
        outTelem->agcEnabled = true;
        outTelem->colorKiller = true;
        outTelem->syncMode = 0;
        outTelem->uvSwap = mUvSwap;
        outTelem->underruns = 0;
        outTelem->rawStatus = 0x00040000;
        return true;
    }

    int targetFd = mFd;
    bool openedHere = false;

    if (targetFd < 0) {
        const char* path = (devPath && devPath[0]) ? devPath : mDevPath.c_str();
        targetFd = open(path, O_RDWR | O_NONBLOCK, 0);
        if (targetFd < 0) return false;
        openedHere = true;
    }

    struct v4l2_format f;
    memset(&f, 0, sizeof(f));
    f.type = V4L2_BUF_TYPE_PRIVATE;

    bool res = false;
    if (xioctl(targetFd, VIDIOC_G_FMT, &f) >= 0) {
        int statusByte = f.fmt.raw_data[PRIV_STATUS(channel)];
        outTelem->hasSignal = (statusByte >= 0) && ((statusByte & STATUS_LOCKED) != 0);
        outTelem->isPal = (statusByte >= 0) && ((statusByte & STATUS_PAL) != 0);

        if (channel >= 0 && channel < 4) {
            uint32_t rawSt = (uint32_t)f.fmt.raw_data[20 + channel * 4 + 0] |
                            ((uint32_t)f.fmt.raw_data[20 + channel * 4 + 1] << 8) |
                            ((uint32_t)f.fmt.raw_data[20 + channel * 4 + 2] << 16) |
                            ((uint32_t)f.fmt.raw_data[20 + channel * 4 + 3] << 24);
            outTelem->rawStatus = rawSt;
        }

        outTelem->combFilter = f.fmt.raw_data[36];
        outTelem->uvSwap = (f.fmt.raw_data[37] != 0);
        outTelem->underruns = (uint32_t)f.fmt.raw_data[38] | ((uint32_t)f.fmt.raw_data[39] << 8);
        outTelem->agcEnabled = true;
        outTelem->colorKiller = true;
        outTelem->syncMode = 0;

        res = true;
    }

    if (openedHere) {
        close(targetFd);
    }
    return res;
}

TvdFpsStats TvdPlayer::getFpsStats() {
    std::lock_guard<std::mutex> lock(mFpsMutex);
    TvdFpsStats stats;

    if (!mRunning.load() || mTotalRenderedFrames == 0) {
        return stats;
    }

    auto now = std::chrono::steady_clock::now();

    // 1. Current FPS (кадры за последнюю секунду)
    auto oneSecAgo = now - std::chrono::milliseconds(1000);
    int countInLastSec = 0;
    for (auto it = mFrameTimestamps.rbegin(); it != mFrameTimestamps.rend(); ++it) {
        if (*it >= oneSecAgo) {
            countInLastSec++;
        } else {
            break;
        }
    }

    if (!mFrameTimestamps.empty() && (now - mFrameTimestamps.back()) > std::chrono::milliseconds(1000)) {
        stats.currentFps = 0.0f;
    } else {
        stats.currentFps = static_cast<float>(countInLastSec);
    }

    // 2. Average FPS (всего кадров / время работы)
    double totalSec = std::chrono::duration<double>(now - mStreamStartTime).count();
    if (totalSec > 0.1) {
        stats.avgFps = static_cast<float>(static_cast<double>(mTotalRenderedFrames) / totalSec);
    } else {
        stats.avgFps = stats.currentFps;
    }

    // 3. 0.1% Low FPS (99.9-й перцентиль времени кадра за последние 500 кадров)
    if (!mFrameDurationsMs.empty()) {
        std::vector<double> sortedDurations = mFrameDurationsMs;
        std::sort(sortedDurations.begin(), sortedDurations.end());

        size_t pIndex = static_cast<size_t>(0.999 * (sortedDurations.size() - 1));
        if (pIndex >= sortedDurations.size()) {
            pIndex = sortedDurations.size() - 1;
        }

        double worstFrametimeMs = sortedDurations[pIndex];
        if (worstFrametimeMs > 0.001) {
            stats.low01Fps = static_cast<float>(1000.0 / worstFrametimeMs);
        } else {
            stats.low01Fps = stats.currentFps;
        }
    } else {
        stats.low01Fps = stats.currentFps;
    }

    return stats;
}

bool TvdPlayer::initV4l2(const char* devPath, int channel) {
    mMockMode = false;

    mFd = open(devPath, O_RDWR, 0);
    if (mFd < 0) {
        int err = errno;
        if (err == ENOENT) {
            LOGI("Device %s not found. Enabling Emulator Mock Mode (Test Pattern)", devPath);
            mMockMode = true;
            mWidth = 720;
            mHeight = 576;
            return true;
        }
        LOGE("open %s failed: %s", devPath, strerror(err));
        return false;
    }

    int input = channel;
    if (xioctl(mFd, VIDIOC_S_INPUT, &input) < 0) {
        LOGE("VIDIOC_S_INPUT %d failed: %s", channel, strerror(errno));
        closeV4l2();
        return false;
    }

    // Даем ТВ-декодеру время захватить сигнал после переключения канала
    int status = -1;
    for (int i = 0; i < 10; ++i) {
        status = readStatus(mFd, channel);
        if (status >= 0 && (status & STATUS_LOCKED)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    bool isPal = true;
    if (status >= 0 && (status & STATUS_LOCKED)) {
        isPal = (status & STATUS_PAL) != 0;
        LOGI("Signal locked before S_FMT: %s (status=0x%02x)", isPal ? "PAL" : "NTSC", status);
    } else {
        LOGI("Signal not locked yet (status=0x%02x), defaulting to PAL 720x576", status);
    }

    mWidth = 720;
    mHeight = isPal ? 576 : 480;

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = mWidth;
    fmt.fmt.pix.height = mHeight;
    fmt.fmt.pix.pixelformat = mPixelFormat;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;

    if (xioctl(mFd, VIDIOC_S_FMT, &fmt) < 0) {
        LOGE("VIDIOC_S_FMT failed (format 0x%08x, %dx%d): %s", mPixelFormat, mWidth, mHeight, strerror(errno));
        closeV4l2();
        return false;
    }

    mWidth = fmt.fmt.pix.width;
    mHeight = fmt.fmt.pix.height;
    mPixelFormat = fmt.fmt.pix.pixelformat;

    // После VIDIOC_S_FMT драйвер сбрасывает чип TVD.
    // Выдерживаем паузу и проверяем, не определилась ли система как NTSC вместо PAL (или наоборот)
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    status = readStatus(mFd, channel);
    if (status >= 0 && (status & STATUS_LOCKED)) {
        bool lockedPal = (status & STATUS_PAL) != 0;
        int targetHeight = lockedPal ? 576 : 480;
        if (targetHeight != mHeight) {
            LOGI("Signal system re-checked after S_FMT: %s (height %d -> %d). Re-applying S_FMT...",
                 lockedPal ? "PAL" : "NTSC", mHeight, targetHeight);
            mHeight = targetHeight;
            fmt.fmt.pix.height = mHeight;
            if (xioctl(mFd, VIDIOC_S_FMT, &fmt) >= 0) {
                mWidth = fmt.fmt.pix.width;
                mHeight = fmt.fmt.pix.height;
                mPixelFormat = fmt.fmt.pix.pixelformat;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }

    // Всегда сбрасываем hardware UV swap в 0 на уровне драйвера,
    // чтобы драйвер всегда выдавал стандартный NV12/NV16.
    struct v4l2_streamparm p;
    memset(&p, 0, sizeof(p));
    p.type = V4L2_BUF_TYPE_PRIVATE;
    p.parm.raw_data[0] = TVD_UV_SWAP;
    p.parm.raw_data[1] = 0;
    if (xioctl(mFd, VIDIOC_S_PARM, &p) < 0) {
        LOGI("Resetting hardware TVD_UV_SWAP=0 returned: %s", strerror(errno));
    }

    const bool isNv16 = (mPixelFormat == V4L2_PIX_FMT_NV16);
    const size_t frameSize = isNv16 ? ((size_t)mWidth * mHeight * 2) : ((size_t)mWidth * mHeight * 3 / 2);
    LOGI("V4L2 format confirmed: %dx%d (%s), frame %zu bytes", mWidth, mHeight, isNv16 ? "NV16" : "NV12", frameSize);

    // 8 буферов MMAP
    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = 8;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;

    if (xioctl(mFd, VIDIOC_REQBUFS, &req) < 0 || req.count < 2) {
        LOGE("VIDIOC_REQBUFS failed: %s (count=%u)", strerror(errno), req.count);
        closeV4l2();
        return false;
    }

    mBuffers.resize(req.count);
    for (size_t i = 0; i < req.count; ++i) {
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        if (xioctl(mFd, VIDIOC_QUERYBUF, &buf) < 0) {
            LOGE("VIDIOC_QUERYBUF %zu failed: %s", i, strerror(errno));
            closeV4l2();
            return false;
        }

        if (buf.length < frameSize) {
            LOGE("Buffer %zu too small: %u < %zu", i, buf.length, frameSize);
            closeV4l2();
            return false;
        }

        void* p_mem = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, mFd, buf.m.offset);
        if (p_mem == MAP_FAILED) {
            LOGE("mmap failed for buffer %zu: %s", i, strerror(errno));
            closeV4l2();
            return false;
        }
        mBuffers[i].start = p_mem;
        mBuffers[i].length = buf.length;

        if (xioctl(mFd, VIDIOC_QBUF, &buf) < 0) {
            LOGE("VIDIOC_QBUF %zu failed: %s", i, strerror(errno));
            closeV4l2();
            return false;
        }
    }

    // Triple-buffering: 3 кадра для захвата
    mFrameBuffers.resize(kNumBuffers);
    for (auto& buf : mFrameBuffers) {
        buf.resize(frameSize);
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(mFd, VIDIOC_STREAMON, &type) < 0) {
        LOGE("VIDIOC_STREAMON failed: %s", strerror(errno));
        closeV4l2();
        return false;
    }

    LOGI("V4L2 initialized and streaming started (channel %d, %s, %dx%d, buffers %zu)",
         channel, isNv16 ? "NV16" : "NV12", mWidth, mHeight, mBuffers.size());
    return true;
}

void TvdPlayer::closeV4l2() {
    if (mFd >= 0) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        xioctl(mFd, VIDIOC_STREAMOFF, &type);

        for (auto& buf : mBuffers) {
            if (buf.start) {
                munmap(buf.start, buf.length);
            }
        }
        mBuffers.clear();

        struct v4l2_requestbuffers req;
        memset(&req, 0, sizeof(req));
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        xioctl(mFd, VIDIOC_REQBUFS, &req);

        close(mFd);
        mFd = -1;
    }
    mBuffers.clear();
}

// ---------------------------------------------------------------- EGL / GL

static GLuint loadShader(GLenum type, const char* shaderSrc) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &shaderSrc, nullptr);
    glCompileShader(shader);
    GLint compiled = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char log[512] = {0};
        glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
        LOGE("Shader compile error: %s", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

bool TvdPlayer::initGl() {
    GLuint vertShader = loadShader(GL_VERTEX_SHADER, VERTEX_SHADER);
    GLuint fragShaderNV12 = loadShader(GL_FRAGMENT_SHADER, FRAGMENT_SHADER_NV12);
    GLuint fragShaderNV16 = loadShader(GL_FRAGMENT_SHADER, FRAGMENT_SHADER_NV16);
    if (!vertShader || !fragShaderNV12 || !fragShaderNV16) return false;

    // NV12 Program
    mProgramNV12 = glCreateProgram();
    glAttachShader(mProgramNV12, vertShader);
    glAttachShader(mProgramNV12, fragShaderNV12);
    glLinkProgram(mProgramNV12);
    glDeleteShader(fragShaderNV12);

    // NV16 Program
    mProgramNV16 = glCreateProgram();
    glAttachShader(mProgramNV16, vertShader);
    glAttachShader(mProgramNV16, fragShaderNV16);
    glLinkProgram(mProgramNV16);
    glDeleteShader(fragShaderNV16);

    glDeleteShader(vertShader);

    GLint linked = 0;
    glGetProgramiv(mProgramNV12, GL_LINK_STATUS, &linked);
    if (!linked) {
        LOGE("Error linking NV12 program");
        return false;
    }
    glGetProgramiv(mProgramNV16, GL_LINK_STATUS, &linked);
    if (!linked) {
        LOGE("Error linking NV16 program");
        return false;
    }

    mLocPosNV12 = glGetAttribLocation(mProgramNV12, "aPosition");
    mLocTexCoordNV12 = glGetAttribLocation(mProgramNV12, "aTexCoord");
    mLocSamplerYNV12 = glGetUniformLocation(mProgramNV12, "uTextureY");
    mLocSamplerUVNV12 = glGetUniformLocation(mProgramNV12, "uTextureUV");
    mLocUvSwapNV12 = glGetUniformLocation(mProgramNV12, "uUvSwap");
    mLocDeinterlaceNV12 = glGetUniformLocation(mProgramNV12, "uDeinterlace");
    mLocCropTopNV12 = glGetUniformLocation(mProgramNV12, "uCropTop");
    mLocTexHeightNV12 = glGetUniformLocation(mProgramNV12, "uTexHeight");

    mLocPosNV16 = glGetAttribLocation(mProgramNV16, "aPosition");
    mLocTexCoordNV16 = glGetAttribLocation(mProgramNV16, "aTexCoord");
    mLocSamplerYNV16 = glGetUniformLocation(mProgramNV16, "uTextureY");
    mLocSamplerUVNV16 = glGetUniformLocation(mProgramNV16, "uTextureUV");
    mLocUvSwapNV16 = glGetUniformLocation(mProgramNV16, "uUvSwap");
    mLocDeinterlaceNV16 = glGetUniformLocation(mProgramNV16, "uDeinterlace");
    mLocCropTopNV16 = glGetUniformLocation(mProgramNV16, "uCropTop");
    mLocTexHeightNV16 = glGetUniformLocation(mProgramNV16, "uTexHeight");

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    GLuint* textures[] = { &mTextureY, &mTextureUV };
    for (GLuint* t : textures) {
        glGenTextures(1, t);
        glBindTexture(GL_TEXTURE_2D, *t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    mTexWidth = 0;
    mTexHeight = 0;
    mTexFormat = 0;
    return true;
}

bool TvdPlayer::initEgl(ANativeWindow* window) {
    if (!window) return false;

    mEglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (mEglDisplay == EGL_NO_DISPLAY) {
        LOGE("eglGetDisplay failed");
        return false;
    }

    if (!eglInitialize(mEglDisplay, nullptr, nullptr)) {
        LOGE("eglInitialize failed: 0x%x", eglGetError());
        return false;
    }

    const EGLint attribs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_BLUE_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_RED_SIZE, 8,
        EGL_NONE
    };

    EGLConfig config;
    EGLint numConfigs = 0;
    if (!eglChooseConfig(mEglDisplay, attribs, &config, 1, &numConfigs) || numConfigs <= 0) {
        LOGE("eglChooseConfig failed: 0x%x", eglGetError());
        return false;
    }
    mEglConfig = config;
    gEglPresentationTimeANDROID = (PFNEGLPRESENTATIONTIMEANDROIDPROC) eglGetProcAddress("eglPresentationTimeANDROID");

    mEglSurface = eglCreateWindowSurface(mEglDisplay, config, window, nullptr);
    if (mEglSurface == EGL_NO_SURFACE) {
        LOGE("eglCreateWindowSurface failed: 0x%x", eglGetError());
        return false;
    }

    const EGLint contextAttribs[] = {
        EGL_CONTEXT_CLIENT_VERSION, 2,
        EGL_NONE
    };

    mEglContext = eglCreateContext(mEglDisplay, config, EGL_NO_CONTEXT, contextAttribs);
    if (mEglContext == EGL_NO_CONTEXT) {
        LOGE("eglCreateContext failed: 0x%x", eglGetError());
        return false;
    }

    if (!eglMakeCurrent(mEglDisplay, mEglSurface, mEglSurface, mEglContext)) {
        LOGE("eglMakeCurrent failed: 0x%x", eglGetError());
        return false;
    }

    eglSwapInterval(mEglDisplay, 1);

    mCachedSurfaceW = -1;
    mCachedSurfaceH = -1;

    return initGl();
}

void TvdPlayer::closeEgl() {
    if (mEglDisplay != EGL_NO_DISPLAY) {
        if (mEglContext != EGL_NO_CONTEXT) {
            if (mTextureY) glDeleteTextures(1, &mTextureY);
            if (mTextureUV) glDeleteTextures(1, &mTextureUV);
            if (mProgramNV12) glDeleteProgram(mProgramNV12);
            if (mProgramNV16) glDeleteProgram(mProgramNV16);
        }
        eglMakeCurrent(mEglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (mEglContext != EGL_NO_CONTEXT) {
            eglDestroyContext(mEglDisplay, mEglContext);
        }
        if (mEglSurface != EGL_NO_SURFACE) {
            eglDestroySurface(mEglDisplay, mEglSurface);
        }
        eglTerminate(mEglDisplay);
    }
    mEglContext = EGL_NO_CONTEXT;
    mEglSurface = EGL_NO_SURFACE;
    mEglDisplay = EGL_NO_DISPLAY;
    mTextureY = mTextureUV = mProgramNV12 = mProgramNV16 = 0;
    mTexWidth = mTexHeight = 0;
    mTexFormat = 0;
    mCachedSurfaceW = -1;
    mCachedSurfaceH = -1;
}

void TvdPlayer::renderFrame(const uint8_t* data, int width, int height) {
    processAviRecording(data, width, height);
    if (mPixelFormat == V4L2_PIX_FMT_NV16) {
        renderFrameNV16(data, width, height);
    } else {
        renderFrameNV12(data, width, height);
    }
}

void TvdPlayer::renderFrameNV12(const uint8_t* data, int width, int height) {
    if (!mProgramNV12) return;

    EGLint sw = mCachedSurfaceW;
    EGLint sh = mCachedSurfaceH;
    if (sw <= 0 || sh <= 0) {
        eglQuerySurface(mEglDisplay, mEglSurface, EGL_WIDTH, &sw);
        eglQuerySurface(mEglDisplay, mEglSurface, EGL_HEIGHT, &sh);
        if (sw <= 0 || sh <= 0) return;
        mCachedSurfaceW = sw;
        mCachedSurfaceH = sh;
    }

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    int vw = sw, vh = sh;
    if (sw * 3 > sh * 4) {
        vw = sh * 4 / 3;
    } else {
        vh = sw * 3 / 4;
    }
    glViewport((sw - vw) / 2, (sh - vh) / 2, vw, vh);

    glUseProgram(mProgramNV12);

    const uint8_t* yPlane = data;
    const uint8_t* uvPlane = data + (width * height);

    const bool realloc = (width != mTexWidth || height != mTexHeight || mTexFormat != V4L2_PIX_FMT_NV12);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, mTextureY);
    if (realloc) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, width, height, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, nullptr);
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_LUMINANCE, GL_UNSIGNED_BYTE, yPlane);
    glUniform1i(mLocSamplerYNV12, 0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, mTextureUV);
    if (realloc) {
        // NV12: Хрома half-height (height / 2)
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, width / 2, height / 2, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, nullptr);
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width / 2, height / 2, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, uvPlane);
    glUniform1i(mLocSamplerUVNV12, 1);

    if (mLocUvSwapNV12 >= 0) glUniform1f(mLocUvSwapNV12, mUvSwap ? 1.0f : 0.0f);
    if (mLocDeinterlaceNV12 >= 0) glUniform1f(mLocDeinterlaceNV12, mDeinterlace ? 1.0f : 0.0f);
    if (mLocCropTopNV12 >= 0) glUniform1f(mLocCropTopNV12, mCropTop);
    if (mLocTexHeightNV12 >= 0) glUniform1f(mLocTexHeightNV12, (float)height);

    if (realloc) {
        mTexWidth = width;
        mTexHeight = height;
        mTexFormat = V4L2_PIX_FMT_NV12;
    }

    glVertexAttribPointer(mLocPosNV12, 2, GL_FLOAT, GL_FALSE, 0, VERTICES);
    glEnableVertexAttribArray(mLocPosNV12);

    glVertexAttribPointer(mLocTexCoordNV12, 2, GL_FLOAT, GL_FALSE, 0, TEX_COORDS);
    glEnableVertexAttribArray(mLocTexCoordNV12);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    eglSwapBuffers(mEglDisplay, mEglSurface);
}

void TvdPlayer::renderFrameNV16(const uint8_t* data, int width, int height) {
    if (!mProgramNV16) return;

    EGLint sw = mCachedSurfaceW;
    EGLint sh = mCachedSurfaceH;
    if (sw <= 0 || sh <= 0) {
        eglQuerySurface(mEglDisplay, mEglSurface, EGL_WIDTH, &sw);
        eglQuerySurface(mEglDisplay, mEglSurface, EGL_HEIGHT, &sh);
        if (sw <= 0 || sh <= 0) return;
        mCachedSurfaceW = sw;
        mCachedSurfaceH = sh;
    }

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    int vw = sw, vh = sh;
    if (sw * 3 > sh * 4) {
        vw = sh * 4 / 3;
    } else {
        vh = sw * 3 / 4;
    }
    glViewport((sw - vw) / 2, (sh - vh) / 2, vw, vh);

    glUseProgram(mProgramNV16);

    const uint8_t* yPlane = data;
    const uint8_t* uvPlane = data + (width * height);

    const bool realloc = (width != mTexWidth || height != mTexHeight || mTexFormat != V4L2_PIX_FMT_NV16);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, mTextureY);
    if (realloc) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, width, height, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, nullptr);
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_LUMINANCE, GL_UNSIGNED_BYTE, yPlane);
    glUniform1i(mLocSamplerYNV16, 0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, mTextureUV);
    if (realloc) {
        // NV16: Хрома full-height (height), по 2 байта на пиксель по ширине (width / 2 texels)
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, width / 2, height, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, nullptr);
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width / 2, height, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, uvPlane);
    glUniform1i(mLocSamplerUVNV16, 1);

    if (mLocUvSwapNV16 >= 0) glUniform1f(mLocUvSwapNV16, mUvSwap ? 1.0f : 0.0f);
    if (mLocDeinterlaceNV16 >= 0) glUniform1f(mLocDeinterlaceNV16, mDeinterlace ? 1.0f : 0.0f);
    if (mLocCropTopNV16 >= 0) glUniform1f(mLocCropTopNV16, mCropTop);
    if (mLocTexHeightNV16 >= 0) glUniform1f(mLocTexHeightNV16, (float)height);

    if (realloc) {
        mTexWidth = width;
        mTexHeight = height;
        mTexFormat = V4L2_PIX_FMT_NV16;
    }

    glVertexAttribPointer(mLocPosNV16, 2, GL_FLOAT, GL_FALSE, 0, VERTICES);
    glEnableVertexAttribArray(mLocPosNV16);

    glVertexAttribPointer(mLocTexCoordNV16, 2, GL_FLOAT, GL_FALSE, 0, TEX_COORDS);
    glEnableVertexAttribArray(mLocTexCoordNV16);

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    eglSwapBuffers(mEglDisplay, mEglSurface);
}

void TvdPlayer::generateTestPattern(uint8_t* buffer, int width, int height, int frameIndex) {
    uint8_t* yPlane = buffer;
    uint8_t* uvPlane = buffer + (width * height);

    static const uint8_t barsY[] = { 235, 210, 170, 145, 106, 81,  41,  16 };
    static const uint8_t barsU[] = { 128,  16, 166,  54, 202, 90, 240, 128 };
    static const uint8_t barsV[] = { 128, 146,  16,  34, 222, 240, 110, 128 };

    int barWidth = width / 8;
    if (barWidth <= 0) barWidth = 1;
    int movingX = (frameIndex * 8) % width;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            int barIdx = (x / barWidth) % 8;
            uint8_t luma = barsY[barIdx];
            if (std::abs(x - movingX) < 4) {
                luma = 255;
            }
            yPlane[y * width + x] = luma;
        }
    }

    const bool isNv16 = (mPixelFormat == V4L2_PIX_FMT_NV16);
    const int uvRows = isNv16 ? height : (height / 2);

    for (int y = 0; y < uvRows; ++y) {
        for (int x = 0; x < width / 2; ++x) {
            int barIdx = ((x * 2) / barWidth) % 8;
            int uvIdx = (y * (width / 2) + x) * 2;
            uint8_t u = barsU[barIdx];
            uint8_t v = barsV[barIdx];
            if (mUvSwap) {
                uvPlane[uvIdx] = v;
                uvPlane[uvIdx + 1] = u;
            } else {
                uvPlane[uvIdx] = u;
                uvPlane[uvIdx + 1] = v;
            }
        }
    }
}

// ---------------------------------------------------------------- рабочий поток

void TvdPlayer::captureLoop() {
    LOGI("Worker capture loop thread started");

    if (mMockMode) {
        const size_t testSize = (mPixelFormat == V4L2_PIX_FMT_NV16) ?
                                ((size_t)mWidth * mHeight * 2) :
                                ((size_t)mWidth * mHeight * 3 / 2);
        std::vector<uint8_t> testBuf(testSize);
        int frameIdx = 0;
        while (mRunning.load()) {
            generateTestPattern(testBuf.data(), mWidth, mHeight, frameIdx++);
            int wIdx = mWriteIdx.load(std::memory_order_relaxed);
            if (mFrameConsumed.load(std::memory_order_acquire)) {
                std::memcpy(mFrameBuffers[wIdx].data(), testBuf.data(), testSize);
                mReadyIdx.store(wIdx, std::memory_order_release);
                mFrameConsumed.store(false, std::memory_order_release);
                mWriteIdx.store((wIdx + 1) % kNumBuffers, std::memory_order_relaxed);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
        LOGI("Worker capture loop stopped (MockMode)");
        return;
    }

    while (mRunning.load()) {
        struct pollfd pfd;
        memset(&pfd, 0, sizeof(pfd));
        pfd.fd = mFd;
        pfd.events = POLLIN;

        int pollRes = poll(&pfd, 1, 100);
        if (pollRes < 0) {
            if (errno == EINTR) continue;
            LOGE("poll error: %s", strerror(errno));
            break;
        }
        if (pollRes == 0) {
            continue;
        }
        if (pfd.revents & POLLERR) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        if (!(pfd.revents & POLLIN)) {
            continue;
        }

        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;

        if (xioctl(mFd, VIDIOC_DQBUF, &buf) < 0) {
            if (errno == EAGAIN || errno == EINTR) continue;
            LOGE("VIDIOC_DQBUF failed: %s", strerror(errno));
            continue;
        }

        const size_t frameSize = mFrameBuffers[0].size();
        if (buf.index < mBuffers.size() && mBuffers[buf.index].start != nullptr
                && mBuffers[buf.index].length >= frameSize) {
            // Пишем в текущий write-буфер, затем атомарно помечаем его готовым.
            int wIdx = mWriteIdx.load(std::memory_order_relaxed);
            // Ждём, пока рендер заберёт предыдущий кадр (если он ещё не забран)
            if (!mFrameConsumed.load(std::memory_order_acquire)) {
                // Рендер ещё не забрал — пропускаем этот кадр
                if (xioctl(mFd, VIDIOC_QBUF, &buf) < 0) {
                    LOGE("VIDIOC_QBUF failed: %s", strerror(errno));
                }
                continue;
            }
            // Не пишем в буфер, который рендер сейчас читает
            int rIdx = mReadyIdx.load(std::memory_order_acquire);
            if (rIdx == wIdx) {
                // Рендер читает этот буфер — ждём следующего
                if (xioctl(mFd, VIDIOC_QBUF, &buf) < 0) {
                    LOGE("VIDIOC_QBUF failed: %s", strerror(errno));
                }
                continue;
            }
            std::memcpy(mFrameBuffers[wIdx].data(),
                       mBuffers[buf.index].start,
                       frameSize);
            mReadyIdx.store(wIdx, std::memory_order_release);
            mFrameConsumed.store(false, std::memory_order_release);
            mWriteIdx.store((wIdx + 1) % kNumBuffers, std::memory_order_relaxed);
        }

        if (xioctl(mFd, VIDIOC_QBUF, &buf) < 0) {
            LOGE("VIDIOC_QBUF failed: %s", strerror(errno));
        }
    }

    LOGI("Worker capture loop stopped");
}

void TvdPlayer::renderLoop(std::promise<bool> eglReady) {
    if (!initEgl(mWindow)) {
        closeEgl();
        eglReady.set_value(false);
        return;
    }
    eglReady.set_value(true);

    LOGI("Render loop thread started");

    while (mRunning.load()) {
        // Ждём готового кадра через атомарный флаг (без мьютекса на данные)
        int rIdx = -1;
        for (int i = 0; i < 30; ++i) { // ~30ms макс ожидание
            rIdx = mReadyIdx.load(std::memory_order_acquire);
            if (rIdx >= 0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!mRunning.load()) break;
        if (rIdx < 0) continue;

        const auto& frame = mFrameBuffers[rIdx];
        renderFrame(frame.data(), mWidth, mHeight);

        // Обновление метрик производительности и таймингов кадра (FPS / 0.1% Low / Avg)
        auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(mFpsMutex);
            if (mTotalRenderedFrames == 0) {
                mStreamStartTime = now;
            } else {
                double dtMs = std::chrono::duration<double, std::milli>(now - mLastFrameTime).count();
                if (dtMs > 0.0) {
                    mFrameDurationsMs.push_back(dtMs);
                    if (mFrameDurationsMs.size() > 500) {
                        mFrameDurationsMs.erase(mFrameDurationsMs.begin());
                    }
                }
            }
            mLastFrameTime = now;
            mTotalRenderedFrames++;
            mFrameTimestamps.push_back(now);

            auto cutoff = now - std::chrono::milliseconds(2000);
            while (!mFrameTimestamps.empty() && mFrameTimestamps.front() < cutoff) {
                mFrameTimestamps.erase(mFrameTimestamps.begin());
            }
        }

        // Помечаем кадр как обработанный (можно переиспользовать)
        mReadyIdx.store(-1, std::memory_order_release);
        mFrameConsumed.store(true, std::memory_order_release);
    }

    closeEgl();
    LOGI("Render loop thread stopped");
}

bool TvdPlayer::startWorker() {
    {
        std::lock_guard<std::mutex> lock(mFpsMutex);
        mTotalRenderedFrames = 0;
        mFrameTimestamps.clear();
        mFrameDurationsMs.clear();
    }

    std::promise<bool> eglReady;
    std::future<bool> ready = eglReady.get_future();

    mRunning.store(true);
    mRenderThread = std::thread(&TvdPlayer::renderLoop, this, std::move(eglReady));

    if (!ready.get()) {
        LOGE("EGL init in render thread failed");
        mRunning.store(false);
        if (mRenderThread.joinable()) mRenderThread.join();
        return false;
    }

    mWorkerThread = std::thread(&TvdPlayer::captureLoop, this);
    return true;
}

void TvdPlayer::stopWorker() {
    mRunning.store(false);
    if (mWorkerThread.joinable()) {
        mWorkerThread.join();
    }
    if (mRenderThread.joinable()) {
        mRenderThread.join();
    }

    std::lock_guard<std::mutex> lock(mFpsMutex);
    mTotalRenderedFrames = 0;
    mFrameTimestamps.clear();
    mFrameDurationsMs.clear();
}

// ---------------------------------------------------------------- публичный API

bool TvdPlayer::start(ANativeWindow* window, const char* devPath, int channel, uint32_t pixelFormat, bool uvSwap) {
    std::lock_guard<std::mutex> lock(mStateMutex);
    stopWorker();
    closeV4l2();
    if (mWindow) {
        ANativeWindow_release(mWindow);
        mWindow = nullptr;
    }

    mWindow = window;
    mDevPath = devPath ? devPath : "/dev/video1";
    mCurrentChannel = channel;
    mPixelFormat = (pixelFormat == V4L2_PIX_FMT_NV16) ? V4L2_PIX_FMT_NV16 : V4L2_PIX_FMT_NV12;
    mUvSwap = uvSwap;

    if (!initV4l2(mDevPath.c_str(), mCurrentChannel)) {
        if (mWindow) {
            ANativeWindow_release(mWindow);
            mWindow = nullptr;
        }
        return false;
    }

    if (!startWorker()) {
        closeV4l2();
        if (mWindow) {
            ANativeWindow_release(mWindow);
            mWindow = nullptr;
        }
        return false;
    }
    return true;
}

void TvdPlayer::stop() {
    std::lock_guard<std::mutex> lock(mStateMutex);
    stopRecordingAvi();
    stopWorker();
    closeV4l2();
    if (mWindow) {
        ANativeWindow_release(mWindow);
        mWindow = nullptr;
    }
}

bool TvdPlayer::setChannel(int channel) {
    std::lock_guard<std::mutex> lock(mStateMutex);
    if (mCurrentChannel == channel && mRunning.load() && !mMockMode) {
        return true;
    }
    mCurrentChannel = channel;
    if (!mRunning.load() || mMockMode) {
        return true;
    }

    stopWorker();
    closeV4l2();

    if (!initV4l2(mDevPath.c_str(), mCurrentChannel)) {
        LOGE("Restart on channel %d failed", mCurrentChannel);
        return false;
    }
    if (!startWorker()) {
        closeV4l2();
        return false;
    }
    return true;
}

bool TvdPlayer::setPixelFormat(uint32_t format) {
    std::lock_guard<std::mutex> lock(mStateMutex);
    uint32_t targetFmt = (format == V4L2_PIX_FMT_NV16) ? V4L2_PIX_FMT_NV16 : V4L2_PIX_FMT_NV12;
    if (mPixelFormat == targetFmt && mRunning.load()) {
        return true;
    }

    if (!mRunning.load() || mMockMode) {
        mPixelFormat = targetFmt;
        return true;
    }

    stopWorker();
    closeV4l2();

    mPixelFormat = targetFmt;
    LOGI("Pixel format switched to %s", (targetFmt == V4L2_PIX_FMT_NV16) ? "NV16" : "NV12");

    if (!initV4l2(mDevPath.c_str(), mCurrentChannel)) {
        LOGE("Restart on format change failed");
        return false;
    }
    if (!startWorker()) {
        closeV4l2();
        return false;
    }
    return true;
}

bool TvdPlayer::setUvSwap(bool swap) {
    std::lock_guard<std::mutex> lock(mStateMutex);
    mUvSwap = swap;
    LOGI("UV Swap set to %d", swap ? 1 : 0);
    return true;
}

bool TvdPlayer::setDeinterlace(bool enabled) {
    std::lock_guard<std::mutex> lock(mStateMutex);
    mDeinterlace = enabled;
    LOGI("Deinterlace set to %d", enabled ? 1 : 0);
    return true;
}

bool TvdPlayer::setCropTop(float cropPercent) {
    std::lock_guard<std::mutex> lock(mStateMutex);
    mCropTop = cropPercent;
    LOGI("Crop top set to %.2f", cropPercent);
    return true;
}

bool TvdPlayer::setCombFilter(int mode) {
    std::lock_guard<std::mutex> lock(mStateMutex);
    LOGI("Comb Filter set to mode %d", mode);
    if (mFd >= 0 && !mMockMode) {
        struct v4l2_streamparm parms;
        memset(&parms, 0, sizeof(parms));
        parms.type = V4L2_BUF_TYPE_PRIVATE;
        parms.parm.raw_data[0] = 2; // TVD_COMB_SET
        parms.parm.raw_data[1] = mode;
        ioctl(mFd, VIDIOC_S_PARM, &parms);
    }
    return true;
}

bool TvdPlayer::setAgc(bool enabled, bool colorKiller) {
    std::lock_guard<std::mutex> lock(mStateMutex);
    LOGI("AGC set to %d, ColorKiller to %d", enabled ? 1 : 0, colorKiller ? 1 : 0);
    if (mFd >= 0 && !mMockMode) {
        struct v4l2_streamparm parms;
        memset(&parms, 0, sizeof(parms));
        parms.type = V4L2_BUF_TYPE_PRIVATE;
        parms.parm.raw_data[0] = 3; // TVD_AGC_SET
        parms.parm.raw_data[1] = enabled ? 1 : 0;
        parms.parm.raw_data[2] = colorKiller ? 1 : 0;
        ioctl(mFd, VIDIOC_S_PARM, &parms);
    }
    return true;
}

bool TvdPlayer::setSyncMode(int mode) {
    std::lock_guard<std::mutex> lock(mStateMutex);
    LOGI("Sync Mode set to %d", mode);
    if (mFd >= 0 && !mMockMode) {
        struct v4l2_streamparm parms;
        memset(&parms, 0, sizeof(parms));
        parms.type = V4L2_BUF_TYPE_PRIVATE;
        parms.parm.raw_data[0] = 4; // TVD_SYNC_SET
        parms.parm.raw_data[1] = mode;
        ioctl(mFd, VIDIOC_S_PARM, &parms);
    }
    return true;
}

struct AviWriter {
    FILE* file = nullptr;
    int width = 0;
    int height = 0;
    int fps = 25;
    uint32_t frameCount = 0;
    long moviListSizeOffset = 0;
    long riffSizeOffset = 0;
    std::vector<uint32_t> indexOffsets;
    std::vector<uint32_t> indexSizes;

    bool open(const char* filepath, int w, int h, int f) {
        file = fopen(filepath, "wb");
        if (!file) return false;
        width = w;
        height = h;
        fps = f;
        frameCount = 0;
        indexOffsets.clear();
        indexSizes.clear();

        fwrite("RIFF", 1, 4, file);
        riffSizeOffset = ftell(file);
        uint32_t placeholder32 = 0;
        fwrite(&placeholder32, 1, 4, file);
        fwrite("AVI ", 1, 4, file);

        fwrite("LIST", 1, 4, file);
        uint32_t hdrlSize = 192;
        fwrite(&hdrlSize, 1, 4, file);
        fwrite("hdrl", 1, 4, file);

        fwrite("avih", 1, 4, file);
        uint32_t avihSize = 56;
        fwrite(&avihSize, 1, 4, file);
        uint32_t microSecPerFrame = 1000000 / fps;
        fwrite(&microSecPerFrame, 1, 4, file);
        uint32_t maxBytesPerSec = width * height * 3 * fps;
        fwrite(&maxBytesPerSec, 1, 4, file);
        uint32_t padding = 0;
        fwrite(&padding, 1, 4, file);
        uint32_t flags = 0x10;
        fwrite(&flags, 1, 4, file);
        uint32_t totalFrames = 0;
        fwrite(&totalFrames, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        uint32_t streams = 1;
        fwrite(&streams, 1, 4, file);
        uint32_t suggestedBufferSize = width * height * 3;
        fwrite(&suggestedBufferSize, 1, 4, file);
        fwrite(&width, 1, 4, file);
        fwrite(&height, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        fwrite(&padding, 1, 4, file);

        fwrite("LIST", 1, 4, file);
        uint32_t strlSize = 116;
        fwrite(&strlSize, 1, 4, file);
        fwrite("strl", 1, 4, file);

        fwrite("strh", 1, 4, file);
        uint32_t strhSize = 56;
        fwrite(&strhSize, 1, 4, file);
        fwrite("vids", 1, 4, file);
        fwrite("DIB ", 1, 4, file);
        fwrite(&padding, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        uint32_t scale = 1;
        fwrite(&scale, 1, 4, file);
        uint32_t rate = fps;
        fwrite(&rate, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        fwrite(&totalFrames, 1, 4, file);
        fwrite(&suggestedBufferSize, 1, 4, file);
        int32_t quality = -1;
        fwrite(&quality, 1, 4, file);
        uint32_t sampleSize = 0;
        fwrite(&sampleSize, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        fwrite(&padding, 1, 4, file);

        fwrite("strf", 1, 4, file);
        uint32_t strfSize = 40;
        fwrite(&strfSize, 1, 4, file);
        fwrite(&strfSize, 1, 4, file);
        fwrite(&width, 1, 4, file);
        fwrite(&height, 1, 4, file);
        uint16_t planes = 1;
        fwrite(&planes, 1, 2, file);
        uint16_t bitCount = 24;
        fwrite(&bitCount, 2, 1, file);
        uint32_t compression = 0;
        fwrite(&compression, 1, 4, file);
        uint32_t imageSize = width * height * 3;
        fwrite(&imageSize, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        fwrite(&padding, 1, 4, file);
        fwrite(&padding, 1, 4, file);

        fwrite("LIST", 1, 4, file);
        moviListSizeOffset = ftell(file);
        fwrite(&placeholder32, 1, 4, file);
        fwrite("movi", 1, 4, file);

        return true;
    }

    bool writeFrame(const uint8_t* rgbData) {
        if (!file) return false;

        long moviDataStart = ftell(file) - 4;
        uint32_t chunkSize = width * height * 3;

        indexOffsets.push_back((uint32_t)(moviDataStart));
        indexSizes.push_back(chunkSize);

        fwrite("00db", 1, 4, file);
        fwrite(&chunkSize, 1, 4, file);

        for (int y = height - 1; y >= 0; --y) {
            fwrite(rgbData + y * width * 3, 1, width * 3, file);
        }

        if (chunkSize % 2 != 0) {
            uint8_t zero = 0;
            fwrite(&zero, 1, 1, file);
        }

        frameCount++;
        return true;
    }

    void close() {
        if (!file) return;

        long endPos = ftell(file);
        long moviSize = endPos - moviListSizeOffset - 4;

        long idx1Pos = ftell(file);
        fwrite("idx1", 1, 4, file);
        uint32_t idx1Size = frameCount * 16;
        fwrite(&idx1Size, 1, 4, file);

        for (uint32_t i = 0; i < frameCount; ++i) {
            fwrite("00db", 1, 4, file);
            uint32_t flags = 0x10;
            fwrite(&flags, 1, 4, file);
            uint32_t offset = indexOffsets[i];
            fwrite(&offset, 1, 4, file);
            uint32_t size = indexSizes[i];
            fwrite(&size, 1, 4, file);
        }

        long finalFileEnd = ftell(file);

        fseek(file, riffSizeOffset, SEEK_SET);
        uint32_t riffSize = (uint32_t)(finalFileEnd - riffSizeOffset - 4);
        fwrite(&riffSize, 1, 4, file);

        fseek(file, moviListSizeOffset, SEEK_SET);
        uint32_t mSize = (uint32_t)moviSize;
        fwrite(&mSize, 1, 4, file);

        fclose(file);
        file = nullptr;
    }
};

static void convertYuvToRgb24(const uint8_t* yuv, int width, int height, uint32_t pixelFormat, bool uvSwap, std::vector<uint8_t>& rgbOut) {
    rgbOut.resize(width * height * 3);
    const uint8_t* yPlane = yuv;
    const uint8_t* uvPlane = yuv + width * height;

    const bool isNv16 = (pixelFormat == V4L2_PIX_FMT_NV16);

    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            int yIdx = j * width + i;
            int uvIdx = isNv16 ? (j * (width / 2) + (i / 2)) * 2 : ((j / 2) * (width / 2) + (i / 2)) * 2;

            int y = yPlane[yIdx];
            int u = uvPlane[uvIdx + (uvSwap ? 1 : 0)] - 128;
            int v = uvPlane[uvIdx + (uvSwap ? 0 : 1)] - 128;

            int r = y + (int)(1.402f * v);
            int g = y - (int)(0.34414f * u + 0.71414f * v);
            int b = y + (int)(1.772f * u);

            r = r < 0 ? 0 : (r > 255 ? 255 : r);
            g = g < 0 ? 0 : (g > 255 ? 255 : g);
            b = b < 0 ? 0 : (b > 255 ? 255 : b);

            int rgbIdx = (j * width + i) * 3;
            rgbOut[rgbIdx + 0] = (uint8_t)r;
            rgbOut[rgbIdx + 1] = (uint8_t)g;
            rgbOut[rgbIdx + 2] = (uint8_t)b;
        }
    }
}

bool TvdPlayer::startRecordingAvi(const char* filepath) {
    if (!filepath) return false;
    std::lock_guard<std::mutex> lock(mAviMutex);
    stopRecordingAvi();

    AviWriter* writer = new AviWriter();
    int fps = (mHeight == 576) ? 25 : 30;
    if (!writer->open(filepath, mWidth, mHeight, fps)) {
        delete writer;
        return false;
    }
    mAviWriter = writer;
    mAviRecording.store(true);
    LOGI("startRecordingAvi opened %s (%dx%d @ %dfps)", filepath, mWidth, mHeight, fps);
    return true;
}

void TvdPlayer::stopRecordingAvi() {
    std::lock_guard<std::mutex> lock(mAviMutex);
    mAviRecording.store(false);
    if (mAviWriter) {
        AviWriter* writer = (AviWriter*)mAviWriter;
        writer->close();
        delete writer;
        mAviWriter = nullptr;
        LOGI("stopRecordingAvi closed AVI file");
    }
}

void TvdPlayer::processAviRecording(const uint8_t* data, int width, int height) {
    if (!mAviRecording.load()) return;
    std::lock_guard<std::mutex> lock(mAviMutex);
    if (!mAviWriter) return;

    convertYuvToRgb24(data, width, height, mPixelFormat, mUvSwap, mRgbBuffer);
    AviWriter* writer = (AviWriter*)mAviWriter;
    writer->writeFrame(mRgbBuffer.data());
}
