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

// Драйвер кладёт статус канала i в raw_data[16 + i]:
// bit0 = сигнал захвачен, bit4 = PAL (см. TVD_get_status в bsp_tvd.c)
#define PRIV_STATUS(ch) (16 + (ch))
#define STATUS_LOCKED (1 << 0)
#define STATUS_PAL    (1 << 4)
#define MAX_CHANNELS  4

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

static const char* FRAGMENT_SHADER = R"(
precision mediump float;
varying vec2 vTexCoord;
uniform sampler2D uTextureY;
uniform sampler2D uTextureUV;
void main() {
    float y = texture2D(uTextureY, vTexCoord).r;
    vec2 uv = texture2D(uTextureUV, vTexCoord).ra - vec2(0.5, 0.5);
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
    if (mMockMode) {
        return STATUS_LOCKED | STATUS_PAL;
    }
    // Драйвер однопользовательский (второй open() = EBUSY),
    // поэтому во время захвата читаем статус через уже открытый fd.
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

bool TvdPlayer::initV4l2(const char* devPath, int channel) {
    mMockMode = false;

    mFd = open(devPath, O_RDWR, 0);
    if (mFd < 0) {
        int err = errno;
        if (err == ENOENT) {
            // Устройства нет вообще — это эмулятор, показываем тестовую картинку.
            LOGI("Device %s not found. Enabling Emulator Mock Mode (Test Pattern)", devPath);
            mMockMode = true;
            mWidth = 720;
            mHeight = 576;
            return true;
        }
        // EBUSY, EACCES и т.п. — настоящая ошибка, а не повод для заглушки.
        LOGE("open %s failed: %s", devPath, strerror(err));
        return false;
    }

    int input = channel;
    if (xioctl(mFd, VIDIOC_S_INPUT, &input) < 0) {
        LOGE("VIDIOC_S_INPUT %d failed: %s", channel, strerror(errno));
        closeV4l2();
        return false;
    }

    // Даём декодеру немного времени захватить сигнал после смены входа (до ~300 мс).
    int status = -1;
    for (int i = 0; i < 6; ++i) {
        status = readStatus(mFd, channel);
        if (status >= 0 && (status & STATUS_LOCKED)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if (status >= 0 && (status & STATUS_LOCKED) && !(status & STATUS_PAL)) {
        mWidth = 720;
        mHeight = 480;
        LOGI("Detected NTSC signal 720x480 (status=0x%02x)", status);
    } else {
        mWidth = 720;
        mHeight = 576;
        LOGI("PAL or no signal, using 720x576 (status=0x%02x)", status);
    }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = mWidth;
    fmt.fmt.pix.height = mHeight;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_NV12;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;

    if (xioctl(mFd, VIDIOC_S_FMT, &fmt) < 0) {
        LOGE("VIDIOC_S_FMT failed: %s", strerror(errno));
        closeV4l2();
        return false;
    }

    mWidth = fmt.fmt.pix.width;
    mHeight = fmt.fmt.pix.height;
    const size_t frameSize = (size_t)mWidth * mHeight * 3 / 2;
    LOGI("V4L2 format set to %dx%d (NV12), frame %zu bytes", mWidth, mHeight, frameSize);

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = 4;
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

        void* p = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, mFd, buf.m.offset);
        if (p == MAP_FAILED) {
            LOGE("mmap failed for buffer %zu: %s", i, strerror(errno));
            closeV4l2();
            return false;
        }
        mBuffers[i].start = p;
        mBuffers[i].length = buf.length;

        if (xioctl(mFd, VIDIOC_QBUF, &buf) < 0) {
            LOGE("VIDIOC_QBUF %zu failed: %s", i, strerror(errno));
            closeV4l2();
            return false;
        }
    }

    mFrame.resize(frameSize);

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(mFd, VIDIOC_STREAMON, &type) < 0) {
        LOGE("VIDIOC_STREAMON failed: %s", strerror(errno));
        closeV4l2();
        return false;
    }

    LOGI("V4L2 initialized and streaming started (channel %d)", channel);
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
    GLuint fragShader = loadShader(GL_FRAGMENT_SHADER, FRAGMENT_SHADER);
    if (!vertShader || !fragShader) return false;

    mProgram = glCreateProgram();
    glAttachShader(mProgram, vertShader);
    glAttachShader(mProgram, fragShader);
    glLinkProgram(mProgram);
    glDeleteShader(vertShader);
    glDeleteShader(fragShader);

    GLint linked = 0;
    glGetProgramiv(mProgram, GL_LINK_STATUS, &linked);
    if (!linked) {
        LOGE("Error linking program");
        glDeleteProgram(mProgram);
        mProgram = 0;
        return false;
    }

    mLocPos = glGetAttribLocation(mProgram, "aPosition");
    mLocTexCoord = glGetAttribLocation(mProgram, "aTexCoord");
    mLocSamplerY = glGetUniformLocation(mProgram, "uTextureY");
    mLocSamplerUV = glGetUniformLocation(mProgram, "uTextureUV");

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
    return true;
}

bool TvdPlayer::initEgl(ANativeWindow* window) {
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

    // Контекст делается текущим в рабочем потоке — там же, где рисуем.
    if (!eglMakeCurrent(mEglDisplay, mEglSurface, mEglSurface, mEglContext)) {
        LOGE("eglMakeCurrent failed: 0x%x", eglGetError());
        return false;
    }

    return initGl();
}

void TvdPlayer::closeEgl() {
    if (mEglDisplay != EGL_NO_DISPLAY) {
        if (mEglContext != EGL_NO_CONTEXT) {
            if (mTextureY) glDeleteTextures(1, &mTextureY);
            if (mTextureUV) glDeleteTextures(1, &mTextureUV);
            if (mProgram) glDeleteProgram(mProgram);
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
    mTextureY = mTextureUV = mProgram = 0;
    mTexWidth = mTexHeight = 0;
    // Окно (mWindow) здесь НЕ освобождается: им владеет start()/stop().
}

void TvdPlayer::renderFrameNV12(const uint8_t* data, int width, int height) {
    if (!mProgram) return;

    EGLint sw = 0, sh = 0;
    eglQuerySurface(mEglDisplay, mEglSurface, EGL_WIDTH, &sw);
    eglQuerySurface(mEglDisplay, mEglSurface, EGL_HEIGHT, &sh);
    if (sw <= 0 || sh <= 0) return;

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    // CVBS — это картинка 4:3 (пиксели не квадратные), вписываем с чёрными полями.
    int vw = sw, vh = sh;
    if (sw * 3 > sh * 4) {
        vw = sh * 4 / 3;
    } else {
        vh = sw * 3 / 4;
    }
    glViewport((sw - vw) / 2, (sh - vh) / 2, vw, vh);

    glUseProgram(mProgram);

    const uint8_t* yPlane = data;
    const uint8_t* uvPlane = data + (width * height);

    // Память под текстуры выделяем только при смене размера, дальше — glTexSubImage2D.
    const bool realloc = (width != mTexWidth || height != mTexHeight);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, mTextureY);
    if (realloc) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, width, height, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, nullptr);
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_LUMINANCE, GL_UNSIGNED_BYTE, yPlane);
    glUniform1i(mLocSamplerY, 0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, mTextureUV);
    if (realloc) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, width / 2, height / 2, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, nullptr);
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width / 2, height / 2, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, uvPlane);
    glUniform1i(mLocSamplerUV, 1);

    if (realloc) {
        mTexWidth = width;
        mTexHeight = height;
    }

    glVertexAttribPointer(mLocPos, 2, GL_FLOAT, GL_FALSE, 0, VERTICES);
    glEnableVertexAttribArray(mLocPos);

    glVertexAttribPointer(mLocTexCoord, 2, GL_FLOAT, GL_FALSE, 0, TEX_COORDS);
    glEnableVertexAttribArray(mLocTexCoord);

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

    for (int y = 0; y < height / 2; ++y) {
        for (int x = 0; x < width / 2; ++x) {
            int barIdx = ((x * 2) / barWidth) % 8;
            int uvIdx = (y * (width / 2) + x) * 2;
            uvPlane[uvIdx] = barsU[barIdx];
            uvPlane[uvIdx + 1] = barsV[barIdx];
        }
    }
}

// ---------------------------------------------------------------- рабочий поток

void TvdPlayer::captureLoop(std::promise<bool> eglReady) {
    if (!initEgl(mWindow)) {
        closeEgl();
        eglReady.set_value(false);
        return;
    }
    eglReady.set_value(true);

    LOGI("Worker capture loop started (MockMode=%d)", mMockMode ? 1 : 0);

    if (mMockMode) {
        std::vector<uint8_t> testBuf((size_t)mWidth * mHeight * 3 / 2);
        int frameIdx = 0;
        while (mRunning.load()) {
            generateTestPattern(testBuf.data(), mWidth, mHeight, frameIdx++);
            renderFrameNV12(testBuf.data(), mWidth, mHeight);
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
        closeEgl();
        LOGI("Worker capture loop stopped (MockMode)");
        return;
    }

    const size_t frameSize = mFrame.size();

    while (mRunning.load()) {
        struct pollfd pfd;
        memset(&pfd, 0, sizeof(pfd));
        pfd.fd = mFd;
        pfd.events = POLLIN;

        int pollRes = poll(&pfd, 1, 200);
        if (pollRes < 0) {
            if (errno == EINTR) continue;
            LOGE("poll error: %s", strerror(errno));
            break;
        }
        if (pollRes == 0) {
            continue;
        }
        if (pfd.revents & POLLERR) {
            // vb2 отдаёт POLLERR, если очередь пуста/стрим не запущен — не крутимся вхолостую.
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
            LOGE("VIDIOC_DQBUF failed: %s", strerror(errno));
            continue;
        }

        bool haveFrame = false;
        if (buf.index < mBuffers.size() && mBuffers[buf.index].start != nullptr
                && mBuffers[buf.index].length >= frameSize) {
            memcpy(mFrame.data(), mBuffers[buf.index].start, frameSize);
            haveFrame = true;
        }

        // Возвращаем буфер драйверу сразу, до отрисовки: если очередь опустеет,
        // драйвер начинает стоп/старт захвата на каждом кадре (N1 в TVD_BUGS_AND_PATCH.md).
        if (xioctl(mFd, VIDIOC_QBUF, &buf) < 0) {
            LOGE("VIDIOC_QBUF failed: %s", strerror(errno));
        }

        if (haveFrame) {
            renderFrameNV12(mFrame.data(), mWidth, mHeight);
        }
    }

    closeEgl();
    LOGI("Worker capture loop stopped");
}

bool TvdPlayer::startWorker() {
    std::promise<bool> eglReady;
    std::future<bool> ready = eglReady.get_future();

    mRunning.store(true);
    mWorkerThread = std::thread(&TvdPlayer::captureLoop, this, std::move(eglReady));

    if (!ready.get()) {
        LOGE("EGL init in worker thread failed");
        mRunning.store(false);
        if (mWorkerThread.joinable()) mWorkerThread.join();
        return false;
    }
    return true;
}

void TvdPlayer::stopWorker() {
    mRunning.store(false);
    if (mWorkerThread.joinable()) {
        mWorkerThread.join();
    }
}

// ---------------------------------------------------------------- публичный API

bool TvdPlayer::start(ANativeWindow* window, const char* devPath, int channel) {
    stop();

    mWindow = window;
    mDevPath = devPath ? devPath : "/dev/video1";
    mCurrentChannel = channel;

    if (!initV4l2(mDevPath.c_str(), mCurrentChannel)) {
        stop();
        return false;
    }

    if (!startWorker()) {
        stop();
        return false;
    }
    return true;
}

void TvdPlayer::stop() {
    stopWorker();
    closeV4l2();
    if (mWindow) {
        ANativeWindow_release(mWindow);
        mWindow = nullptr;
    }
}

bool TvdPlayer::setChannel(int channel) {
    mCurrentChannel = channel;
    if (!mRunning.load() || mMockMode) {
        return true;
    }

    // Драйвер не даёт менять вход во время захвата (S_INPUT -> EBUSY),
    // поэтому перезапускаем захват целиком на том же окне.
    stopWorker();
    closeV4l2();

    if (!initV4l2(mDevPath.c_str(), channel)) {
        LOGE("Restart on channel %d failed", channel);
        return false;
    }
    if (!startWorker()) {
        closeV4l2();
        return false;
    }
    return true;
}
