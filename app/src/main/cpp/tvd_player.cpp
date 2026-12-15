#include "tvd_player.h"
#include <android/log.h>
#include <android/native_window_jni.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <linux/videodev2.h>
#include <cstring>
#include <cerrno>
#include <cmath>
#include <chrono>

#define LOG_TAG "TvdPlayer"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#ifndef V4L2_BUF_TYPE_PRIVATE
#define V4L2_BUF_TYPE_PRIVATE 0x80
#endif

#define PRIV_STATUS(ch) (16 + (ch))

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

int TvdPlayer::getSignalStatus(const char* devPath, int channel) {
    int fd = open(devPath, O_RDWR | O_NONBLOCK, 0);
    if (fd < 0) {
        // Mock mode for Emulator when hardware /dev/video1 does not exist
        return 0x11; // Signal locked (bit0=1), PAL (bit4=1)
    }

    struct v4l2_format f;
    memset(&f, 0, sizeof(f));
    f.type = V4L2_BUF_TYPE_PRIVATE;
    int res = xioctl(fd, VIDIOC_G_FMT, &f);
    close(fd);

    if (res < 0) {
        return 0x11;
    }

    int st = f.fmt.raw_data[PRIV_STATUS(channel)];
    return st;
}

bool TvdPlayer::initV4l2(const char* devPath, int channel) {
    mFd = open(devPath, O_RDWR, 0);
    if (mFd < 0) {
        LOGI("Device %s not found. Enabling Emulator Mock Mode (Test Pattern)", devPath);
        mMockMode = true;
        mWidth = 720;
        mHeight = 576;
        return true;
    }
    mMockMode = false;

    int input = channel;
    if (xioctl(mFd, VIDIOC_S_INPUT, &input) < 0) {
        LOGE("VIDIOC_S_INPUT %d failed: %s", channel, strerror(errno));
    }

    int status = getSignalStatus(devPath, channel);
    if (status >= 0 && (status & (1 << 4)) == 0) {
        mWidth = 720;
        mHeight = 480;
        LOGI("Detected NTSC signal 720x480");
    } else {
        mWidth = 720;
        mHeight = 576;
        LOGI("Detected PAL/Default signal 720x576");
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
    LOGI("V4L2 format set to %dx%d (NV12)", mWidth, mHeight);

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;

    if (xioctl(mFd, VIDIOC_REQBUFS, &req) < 0 || req.count < 2) {
        LOGE("VIDIOC_REQBUFS failed: %s", strerror(errno));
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
            LOGE("VIDIOC_QUERYBUF %zu failed", i);
            closeV4l2();
            return false;
        }

        mBuffers[i].length = buf.length;
        mBuffers[i].start = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, mFd, buf.m.offset);
        if (mBuffers[i].start == MAP_FAILED) {
            LOGE("mmap failed for buffer %zu", i);
            closeV4l2();
            return false;
        }

        if (xioctl(mFd, VIDIOC_QBUF, &buf) < 0) {
            LOGE("VIDIOC_QBUF %zu failed", i);
            closeV4l2();
            return false;
        }
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(mFd, VIDIOC_STREAMON, &type) < 0) {
        LOGE("VIDIOC_STREAMON failed: %s", strerror(errno));
        closeV4l2();
        return false;
    }

    LOGI("V4L2 initialized and streaming started");
    return true;
}

void TvdPlayer::closeV4l2() {
    if (mFd >= 0) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        xioctl(mFd, VIDIOC_STREAMOFF, &type);

        for (auto& buf : mBuffers) {
            if (buf.start && buf.start != MAP_FAILED) {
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
}

static GLuint loadShader(GLenum type, const char* shaderSrc) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &shaderSrc, nullptr);
    glCompileShader(shader);
    GLint compiled = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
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

    GLint linked = 0;
    glGetProgramiv(mProgram, GL_LINK_STATUS, &linked);
    if (!linked) {
        LOGE("Error linking program");
        return false;
    }

    mLocPos = glGetAttribLocation(mProgram, "aPosition");
    mLocTexCoord = glGetAttribLocation(mProgram, "aTexCoord");
    mLocSamplerY = glGetUniformLocation(mProgram, "uTextureY");
    mLocSamplerUV = glGetUniformLocation(mProgram, "uTextureUV");

    glGenTextures(1, &mTextureY);
    glBindTexture(GL_TEXTURE_2D, mTextureY);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenTextures(1, &mTextureUV);
    glBindTexture(GL_TEXTURE_2D, mTextureUV);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    return true;
}

bool TvdPlayer::initEgl(ANativeWindow* window) {
    mEglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (mEglDisplay == EGL_NO_DISPLAY) {
        LOGE("eglGetDisplay failed");
        return false;
    }

    if (!eglInitialize(mEglDisplay, nullptr, nullptr)) {
        LOGE("eglInitialize failed");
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
    EGLint numConfigs;
    if (!eglChooseConfig(mEglDisplay, attribs, &config, 1, &numConfigs) || numConfigs <= 0) {
        LOGE("eglChooseConfig failed");
        return false;
    }

    mEglSurface = eglCreateWindowSurface(mEglDisplay, config, window, nullptr);
    if (mEglSurface == EGL_NO_SURFACE) {
        LOGE("eglCreateWindowSurface failed");
        return false;
    }

    const EGLint contextAttribs[] = {
        EGL_CONTEXT_CLIENT_VERSION, 2,
        EGL_NONE
    };

    mEglContext = eglCreateContext(mEglDisplay, config, EGL_NO_CONTEXT, contextAttribs);
    if (mEglContext == EGL_NO_CONTEXT) {
        LOGE("eglCreateContext failed");
        return false;
    }

    if (!eglMakeCurrent(mEglDisplay, mEglSurface, mEglSurface, mEglContext)) {
        LOGE("eglMakeCurrent failed");
        return false;
    }

    return initGl();
}

void TvdPlayer::closeEgl() {
    if (mEglDisplay != EGL_NO_DISPLAY) {
        eglMakeCurrent(mEglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (mEglContext != EGL_NO_CONTEXT) {
            eglDestroyContext(mEglDisplay, mEglContext);
            mEglContext = EGL_NO_CONTEXT;
        }
        if (mEglSurface != EGL_NO_SURFACE) {
            eglDestroySurface(mEglDisplay, mEglSurface);
            mEglSurface = EGL_NO_SURFACE;
        }
        eglTerminate(mEglDisplay);
        mEglDisplay = EGL_NO_DISPLAY;
    }
    if (mWindow) {
        ANativeWindow_release(mWindow);
        mWindow = nullptr;
    }
}

void TvdPlayer::renderFrameNV12(const uint8_t* data, int width, int height) {
    if (!mProgram || !mWindow) return;

    glViewport(0, 0, ANativeWindow_getWidth(mWindow), ANativeWindow_getHeight(mWindow));
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(mProgram);

    const uint8_t* yPlane = data;
    const uint8_t* uvPlane = data + (width * height);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, mTextureY);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, width, height, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, yPlane);
    glUniform1i(mLocSamplerY, 0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, mTextureUV);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, width / 2, height / 2, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, uvPlane);
    glUniform1i(mLocSamplerUV, 1);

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
            int origX = x * 2;
            int barIdx = (origX / barWidth) % 8;
            int uvIdx = (y * (width / 2) + x) * 2;
            uvPlane[uvIdx] = barsU[barIdx];
            uvPlane[uvIdx + 1] = barsV[barIdx];
        }
    }
}

void TvdPlayer::captureLoop() {
    LOGI("Worker capture loop started (MockMode=%d)", mMockMode ? 1 : 0);

    if (mMockMode) {
        std::vector<uint8_t> testBuf(mWidth * mHeight * 3 / 2);
        int frameIdx = 0;
        while (mRunning.load()) {
            generateTestPattern(testBuf.data(), mWidth, mHeight, frameIdx++);
            renderFrameNV12(testBuf.data(), mWidth, mHeight);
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

        int pollRes = poll(&pfd, 1, 200);
        if (pollRes < 0) {
            if (errno == EINTR) continue;
            LOGE("poll error: %s", strerror(errno));
            break;
        }
        if (pollRes == 0) {
            continue;
        }

        if (pfd.revents & POLLIN) {
            struct v4l2_buffer buf;
            memset(&buf, 0, sizeof(buf));
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buf.memory = V4L2_MEMORY_MMAP;

            if (xioctl(mFd, VIDIOC_DQBUF, &buf) == 0) {
                if (buf.index < mBuffers.size() && mBuffers[buf.index].start != nullptr) {
                    renderFrameNV12(static_cast<const uint8_t*>(mBuffers[buf.index].start), mWidth, mHeight);
                }
                xioctl(mFd, VIDIOC_QBUF, &buf);
            }
        }
    }
    LOGI("Worker capture loop stopped");
}

bool TvdPlayer::start(ANativeWindow* window, const char* devPath, int channel) {
    stop();

    mWindow = window;
    mDevPath = devPath ? devPath : "/dev/video1";
    mCurrentChannel = channel;

    if (!initV4l2(mDevPath.c_str(), mCurrentChannel)) {
        return false;
    }

    if (!initEgl(mWindow)) {
        closeV4l2();
        return false;
    }

    mRunning.store(true);
    mWorkerThread = std::thread(&TvdPlayer::captureLoop, this);
    return true;
}

void TvdPlayer::stop() {
    if (mRunning.load()) {
        mRunning.store(false);
        if (mWorkerThread.joinable()) {
            mWorkerThread.join();
        }
    }
    closeEgl();
    closeV4l2();
}

void TvdPlayer::setChannel(int channel) {
    mCurrentChannel = channel;
    if (mFd >= 0 && !mMockMode) {
        int input = channel;
        xioctl(mFd, VIDIOC_S_INPUT, &input);
    }
}
