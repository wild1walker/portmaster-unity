// Hardware video decoding (H.264, HEVC, VP8) through libpmhwdec (LGPL-2.1-or-later,
// https://github.com/Knifethrower/pmhwdec), loaded with dlopen
// from the library path or a port's own copy through UM_PMHWDEC=<path>: never linked or shipped here. libpmhwdec
// picks the handheld's decoder at run time (Allwinner's video engine, Rockchip MPP, V4L2 stateless
// or stateful) and checks it with its own start-up self-test. Without the library, on a device
// without a decoder, or for a stream it does not take (found from the parameter sets at
// configure), this decoder steps aside and um_codec gives the stream to the next decoder of its
// type (OpenH264, the system's libavcodec). Should libpmhwdec give up in the middle of a stream,
// a software decoder takes over from that access unit.
//
// Input: Annex B access units, as for OpenH264; the parameter sets (csd-0 / csd-1, codec config
// buffers) are sent ahead and again after a flush. VP8: the frames as the container holds them. Pictures come out as NV12 in presentation
// order with the time of the access unit they were coded in; 10-bit HEVC as its top 8 bits.
//
// UM_PMHWDEC=0: never used. UM_H264=openh264 / ffmpeg chooses among the software decoders only (the
// one that takes over when this one steps aside). libpmhwdec's own PMHWDEC_LOG=1 /
// PMHWDEC_BACKEND=... apply.
#define _GNU_SOURCE
#include "um_internal.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* ---- from pmhwdec.h (MIT), API version 1 --------------------------------------------------------- */
enum { PMHWDEC_CODEC_H264 = 0, PMHWDEC_CODEC_HEVC = 1, PMHWDEC_CODEC_VP8 = 3 };
enum { PMHWDEC_OK = 0, PMHWDEC_AGAIN = 1, PMHWDEC_ERROR = -1, PMHWDEC_UNSUPPORTED = -2 };
typedef struct { int max_width, max_height, max_bit_depth; const char *backend; } PmhwdecCaps;
typedef struct {
    int width, height;           /* visible size */
    int left, top;               /* the visible area inside the planes */
    int format;                  /* PMHWDEC_FMT_NV12 */
    const uint8_t *plane[2];     /* Y, interleaved UV */
    int stride[2];
    int64_t pts;
    int corrupt;
    int dmabuf_fd;
    uint32_t drm_fourcc;
    uint64_t drm_modifier;
    uint32_t offset[2];
    void *priv;
} PmhwdecPicture;
typedef struct PmhwdecDecoder PmhwdecDecoder;

static struct {
    int ok;
    int (*query)(int codec, PmhwdecCaps *caps);
    PmhwdecDecoder *(*open)(int codec, int width, int height);
    int (*send)(PmhwdecDecoder *d, const uint8_t *data, int size, int64_t pts);
    int (*get)(PmhwdecDecoder *d, PmhwdecPicture *pic);
    void (*put)(PmhwdecDecoder *d, PmhwdecPicture *pic);
    void (*flush)(PmhwdecDecoder *d);
    void (*close)(PmhwdecDecoder *d);
    const char *(*backend)(const PmhwdecDecoder *d);
} lib;
static pthread_once_t lib_once = PTHREAD_ONCE_INIT;

static void lib_load(void)
{
    const char *e = getenv("UM_PMHWDEC");
    if (e && !strcmp(e, "0")) return;
    void *h = dlopen(e && *e ? e : "libpmhwdec.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!h) { if (e && *e) um_log("pmhwdec: %s: %s", e, dlerror()); return; }
#define SYM(f, n) (*(void **)&lib.f = dlsym(h, n))
    if (SYM(query, "pmhwdec_query") && SYM(open, "pmhwdec_open") && SYM(send, "pmhwdec_send") && SYM(get, "pmhwdec_get") &&
        SYM(put, "pmhwdec_put") && SYM(flush, "pmhwdec_flush") && SYM(close, "pmhwdec_close") &&
        SYM(backend, "pmhwdec_backend_name")) {
        lib.ok = 1;
        um_log("pmhwdec: libpmhwdec.so.1 loaded");
    } else {
        um_log("pmhwdec: libpmhwdec.so.1 lacks the version 1 API: not used");
        dlclose(h);
    }
#undef SYM
}

/* ---- zero-copy loans ------------------------------------------------------------------------------
   With UM_ZEROCOPY on and a surface to show them, pictures that come as a linear NV12 dma-buf are lent
   to the codec as zero-copy frames instead of being copied; um_surface gives each back once the GPU is
   done with it. Given back on the decoder thread (the next drain). A decoder closes at once even with
   pictures still out: those stay valid on the screen (the GPU's import holds its own reference to the
   dma-buf) and are only freed when they come back, never put to the closed decoder. Keeping the decoder
   open for them instead held the video engine (Allwinner: the cedard helper) while a game kept its last
   picture on a surface it never updated again, and the next clip's decoder stalled or fell to software
   (Blasphemous, muOS: the game hung 60-130 s). At most UM_ZEROCOPY_MAX (3) pictures are out at
   once (the decoder's own pool is small); beyond that a picture is copied as before. */
#define FOURCC_NV12 0x3231564Eu
typedef struct lender {
    pthread_mutex_t mu;
    PmhwdecDecoder *dec;
    int out, closed;
    struct loan *back;          /* given back, not yet put */
} lender;
typedef struct loan { struct loan *next; lender *l; PmhwdecPicture pic; } loan;

static int zc_max(void)
{
    static int m;
    if (!m) { const char *e = getenv("UM_ZEROCOPY_MAX"); m = e && atoi(e) > 0 ? atoi(e) : 3; }
    return m;
}

static void loan_release(void *rel)
{
    loan *ln = rel;
    lender *l = ln->l;
    pthread_mutex_lock(&l->mu);
    if (!l->closed) { ln->next = l->back; l->back = ln; pthread_mutex_unlock(&l->mu); return; }
    free(ln);                                   /* its decoder is gone: nothing to put it back to */
    int last = --l->out == 0;
    pthread_mutex_unlock(&l->mu);
    if (last) { pthread_mutex_destroy(&l->mu); free(l); }
}

/* the pictures given back, to libpmhwdec (the decoder's thread) */
static void give_back(lender *l)
{
    if (!l) return;
    pthread_mutex_lock(&l->mu);
    loan *b = l->back;
    l->back = NULL;
    pthread_mutex_unlock(&l->mu);
    int n = 0;
    while (b) { loan *nx = b->next; lib.put(l->dec, &b->pic); free(b); b = nx; n++; }
    if (n) { pthread_mutex_lock(&l->mu); l->out -= n; pthread_mutex_unlock(&l->mu); }
}

/* the decoder closed now; pictures still out are freed as they come back */
static void dec_close(PmhwdecDecoder *dec, lender *l)
{
    if (!l) { if (dec) lib.close(dec); return; }
    pthread_mutex_lock(&l->mu);
    l->closed = 1;                              /* from here loan_release frees, never queues */
    loan *bk = l->back;
    l->back = NULL;
    pthread_mutex_unlock(&l->mu);
    int n = 0;
    while (bk) { loan *nx = bk->next; if (dec) lib.put(dec, &bk->pic); free(bk); bk = nx; n++; }
    pthread_mutex_lock(&l->mu);
    int out = l->out -= n;
    pthread_mutex_unlock(&l->mu);
    if (dec) lib.close(dec);
    if (!out) { pthread_mutex_destroy(&l->mu); free(l); }
    else UM_TRACE("pmhwdec: closed with %d pictures still on the screen", out);
}

/* ---- the decoder ------------------------------------------------------------------------------- */
typedef struct {
    um_dec base;
    const char *mime;
    int codec;                  /* PMHWDEC_CODEC_* */
    PmhwdecDecoder *dec;
    uint8_t *csd;               /* parameter sets, Annex B: sent at configure and before the first unit after a flush */
    size_t csdn;
    int csd_pending;
    uint8_t *buf;               /* parameter sets + access unit */
    size_t cap;
    um_format *fmt;             /* the input format, for a software decoder taking over */
    um_dec *sw;                 /* that decoder, after libpmhwdec gave up on the stream */
    int errors;
    lender *ln;                 /* with p->dec: its pictures lent as zero-copy frames */
} pmhwdec;

static int codec_of(const char *mime)
{
    if (mime && !strcasecmp(mime, UM_MIME_AVC)) return PMHWDEC_CODEC_H264;
    if (mime && !strcasecmp(mime, UM_MIME_HEVC)) return PMHWDEC_CODEC_HEVC;
    if (mime && !strcasecmp(mime, UM_MIME_VP8)) return PMHWDEC_CODEC_VP8;
    return -1;
}

static void add_csd(pmhwdec *p, const uint8_t *data, size_t n)
{
    if (!n || (p->csdn >= n && memmem(p->csd, p->csdn, data, n))) return;   /* already there */
    uint8_t *c = realloc(p->csd, p->csdn + n);
    if (!c) return;
    memcpy(c + p->csdn, data, n);
    p->csd = c;
    p->csdn += n;
}

/* every picture ready: to the codec, then back to libpmhwdec; the count */
static int drain(pmhwdec *p, um_emit *em)
{
    PmhwdecPicture pic;
    int n = 0;
    give_back(p->ln);
    while (lib.get(p->dec, &pic) == 1) {
        if (em && em->video_frame && p->ln && pic.dmabuf_fd >= 0 && pic.drm_fourcc == FOURCC_NV12 &&
            pic.drm_modifier == 0 && um_zerocopy()) {
            pthread_mutex_lock(&p->ln->mu);
            int ok = p->ln->out < zc_max();
            if (ok) p->ln->out++;
            pthread_mutex_unlock(&p->ln->mu);
            loan *ln = ok ? malloc(sizeof *ln) : NULL;
            um_frame *f = NULL;
            if (ln) {
                ln->l = p->ln; ln->pic = pic;
                uint32_t off[2] = { pic.offset[0] + (uint32_t)pic.top * pic.stride[0] + pic.left,
                                    pic.offset[1] + (uint32_t)(pic.top / 2) * pic.stride[1] + (pic.left & ~1) };
                uint32_t pitch[2] = { pic.stride[0], pic.stride[1] };
                f = um_frame_dmabuf(pic.width, pic.height, pic.dmabuf_fd, pic.drm_fourcc, off, pitch,
                                    p->codec != PMHWDEC_CODEC_VP8, loan_release, ln);
            }
            if (f) {
                f->pts_us = pic.pts;
                int r = em->video_frame(em->codec, f);
                if (r <= 0) { n++; continue; }      /* taken (or put on an error: back through loan_release) */
                free(f);                            /* declined: copied below */
            }
            free(ln);
            if (ok) { pthread_mutex_lock(&p->ln->mu); p->ln->out--; pthread_mutex_unlock(&p->ln->mu); }
        }
        if (em && em->video_nv12) {
            const uint8_t *y = pic.plane[0] + (size_t)pic.top * pic.stride[0] + pic.left;
            const uint8_t *uv = pic.plane[1] + (size_t)(pic.top / 2) * pic.stride[1] + (pic.left & ~1);
            em->video_nv12(em->codec, y, pic.stride[0], uv, pic.stride[1], pic.width, pic.height, pic.pts);
        }
        lib.put(p->dec, &pic);
        n++;
    }
    return n;
}

/* one unit (NULL / 0: end of stream); PMHWDEC_AGAIN (every picture buffer taken) is waited out by
   handing pictures on */
static int send_unit(pmhwdec *p, const uint8_t *data, size_t size, int64_t pts, um_emit *em)
{
    int64_t t0 = 0;
    for (int tries = 0;; tries++) {
        int64_t ts = um_now_us();
        int r = lib.send(p->dec, data, (int)size, pts);
        int64_t took = um_now_us() - ts;
        if (took > 500000) um_log("pmhwdec: one send took %lld ms (pts %lld, %d lent)", (long long)(took / 1000), (long long)pts, p->ln ? p->ln->out : 0);
        if (r != PMHWDEC_AGAIN) {
            if (t0) UM_TRACE("pmhwdec: a picture buffer freed after %lld us, %d tries", (long long)(um_now_us() - t0), tries);
            return r;
        }
        if (!t0) { t0 = um_now_us(); UM_TRACE("pmhwdec: every picture buffer taken at pts %lld, %d lent", (long long)pts, p->ln ? p->ln->out : 0); }
        else if (tries == 10) UM_TRACE("pmhwdec: still no buffer, a send %lld us, %d lent", (long long)(um_now_us() - ts), p->ln ? p->ln->out : 0);
        if (!drain(p, em)) {
            if (tries > 2000) { um_log("pmhwdec: no picture buffer frees up"); return PMHWDEC_ERROR; }
            usleep(1000);
        }
    }
}

/* libpmhwdec gave up on this stream: the first software decoder of its type that takes it */
static int to_software(pmhwdec *p, um_emit *em)
{
    send_unit(p, NULL, 0, 0, em);                    /* the pictures still in its reorder queue */
    drain(p, em);
    dec_close(p->dec, p->ln);
    p->dec = NULL;
    p->ln = NULL;
    um_dec *(*cands[])(const char *) = { p->codec == PMHWDEC_CODEC_H264 ? um_h264_create : p->codec == PMHWDEC_CODEC_VP8 ? um_vpx_create : NULL,
                                         um_ffmpeg_create };
    for (size_t i = 0; i < sizeof cands / sizeof cands[0] && !p->sw; i++) {
        um_dec *d = cands[i] ? cands[i](p->mime) : NULL;
        if (!d) continue;
        um_format *o = um_format_new();
        if (d->configure(d, p->fmt, o) == UM_OK) p->sw = d;
        else d->destroy(d);
        um_format_free(o);
    }
    if (!p->sw) { um_log("pmhwdec: the stream was refused and no software decoder takes it"); return UM_ERR_UNSUPPORTED; }
    um_log("pmhwdec: the hardware decoder gave up on the stream; %s goes on from here", p->sw->name);
    if (p->csdn) p->sw->decode(p->sw, p->csd, p->csdn, 0, UM_BUFFER_FLAG_CODEC_CONFIG, em);
    return UM_OK;
}

static int p_configure(um_dec *d, const um_format *in, um_format *out)
{
    pmhwdec *p = (pmhwdec *)d;
    (void)out;
    PmhwdecCaps caps;
    if (lib.query(p->codec, &caps) != 0) { um_log("pmhwdec: no hardware decoder for %s here", p->mime); return UM_ERR_UNSUPPORTED; }
    int32_t w = 0, h = 0;
    um_format_get_int32(in, UM_KEY_WIDTH, &w);
    um_format_get_int32(in, UM_KEY_HEIGHT, &h);
    size_t n0 = 0, n1 = 0;
    const uint8_t *c0 = um_format_get_buffer(in, "csd-0", &n0), *c1 = um_format_get_buffer(in, "csd-1", &n1);
    if (c0) add_csd(p, c0, n0);
    if (c1) add_csd(p, c1, n1);
    p->dec = lib.open(p->codec, w, h);
    if (!p->dec) { um_log("pmhwdec: %dx%d not for %s", w, h, caps.backend); return UM_ERR_UNSUPPORTED; }
    if (um_zerocopy() && (p->ln = calloc(1, sizeof *p->ln))) { pthread_mutex_init(&p->ln->mu, NULL); p->ln->dec = p->dec; }
    /* the parameter sets now: a stream the hardware does not take (10-bit on an 8-bit decoder,
       interlaced...) is refused here and goes to the software decoders */
    if (p->csdn && send_unit(p, p->csd, p->csdn, 0, NULL) == PMHWDEC_UNSUPPORTED) {
        um_log("pmhwdec: %s refuses the stream", lib.backend(p->dec));
        dec_close(p->dec, p->ln);
        p->dec = NULL;
        p->ln = NULL;
        return UM_ERR_UNSUPPORTED;
    }
    um_format_free(p->fmt);
    p->fmt = um_format_copy(in);
    um_log("pmhwdec: %s %dx%d on %s", p->codec == PMHWDEC_CODEC_H264 ? "H.264" : p->codec == PMHWDEC_CODEC_VP8 ? "VP8" : "HEVC", w, h,
           lib.backend(p->dec));
    return UM_OK;
}

static int p_decode(um_dec *d, const uint8_t *data, size_t size, int64_t pts, uint32_t flags, um_emit *em)
{
    pmhwdec *p = (pmhwdec *)d;
    if (p->sw) return p->sw->decode(p->sw, data, size, pts, flags, em);
    if (!p->dec) return UM_ERR_STATE;
    int r = PMHWDEC_OK;
    if (flags & UM_BUFFER_FLAG_CODEC_CONFIG) {
        add_csd(p, data, size);
        r = send_unit(p, data, size, pts, em);
    } else if (size) {
        const uint8_t *in = data;
        size_t n = size;
        if (p->csd_pending && p->csdn) {
            if (p->cap < p->csdn + size) {
                uint8_t *b = realloc(p->buf, p->csdn + size);
                if (!b) return UM_ERR_UNKNOWN;
                p->buf = b;
                p->cap = p->csdn + size;
            }
            memcpy(p->buf, p->csd, p->csdn);
            memcpy(p->buf + p->csdn, data, size);
            in = p->buf;
            n = p->csdn + size;
        }
        r = send_unit(p, in, n, pts, em);
        if (r != PMHWDEC_UNSUPPORTED) p->csd_pending = 0;
    }
    if (r == PMHWDEC_UNSUPPORTED) {
        if (to_software(p, em) != UM_OK) return UM_ERR_UNSUPPORTED;
        return (flags & UM_BUFFER_FLAG_CODEC_CONFIG) ? UM_OK : p->sw->decode(p->sw, data, size, pts, flags, em);
    }
    if (r == PMHWDEC_ERROR && p->errors++ < 5) um_log("pmhwdec: access unit at %lld us dropped", (long long)pts);
    if (flags & UM_BUFFER_FLAG_END_OF_STREAM) send_unit(p, NULL, 0, 0, em);
    drain(p, em);
    return UM_OK;
}

static void p_flush(um_dec *d)
{
    pmhwdec *p = (pmhwdec *)d;
    if (p->sw) { p->sw->flush(p->sw); return; }
    if (p->dec) lib.flush(p->dec);
    p->csd_pending = 1;
}

static void p_destroy(um_dec *d)
{
    pmhwdec *p = (pmhwdec *)d;
    if (p->dec) dec_close(p->dec, p->ln);
    if (p->sw) p->sw->destroy(p->sw);
    um_format_free(p->fmt);
    free(p->csd);
    free(p->buf);
    free(p);
}

um_dec *um_pmhwdec_create(const char *mime)
{
    pthread_once(&lib_once, lib_load);
    int codec = codec_of(mime);
    PmhwdecCaps caps;
    if (!lib.ok || codec < 0 || lib.query(codec, &caps) != 0) return NULL;
    pmhwdec *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->mime = codec == PMHWDEC_CODEC_H264 ? UM_MIME_AVC : codec == PMHWDEC_CODEC_VP8 ? UM_MIME_VP8 : UM_MIME_HEVC;
    p->codec = codec;
    p->base.name = "pmhwdec";
    p->base.configure = p_configure;
    p->base.decode = p_decode;
    p->base.flush = p_flush;
    p->base.destroy = p_destroy;
    return &p->base;
}
