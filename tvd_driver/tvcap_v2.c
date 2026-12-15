/*
 * tvcap - V4L2 capture test for the Allwinner A20 TVD driver (drv_tvd.c, vb2 revision)
 *
 * build:  arm-linux-gnueabi-gcc -O2 -static -o tvcap tvcap.c
 *
 * usage:  tvcap [-d /dev/video1] [-i input 0..3] [-s WxH] [-f nv12|nv16|nv21]
 *               [-n frames] [-o out.yuv] [-b nbuf] [-t timeout_ms] [-u] [-F] [-p] [-v]
 *
 *   -d  device                      (default /dev/video1)
 *   -i  TVD input 0..3 = CVBS ch1..4 (default 0)
 *   -s  frame size; the driver accepts only 720x480 720x576 704x480 704x576
 *       on the single-channel inputs (default 720x576)
 *   -f  nv12 (default) | nv16 | nv21 (= nv12 + UV swap via private S_PARM)
 *   -n  number of frames (default 10)
 *   -o  output file, raw frames appended (default: don't write)
 *   -b  number of buffers 3..8 (default 5; the driver needs >= 3)
 *   -t  per-frame poll timeout, ms (default 3000)
 *   -u  swap UV (same as -f nv21)
 *   -F  force streaming even if the TVD reports no signal on the input
 *   -p  only print signal status of all 4 TVD channels and exit
 *   -v  verbose: print every frame (incl. buffer DMA address from the
 *       DIRTY_HACK_RETURN_DMA_ADDR hack in DQBUF)
 *
 * example: ./tvcap -i 0 -s 720x576 -f nv12 -n 100 -o /data/local/tmp/out.yuv
 *
 *
 * CHANGELOG:
 * release vcap.c, tvprobe.c 10.12.26 by Qwen4-Max
 * v2 14.12.26 - added https://github.com/ihuguet/sunxi-tv-decoder/tree/master/sun7i_tvd-linux-3.4-working driver compatibility
 *
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <linux/videodev2.h>

/* Fallback for older/broken toolchain headers */
#ifndef VIDIOC_ENUM_INPUT
#define VIDIOC_ENUM_INPUT _IOWR('V', 26, struct v4l2_input)
#endif

#ifndef V4L2_PIX_FMT_NV16
#define V4L2_PIX_FMT_NV16 v4l2_fourcc('N','V','1','6')
#endif
#ifndef V4L2_BUF_TYPE_PRIVATE
#define V4L2_BUF_TYPE_PRIVATE 0x80
#endif

#define MAX_BUF        8
#define MIN_BUF        3        /* queue_setup() in the driver raises anything below 3 */
#define TVD_UV_SWAP    0        /* tvd_param_t in drv_tvd.h */

/* private G_FMT layout (vidioc_g_fmt_type_private) */
#define PRIV_STATUS(ch)  (16 + (ch))   /* TVD_get_status(): bit0 = signal detected, bit4 = 1 PAL / 0 NTSC */

static volatile sig_atomic_t g_stop;
static void on_sig(int s) { (void)s; g_stop = 1; }

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do { r = ioctl(fd, req, arg); } while (r == -1 && errno == EINTR);
    return r;
}

static double now_s(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

/* Read TVD_get_status() for channel ch via private G_FMT. Returns <0 on ioctl error. */
static int tvd_status(int fd, int ch)
{
    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_PRIVATE;
    if (xioctl(fd, VIDIOC_G_FMT, &f) < 0)
        return -1;
    return f.fmt.raw_data[PRIV_STATUS(ch)];
}

/* wait until the selected channel reports signal; returns 1 if locked, 0 if not, -1 on error */
static int wait_signal(int fd, int ch, int ms)
{
    int waited = 0, st = 0;
    for (;;) {
        st = tvd_status(fd, ch);
        if (st < 0) return -1;
        if (st & 1) return 1;
        if (waited >= ms || g_stop) return 0;
        usleep(100 * 1000);
        waited += 100;
    }
}

static void usage(const char *p)
{
    fprintf(stderr,
        "usage: %s [-d dev] [-i input 0..3] [-s WxH] [-f nv12|nv16|nv21] [-n frames]\n"
        "          [-o out.yuv] [-b nbuf 3..8] [-t timeout_ms] [-u] [-F] [-p] [-v]\n", p);
}

int main(int argc, char **argv)
{
    const char *dev = "/dev/video1";
    const char *out = NULL;
    const char *fmt_name = "nv12";
    int input = 0, width = 720, height = 576, frames = 10, nbuf = 5, tmo = 3000;
    int do_swap = 0, force = 0, probe = 0, verbose = 0;
    int opt;

    while ((opt = getopt(argc, argv, "d:i:s:f:n:o:b:t:uFpvh")) != -1) {
        switch (opt) {
        case 'd': dev = optarg; break;
        case 'i': input = atoi(optarg); break;
        case 's':
            if (sscanf(optarg, "%dx%d", &width, &height) != 2) {
                fprintf(stderr, "bad -s, expected WxH\n"); return 1;
            }
            break;
        case 'f': fmt_name = optarg; break;
        case 'n': frames = atoi(optarg); break;
        case 'o': out = optarg; break;
        case 'b': nbuf = atoi(optarg); break;
        case 't': tmo = atoi(optarg); break;
        case 'u': do_swap = 1; break;
        case 'F': force = 1; break;
        case 'p': probe = 1; break;
        case 'v': verbose = 1; break;
        default: usage(argv[0]); return 1;
        }
    }

    __u32 pixfmt;
    if (!strcmp(fmt_name, "nv12"))      pixfmt = V4L2_PIX_FMT_NV12;
    else if (!strcmp(fmt_name, "nv21")) { pixfmt = V4L2_PIX_FMT_NV12; do_swap = 1; } /* driver has no native NV21 */
    else if (!strcmp(fmt_name, "nv16")) pixfmt = V4L2_PIX_FMT_NV16;
    else { fprintf(stderr, "format must be nv12 | nv16 | nv21\n"); return 1; }

    if (input < 0 || input > 3) { fprintf(stderr, "input must be 0..3\n"); return 1; }
    if (width <= 0 || height <= 0 || frames <= 0 || tmo <= 0) {
        fprintf(stderr, "bad width/height/frames/timeout\n"); return 1;
    }
    if (nbuf < MIN_BUF) nbuf = MIN_BUF;
    if (nbuf > MAX_BUF) nbuf = MAX_BUF;

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    int fd = -1, rc = 1, streaming = 0, failed = 0;
    FILE *f = NULL;
    unsigned char *frame = NULL;
    void  *map[MAX_BUF];
    size_t len[MAX_BUF];
    unsigned mapped = 0;
    struct v4l2_format fmt;
    struct v4l2_capability cap;
    struct v4l2_requestbuffers rb;

    fd = open(dev, O_RDWR);
    if (fd < 0) { perror("open"); return 1; }

    /* ---- capabilities ---- */
    memset(&cap, 0, sizeof cap);
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) { perror("QUERYCAP"); goto cleanup; }
    printf("driver=%s card=%s caps=0x%08x\n", cap.driver, cap.card, cap.capabilities);
    if (!(cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) || !(cap.capabilities & V4L2_CAP_STREAMING)) {
        fprintf(stderr, "device lacks video capture or streaming support\n");
        goto cleanup;
    }

    /* ---- probe mode: just show signal status of all channels ---- */
    if (probe) {
        for (int ch = 0; ch < 4; ch++) {
            int st = tvd_status(fd, ch);
            if (st < 0) { perror("G_FMT(private)"); goto cleanup; }
            printf("ch%d: signal=%d system=%s (raw 0x%02x)\n",
                   ch, st & 1, (st & 0x10) ? "PAL" : "NTSC", st);
        }
        rc = 0;
        goto cleanup;
    }

    /* ---- select input (must come BEFORE S_FMT: S_INPUT re-applies the format) ---- */
    {
        struct v4l2_input inp;
        memset(&inp, 0, sizeof inp);
        inp.index = input;
        if (xioctl(fd, VIDIOC_ENUM_INPUT, &inp) == 0)
            printf("input %d: %s\n", input, inp.name);
        unsigned int in = input;
        if (xioctl(fd, VIDIOC_S_INPUT, &in) < 0) { perror("S_INPUT"); goto cleanup; }
    }

    /* ---- format ---- */
    memset(&fmt, 0, sizeof fmt);
    fmt.type                = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width       = width;
    fmt.fmt.pix.height      = height;
    fmt.fmt.pix.pixelformat = pixfmt;
    fmt.fmt.pix.field       = V4L2_FIELD_NONE;
    if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0) { perror("S_FMT"); goto cleanup; }
    /* the driver silently substitutes a valid size/format instead of failing */
    if (fmt.fmt.pix.width != (unsigned)width || fmt.fmt.pix.height != (unsigned)height ||
        fmt.fmt.pix.pixelformat != pixfmt) {
        fprintf(stderr, "driver changed format to %ux%u fourcc=0x%08x "
                        "(allowed: 720x480 720x576 704x480 704x576, nv12/nv16)\n",
                fmt.fmt.pix.width, fmt.fmt.pix.height, fmt.fmt.pix.pixelformat);
        goto cleanup;
    }
    if (!fmt.fmt.pix.sizeimage || !fmt.fmt.pix.bytesperline) {
        fprintf(stderr, "driver returned invalid image size\n");
        goto cleanup;
    }
    const unsigned sizeimage = fmt.fmt.pix.sizeimage;
    printf("S_FMT ok: %ux%u %s sizeimage=%u bytesperline=%u\n",
           fmt.fmt.pix.width, fmt.fmt.pix.height, fmt_name,
           sizeimage, fmt.fmt.pix.bytesperline);

    /* ---- UV swap (private S_PARM; NV12 -> NV21) ---- */
    if (do_swap) {
        struct v4l2_streamparm p;
        memset(&p, 0, sizeof p);
        p.type = V4L2_BUF_TYPE_PRIVATE;
        p.parm.raw_data[0] = TVD_UV_SWAP;
        p.parm.raw_data[1] = 1;
        if (xioctl(fd, VIDIOC_S_PARM, &p) < 0) perror("S_PARM uv_swap");
        else printf("UV swapped (NV12 -> NV21)\n");
    }

    /* ---- signal check: S_FMT reset the decoder, give it time to lock ---- */
    {
        int s = wait_signal(fd, input, 2000);
        if (s < 0) { perror("G_FMT(private)"); goto cleanup; }
        if (s == 0) {
            if (!force) {
                fprintf(stderr, "no signal on TVD channel %d (use -F to stream anyway, -p to inspect)\n", input);
                goto cleanup;
            }
            fprintf(stderr, "warning: no signal on TVD channel %d, streaming anyway (-F)\n", input);
        } else {
            int st = tvd_status(fd, input);
            printf("signal locked on ch%d, system=%s\n", input, (st & 0x10) ? "PAL" : "NTSC");
        }
    }

    /* ---- buffers ---- */
    memset(&rb, 0, sizeof rb);
    rb.count  = nbuf;
    rb.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    rb.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd, VIDIOC_REQBUFS, &rb) < 0) { perror("REQBUFS"); goto cleanup; }
    printf("REQBUFS: asked %d got %u\n", nbuf, rb.count);
    if (rb.count < MIN_BUF) { fprintf(stderr, "driver gave only %u buffers\n", rb.count); goto cleanup; }
    if (rb.count > MAX_BUF) rb.count = MAX_BUF;

    for (unsigned i = 0; i < rb.count; i++) {
        struct v4l2_buffer b;
        memset(&b, 0, sizeof b);
        b.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index  = i;
        if (xioctl(fd, VIDIOC_QUERYBUF, &b) < 0) { perror("QUERYBUF"); goto cleanup; }
        if (b.length < sizeimage) {
            fprintf(stderr, "buffer %u too small: %u < %u\n", i, b.length, sizeimage);
            goto cleanup;
        }
        len[i] = b.length;
        map[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)b.m.offset);
        if (map[i] == MAP_FAILED) { perror("mmap"); goto cleanup; }
        mapped++;
        if (verbose) printf("buf %u: length=%u offset=0x%x\n", i, b.length, b.m.offset);
        if (xioctl(fd, VIDIOC_QBUF, &b) < 0) { perror("QBUF"); goto cleanup; }
    }

    frame = malloc(sizeimage);
    if (!frame) { perror("malloc"); goto cleanup; }

    if (out) {
        f = fopen(out, "wb");
        if (!f) { perror("fopen output"); goto cleanup; }
    }

    /* ---- stream ---- */
    if (xioctl(fd, VIDIOC_STREAMON, &t) < 0) { perror("STREAMON"); goto cleanup; }
    streaming = 1;
    printf("STREAMON ok\n");

    double t0 = now_s();
    unsigned last_seq = 0;
    int got = 0;
    while (got < frames && !g_stop) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, tmo);
        if (pr == 0) { fprintf(stderr, "timeout: no frame in %d ms (no signal?)\n", tmo); failed = 1; break; }
        if (pr < 0) {
            if (errno == EINTR) continue;
            perror("poll"); failed = 1; break;
        }
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            fprintf(stderr, "capture poll error: revents=0x%x\n", pfd.revents);
            failed = 1; break;
        }

        struct v4l2_buffer b;
        memset(&b, 0, sizeof b);
        b.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd, VIDIOC_DQBUF, &b) < 0) { perror("DQBUF"); failed = 1; break; }
        if (b.index >= mapped) {
            fprintf(stderr, "bad buffer index %u (mapped %u)\n", b.index, mapped);
            failed = 1; break;
        }
        if (b.flags & V4L2_BUF_FLAG_ERROR)
            fprintf(stderr, "frame %d: buffer %u flagged ERROR\n", got, b.index);

        unsigned used = b.bytesused ? b.bytesused : sizeimage;
        if (used > sizeimage) used = sizeimage;
        if (used != sizeimage)
            fprintf(stderr, "frame %d: bytesused=%u != sizeimage=%u\n", got, b.bytesused, sizeimage);

        if (verbose)
            printf("frame %d: index=%u bytesused=%u seq=%u dma=0x%08x\n",
                   got, b.index, b.bytesused, b.sequence, b.reserved);
        else if (got < 3 || got % 25 == 0)
            printf("frame %d: index=%u bytesused=%u seq=%u\n", got, b.index, b.bytesused, b.sequence);

        if (got > 0 && b.sequence != last_seq + 1)
            fprintf(stderr, "frame %d: sequence jump %u -> %u\n", got, last_seq, b.sequence);
        last_seq = b.sequence;

        /* copy out and hand the buffer back at once: the driver needs >= 3 queued
         * buffers, and a slow fwrite() while holding one would starve it. */
        memcpy(frame, map[b.index], used);
        if (xioctl(fd, VIDIOC_QBUF, &b) < 0) { perror("QBUF(requeue)"); failed = 1; break; }

        if (f && fwrite(frame, 1, used, f) != used) { perror("fwrite output"); failed = 1; break; }
        got++;
    }

    double dt = now_s() - t0;
    if (got > 0 && dt > 0)
        printf("captured %d frames in %.2f s (%.2f fps)\n", got, dt, got / dt);
    if (g_stop) printf("interrupted\n");
    if (!failed && !g_stop && got == frames) { rc = 0; printf("done\n"); }

cleanup:
    /* Shutdown order matters for this driver: capture_off() is not a DMA fence
     * (see the TODO in stop_generating()), so after STREAMOFF let the TVD finish
     * the frame it may still be writing before the buffers are unmapped/freed. */
    if (streaming) {
        xioctl(fd, VIDIOC_STREAMOFF, &t);
        usleep(200 * 1000);
    }
    if (f) fclose(f);
    free(frame);
    for (unsigned i = 0; i < mapped; i++) munmap(map[i], len[i]);
    if (mapped) {
        struct v4l2_requestbuffers z;
        memset(&z, 0, sizeof z);
        z.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        z.memory = V4L2_MEMORY_MMAP;
        z.count  = 0;
        xioctl(fd, VIDIOC_REQBUFS, &z);
    }
    if (fd >= 0) close(fd);
    return rc;
}
