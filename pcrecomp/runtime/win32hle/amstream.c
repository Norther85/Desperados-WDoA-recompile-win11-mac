/*
 * amstream.c - ActiveMovie's multimedia streams (amstream.dll's
 * AMMultiMediaStream, DirectX Media 5) on ffmpeg: how a 1997-98 game plays a
 * movie into a DirectDraw surface. Commandos: Behind Enemy Lines plays its
 * intro and mission movies this way (Cinepak .avi with MS ADPCM sound), and
 * stops at "insert the CD" when one will not open.
 *
 * The game makes an AMMultiMediaStream, adds the video stream (with its
 * DirectDraw object) and usually the audio one with the default renderer,
 * opens the file, gets a DirectDraw sample from the video stream (on a
 * surface of its own, or one made here), sets the stream running and calls
 * the sample's Update once a frame, blitting the surface to the screen, until
 * Update says MS_S_ENDOFSTREAM. Here libavformat reads the file and libavcodec
 * decodes it; Update waits for the next frame's time (the machine given up
 * meanwhile) and converts the frame into the sample's surface; the sound goes
 * to the DirectSound mixer as a host stream (dsound.c) as it is read.
 *
 * Objects are hle_com_new objects, their host state (in guest memory) at +8.
 * The two media streams are parts of their multimedia stream and count with
 * it, as aggregated COM objects do; a sample counts on its own and holds its
 * multimedia stream and its surface. Without HLE_WITH_FFMPEG OpenFile fails,
 * as with a movie that is not there. HLE_MOVIETRACE=1 logs the calls.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "win32hle.h"
#include "ddraw_int.h"
#ifdef HLE_WITH_FFMPEG
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
#endif

#define S_OK 0u
#define E_NOINTERFACE 0x80004002u
#define E_POINTER 0x80004003u
#define E_FAIL 0x80004005u
#define E_NOTIMPL 0x80004001u
#define MS_S_ENDOFSTREAM 0x00040003u
#define MS_E_PURPOSEID 0x80040402u
#define MS_E_NOSTREAM 0x80040403u
#define AMMSF_ADDDEFAULTRENDERER 0x1u
#define AMMSF_RUN 0x8u
#define STREAMSTATE_RUN 1u

static const uint8_t MSPID_PrimaryVideo[16] = { 0x6A, 0xF5, 0x5F, 0xA3, 0xDA, 0x9F, 0xD0, 0x11,
                                                0x8F, 0xDF, 0x00, 0xC0, 0x4F, 0xD9, 0x18, 0x9D };
static const uint8_t MSPID_PrimaryAudio[16] = { 0x6B, 0xF5, 0x5F, 0xA3, 0xDA, 0x9F, 0xD0, 0x11,
                                                0x8F, 0xDF, 0x00, 0xC0, 0x4F, 0xD9, 0x18, 0x9D };
static const uint8_t CLSID_AMMultiMediaStream[16] = { 0xE5, 0x7C, 0xC4, 0x49, 0xA4, 0x9B, 0xD0, 0x11,
                                                      0x82, 0x12, 0x00, 0xC0, 0x4F, 0xC3, 0x2C, 0x45 };

static int movietrace(void) { static int on = -1; if (on < 0) on = getenv("HLE_MOVIETRACE") != NULL; return on; }
#define TRACE(...) do { if (movietrace()) fprintf(stderr, "[amstream] " __VA_ARGS__); } while (0)

typedef struct movie {
    uint32_t self, vstream, astream, dd;                 /* the objects; 0: that stream was not added */
    int audio_wanted, state, eos, opened;
    uint32_t t0;                                         /* hle_ticks_ms when it started running */
    int w, h;
    double fps;
    int64_t duration, frame_start, frame_end;            /* 100 ns */
#ifdef HLE_WITH_FFMPEG
    AVFormatContext *fmt;
    AVCodecContext *vdec, *adec;
    SwrContext *swr;
    struct SwsContext *sws;
    AVFrame *frame, *aframe;
    AVPacket *pkt;
    int vs, as, sound, read_done;
#endif
} movie_t;
typedef struct { movie_t *m; uint32_t surface; int32_t rect[4]; } sample_t;

static uint32_t g_vt_movie, g_vt_video, g_vt_audio, g_vt_sample;
static movie_t *M(uint32_t obj) { return (movie_t *)hle_ptr(MEM32(obj + 8)); }
static sample_t *SM(uint32_t obj) { return (sample_t *)hle_ptr(MEM32(obj + 8)); }

/* A COM call on a guest object: its vtable's slot, this first. */
static uint32_t vcall(uint32_t obj, int slot, int nargs, const uint32_t *args) {
    uint32_t a[8] = { obj };
    for (int i = 0; i < nargs && i < 7; i++) a[i + 1] = args[i];
    return hle_call_guest(MEM32(MEM32(obj) + 4u * (uint32_t)slot), nargs + 1, a);
}

/* ---- decoding ---- */

#ifdef HLE_WITH_FFMPEG
static void close_media(movie_t *m) {
    if (m->sound >= 0) hle_audio_stream_close(m->sound), m->sound = -1;
    if (m->swr) swr_free(&m->swr);
    if (m->sws) sws_freeContext(m->sws), m->sws = NULL;
    if (m->vdec) avcodec_free_context(&m->vdec);
    if (m->adec) avcodec_free_context(&m->adec);
    if (m->fmt) avformat_close_input(&m->fmt);
    av_frame_free(&m->frame);
    av_frame_free(&m->aframe);
    av_packet_free(&m->pkt);
    m->opened = 0;
}
static AVCodecContext *open_decoder(AVStream *st) {
    const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
    AVCodecContext *d = c ? avcodec_alloc_context3(c) : NULL;
    if (d && (avcodec_parameters_to_context(d, st->codecpar) < 0 || avcodec_open2(d, c, NULL) < 0)) avcodec_free_context(&d);
    return d;
}
static int open_media(movie_t *m, const char *path) {
    m->sound = -1;
    if (avformat_open_input(&m->fmt, path, NULL, NULL) < 0 || avformat_find_stream_info(m->fmt, NULL) < 0) return 0;
    m->vs = av_find_best_stream(m->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    m->as = av_find_best_stream(m->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (m->vs < 0 || !(m->vdec = open_decoder(m->fmt->streams[m->vs]))) return 0;
    AVStream *v = m->fmt->streams[m->vs];
    m->w = m->vdec->width, m->h = m->vdec->height;
    AVRational r = v->avg_frame_rate.num ? v->avg_frame_rate : v->r_frame_rate;
    m->fps = r.num && r.den ? av_q2d(r) : 15.0;
    m->duration = m->fmt->duration > 0 ? m->fmt->duration * 10 : 0;
    if (m->audio_wanted && m->as >= 0 && (m->adec = open_decoder(m->fmt->streams[m->as]))) {
        int ch = m->adec->ch_layout.nb_channels > 1 ? 2 : 1;
        AVChannelLayout out = ch == 2 ? (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO : (AVChannelLayout)AV_CHANNEL_LAYOUT_MONO;
        swr_alloc_set_opts2(&m->swr, &out, AV_SAMPLE_FMT_S16, m->adec->sample_rate, &m->adec->ch_layout,
                            m->adec->sample_fmt, m->adec->sample_rate, 0, NULL);
        if (m->swr && swr_init(m->swr) == 0) m->sound = hle_audio_stream_open(m->adec->sample_rate, ch);
    }
    m->frame = av_frame_alloc(), m->aframe = av_frame_alloc(), m->pkt = av_packet_alloc();
    m->opened = 1;
    return 1;
}
static void push_audio(movie_t *m) {
    if (m->sound < 0 || !m->swr) return;
    int16_t out[8192 * 2];
    uint8_t *o = (uint8_t *)out;
    int n = swr_convert(m->swr, &o, 8192, (const uint8_t **)m->aframe->extended_data, m->aframe->nb_samples);
    if (n > 0) hle_audio_stream_push(m->sound, out, n);
}
/* Read on until a video frame is decoded (the sound met on the way goes to
 * the mixer): 0 at the end. */
static int next_frame(movie_t *m) {
    for (;;) {
        int r = avcodec_receive_frame(m->vdec, m->frame);
        if (r == 0) return 1;
        if (r != AVERROR(EAGAIN) || m->read_done) return 0;
        if (av_read_frame(m->fmt, m->pkt) < 0) { avcodec_send_packet(m->vdec, NULL); m->read_done = 1; continue; }
        if (m->pkt->stream_index == m->vs) avcodec_send_packet(m->vdec, m->pkt);
        else if (m->adec && m->pkt->stream_index == m->as && avcodec_send_packet(m->adec, m->pkt) == 0)
            while (avcodec_receive_frame(m->adec, m->aframe) == 0) push_audio(m);
        av_packet_unref(m->pkt);
    }
}
/* The frame into the surface's rectangle, in the surface's pixel format. */
static void put_frame(movie_t *m, sample_t *s) {
    uint8_t *px;
    int w, h, pitch, bpp;
    if (!hle_dd_surface_pixels(s->surface, &px, &w, &h, &pitch, &bpp)) return;
    int l = s->rect[0], t = s->rect[1], rw = s->rect[2] - l, rh = s->rect[3] - t;
    if (l < 0 || t < 0 || rw <= 0 || rh <= 0 || l + rw > w || t + rh > h) l = t = 0, rw = w, rh = h;
    if (bpp == 8) return;                                /* a palette of the movie's own: not here */
    surf_t *sf = hle_dd_surf(s->surface);
    enum AVPixelFormat out = bpp == 32 ? AV_PIX_FMT_BGR0 : bpp == 24 ? AV_PIX_FMT_BGR24
                           : sf && sf->gmask == 0x03E0u ? AV_PIX_FMT_RGB555LE : AV_PIX_FMT_RGB565LE;
    m->sws = sws_getCachedContext(m->sws, m->frame->width, m->frame->height, m->frame->format, rw, rh, out,
                                  SWS_BILINEAR, NULL, NULL, NULL);
    if (!m->sws) return;
    uint8_t *dst[4] = { px + (size_t)t * pitch + (size_t)l * (bpp / 8) };
    int dst_pitch[4] = { pitch };
    sws_scale(m->sws, (const uint8_t *const *)m->frame->data, m->frame->linesize, 0, m->frame->height, dst, dst_pitch);
}
static int64_t frame_ms(movie_t *m) {                   /* the decoded frame's time from the start */
    AVStream *v = m->fmt->streams[m->vs];
    int64_t pts = m->frame->best_effort_timestamp;
    if (pts == AV_NOPTS_VALUE) return (int64_t)(m->frame_start / 10000 + 1000.0 / m->fps);
    int64_t start = v->start_time != AV_NOPTS_VALUE ? v->start_time : 0;
    return av_rescale_q(pts - start, v->time_base, (AVRational){ 1, 1000 });
}
#endif

/* ---- IAMMultiMediaStream ---- */

static void movie_free(movie_t *m) {
#ifdef HLE_WITH_FFMPEG
    close_media(m);
#endif
    if (m->vstream) hle_com_free(m->vstream);
    if (m->astream) hle_com_free(m->astream);
    hle_com_free(m->self);
    hle_free(m);
}
static uint32_t movie_release(movie_t *m) {
    uint32_t n = --MEM32(m->self + 4);
    if (!n) { TRACE("the movie is let go\n"); movie_free(m); }
    return n;
}
static void m_QueryInterface(void) {                     /* any of its interfaces is this one */
    if (A32(2)) MEM32(A32(2)) = A32(0);
    MEM32(A32(0) + 4)++;
    RET(S_OK, 3);
}
static void m_AddRef(void) { RET(++MEM32(A32(0) + 4), 1); }
static void m_Release(void) { RET(movie_release(M(A32(0))), 1); }
static void m_GetInformation(void) {                     /* (this, &flags, &type) */
    if (A32(1)) MEM32(A32(1)) = 0x3u;                    /* MMSSF_HASCLOCK | MMSSF_SUPPORTSEEK */
    if (A32(2)) MEM32(A32(2)) = 0;                       /* STREAMTYPE_READ */
    RET(S_OK, 3);
}
static uint32_t stream_for(movie_t *m, const uint8_t *purpose) {
    if (!purpose) return 0;
    if (!memcmp(purpose, MSPID_PrimaryVideo, 16)) return m->vstream;
    if (!memcmp(purpose, MSPID_PrimaryAudio, 16)) return m->astream;
    return 0;
}
static void m_GetMediaStream(void) {                     /* (this, purpose, &stream) */
    movie_t *m = M(A32(0));
    uint32_t s = stream_for(m, (const uint8_t *)APTR(1));
    if (A32(2)) MEM32(A32(2)) = s;
    if (!s) RET(MS_E_NOSTREAM, 3);
    MEM32(m->self + 4)++;
    RET(S_OK, 3);
}
static void m_EnumMediaStreams(void) {                   /* (this, index, &stream) */
    movie_t *m = M(A32(0));
    uint32_t list[2] = { m->vstream, m->astream }, s = 0;
    int k = 0;
    for (int i = 0; i < 2; i++) if (list[i] && k++ == (int)A32(1)) s = list[i];
    if (A32(2)) MEM32(A32(2)) = s;
    if (!s) RET(1u, 3);                                  /* S_FALSE: no more */
    MEM32(m->self + 4)++;
    RET(S_OK, 3);
}
static void m_GetState(void) { if (A32(1)) MEM32(A32(1)) = (uint32_t)M(A32(0))->state; RET(S_OK, 2); }
static void m_SetState(void) {                           /* (this, STREAMSTATE_STOP or _RUN) */
    movie_t *m = M(A32(0));
    int run = A32(1) == STREAMSTATE_RUN;
    if (run && !m->state) m->t0 = hle_ticks_ms() - (uint32_t)(m->frame_end / 10000);
#ifdef HLE_WITH_FFMPEG
    if (!run && m->sound >= 0) hle_audio_stream_close(m->sound), m->sound = -1;   /* stopped: its sound stops too */
#endif
    m->state = run;
    TRACE("SetState(%s)\n", run ? "run" : "stop");
    RET(S_OK, 2);
}
static void m_GetTime(void) {                            /* (this, &time): 100 ns since it started */
    movie_t *m = M(A32(0));
    int64_t t = m->state ? (int64_t)(hle_ticks_ms() - m->t0) * 10000 : m->frame_end;
    if (A32(1)) MEM32(A32(1)) = (uint32_t)t, MEM32(A32(1) + 4) = (uint32_t)((uint64_t)t >> 32);
    RET(S_OK, 2);
}
static void m_GetDuration(void) {
    movie_t *m = M(A32(0));
    if (A32(1)) MEM32(A32(1)) = (uint32_t)m->duration, MEM32(A32(1) + 4) = (uint32_t)((uint64_t)m->duration >> 32);
    RET(m->duration ? S_OK : 1u, 2);
}
static void m_Seek(void) {                               /* (this, time as two dwords): to the start only */
#ifdef HLE_WITH_FFMPEG
    movie_t *m = M(A32(0));
    int64_t t = (int64_t)((uint64_t)A32(2) << 32 | A32(1));
    if (m->opened) {
        av_seek_frame(m->fmt, -1, t / 10, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(m->vdec);
        if (m->adec) avcodec_flush_buffers(m->adec);
        m->read_done = 0, m->eos = 0, m->frame_start = m->frame_end = t;
        m->t0 = hle_ticks_ms() - (uint32_t)(t / 10000);
    }
#endif
    RET(S_OK, 3);
}
static void m_GetEndOfStreamEventHandle(void) { if (A32(1)) MEM32(A32(1)) = 0; RET(E_NOTIMPL, 2); }
static void m_Initialize(void) { TRACE("Initialize(type %u, flags %#x)\n", A32(1), A32(2)); RET(S_OK, 4); }
static void m_GetFilterGraph(void) { if (A32(1)) MEM32(A32(1)) = 0; RET(S_OK, 2); }
static void m_GetFilter(void) { if (A32(1)) MEM32(A32(1)) = 0; RET(E_NOTIMPL, 2); }
static void m_AddMediaStream(void) {                     /* (this, object, purpose, flags, &stream) */
    movie_t *m = M(A32(0));
    const uint8_t *purpose = (const uint8_t *)APTR(2);
    uint32_t *slot = !purpose ? NULL : !memcmp(purpose, MSPID_PrimaryVideo, 16) ? &m->vstream
                   : !memcmp(purpose, MSPID_PrimaryAudio, 16) ? &m->astream : NULL;
    if (!slot) { char g[40]; if (purpose) hle_guid_string(purpose, g); TRACE("AddMediaStream(%s): no such purpose\n", purpose ? g : "NULL"); RET(MS_E_PURPOSEID, 5); }
    int video = slot == &m->vstream;
    if (!*slot) {
        *slot = hle_com_new(video ? g_vt_video : g_vt_audio, 12);
        MEM32(*slot + 8) = hle_va(m);
    }
    if (video) m->dd = A32(1);
    else m->audio_wanted = 1;                            /* with AMMSF_ADDDEFAULTRENDERER or not, the sound is played */
    TRACE("AddMediaStream(%s, flags %#x)\n", video ? "video" : "audio", A32(3));
    if (A32(4)) MEM32(A32(4)) = *slot, MEM32(m->self + 4)++;
    RET(S_OK, 5);
}
static void m_OpenFile(void) {                           /* (this, wide file name, flags) */
    movie_t *m = M(A32(0));
    char name[520], host[1024];
    const uint16_t *w = (const uint16_t *)APTR(1);
    size_t k = 0;
    for (; w && w[k] && k + 1 < sizeof name; k++) name[k] = w[k] < 0x80 ? (char)w[k] : '?';
    name[k] = 0;
    int ok = 0;
#ifdef HLE_WITH_FFMPEG
    if (m->opened) close_media(m);
    if (hle_host_path(name, host, sizeof host)) ok = open_media(m, host);
    if (!ok) close_media(m);
#else
    (void)host;
#endif
    fprintf(stderr, "[amstream] %s: %s", name, ok ? "" : "cannot play it\n");
    if (ok) fprintf(stderr, "%dx%d, %.2f fps, %.1f s%s\n", m->w, m->h, m->fps, (double)m->duration / 1e7,
                    m->audio_wanted ? "" : ", no sound asked for");
    if (!ok) RET(0x80070002u, 3);                        /* file not found */
    m->eos = 0, m->frame_start = m->frame_end = 0;
    if (A32(2) & AMMSF_RUN) m->state = 1, m->t0 = hle_ticks_ms();
    RET(S_OK, 3);
}
static void m_OpenMoniker(void) { RET(E_NOTIMPL, 4); }
static void m_Render(void) { RET(S_OK, 2); }

/* ---- the media streams: IMediaStream, and IDirectDrawMediaStream for the video ---- */

static void s_AddRef(void) { movie_t *m = M(A32(0)); RET(++MEM32(m->self + 4), 1); }
static void s_Release(void) { RET(movie_release(M(A32(0))), 1); }
static void s_QueryInterface(void) {
    movie_t *m = M(A32(0));
    if (A32(2)) MEM32(A32(2)) = A32(0);
    MEM32(m->self + 4)++;
    RET(S_OK, 3);
}
static void s_GetMultiMediaStream(void) {
    movie_t *m = M(A32(0));
    if (A32(1)) MEM32(A32(1)) = m->self, MEM32(m->self + 4)++;
    RET(S_OK, 2);
}
static void s_GetInformation(void) {                     /* (this, &purpose, &type) */
    movie_t *m = M(A32(0));
    if (A32(1)) memcpy(APTR(1), A32(0) == m->vstream ? MSPID_PrimaryVideo : MSPID_PrimaryAudio, 16);
    if (A32(2)) MEM32(A32(2)) = 0;
    RET(S_OK, 3);
}
static void s_SetSameFormat(void) { RET(S_OK, 3); }
static void s_SendEndOfStream(void) { RET(S_OK, 2); }
static void s_notimpl3(void) { RET(E_NOTIMPL, 3); }
static void s_notimpl4(void) { RET(E_NOTIMPL, 4); }
/* A DDSURFACEDESC of the movie's size, in the display's pixel format. */
static void put_desc(uint32_t d, movie_t *m) {
    int dw, dh, bpp;
    hle_dd_mode(&dw, &dh, &bpp);
    if (bpp < 16) bpp = 16;
    memset(hle_ptr(d), 0, 108);
    MEM32(d) = 108;
    MEM32(d + 4) = 0x1u | 0x2u | 0x4u | 0x1000u;         /* CAPS, HEIGHT, WIDTH, PIXELFORMAT */
    MEM32(d + 8) = (uint32_t)m->h, MEM32(d + 12) = (uint32_t)m->w;
    MEM32(d + 72) = 32, MEM32(d + 76) = 0x40u, MEM32(d + 84) = (uint32_t)bpp;   /* DDPF_RGB */
    if (bpp == 16) MEM32(d + 88) = 0xF800u, MEM32(d + 92) = 0x07E0u, MEM32(d + 96) = 0x001Fu;
    else MEM32(d + 88) = 0xFF0000u, MEM32(d + 92) = 0xFF00u, MEM32(d + 96) = 0xFFu;
    MEM32(d + 104) = 0x40u | 0x800u;                     /* OFFSCREENPLAIN | SYSTEMMEMORY */
}
static void v_GetFormat(void) {                          /* (this, &current, &palette, &desired, &flags) */
    movie_t *m = M(A32(0));
    if (A32(1)) put_desc(A32(1), m);
    if (A32(2)) MEM32(A32(2)) = 0;
    if (A32(3)) put_desc(A32(3), m);
    if (A32(4)) MEM32(A32(4)) = 0;
    RET(m->opened ? S_OK : MS_E_NOSTREAM, 5);
}
static void v_SetFormat(void) { RET(S_OK, 3); }          /* any: the frames are converted to the surface's */
static void v_GetDirectDraw(void) {
    movie_t *m = M(A32(0));
    if (A32(1)) MEM32(A32(1)) = m->dd;
    if (m->dd) vcall(m->dd, 1, 0, NULL);                  /* AddRef */
    RET(S_OK, 2);
}
static void v_SetDirectDraw(void) { M(A32(0))->dd = A32(1); RET(S_OK, 2); }
static void v_CreateSample(void) {                       /* (this, surface or 0, &rect or 0, flags, &sample) */
    movie_t *m = M(A32(0));
    uint32_t surface = A32(1);
    if (!A32(4)) RET(E_POINTER, 5);
    if (surface) vcall(surface, 1, 0, NULL);             /* the sample holds it */
    else surface = hle_dd_new_surface(m->w > 0 ? m->w : 320, m->h > 0 ? m->h : 240, 0);
    if (!surface) RET(E_FAIL, 5);
    sample_t *s = (sample_t *)hle_alloc(sizeof *s);
    s->m = m, s->surface = surface;
    if (A32(2)) for (int i = 0; i < 4; i++) s->rect[i] = (int32_t)MEM32(A32(2) + 4u * (uint32_t)i);
    else s->rect[2] = m->w, s->rect[3] = m->h;
    uint32_t o = hle_com_new(g_vt_sample, 12);
    MEM32(o + 8) = hle_va(s);
    MEM32(m->self + 4)++;                                /* and its movie */
    MEM32(A32(4)) = o;
    TRACE("CreateSample(%s surface, %d,%d-%d,%d)\n", A32(1) ? "the game's" : "a new", s->rect[0], s->rect[1], s->rect[2], s->rect[3]);
    RET(S_OK, 5);
}
static void v_GetTimePerFrame(void) {
    movie_t *m = M(A32(0));
    int64_t t = m->fps > 0 ? (int64_t)(1e7 / m->fps) : 666666;
    if (A32(1)) MEM32(A32(1)) = (uint32_t)t, MEM32(A32(1) + 4) = (uint32_t)((uint64_t)t >> 32);
    RET(S_OK, 2);
}

/* ---- IDirectDrawStreamSample ---- */

static void p_AddRef(void) { RET(++MEM32(A32(0) + 4), 1); }
static void p_Release(void) {
    uint32_t self = A32(0), n = --MEM32(self + 4);
    if (!n) {
        sample_t *s = SM(self);
        movie_t *m = s->m;
        uint32_t surface = s->surface;
        hle_free(s);
        hle_com_free(self);
        vcall(surface, 2, 0, NULL);                      /* Release */
        movie_release(m);
    }
    RET(n, 1);
}
static void p_GetMediaStream(void) {
    movie_t *m = SM(A32(0))->m;
    if (A32(1)) MEM32(A32(1)) = m->vstream, MEM32(m->self + 4)++;
    RET(S_OK, 2);
}
static void put_time(uint32_t at, int64_t t) { if (at) MEM32(at) = (uint32_t)t, MEM32(at + 4) = (uint32_t)((uint64_t)t >> 32); }
static void p_GetSampleTimes(void) {                     /* (this, &start, &end, &current) */
    movie_t *m = SM(A32(0))->m;
    put_time(A32(1), m->frame_start), put_time(A32(2), m->frame_end);
    put_time(A32(3), m->state ? (int64_t)(hle_ticks_ms() - m->t0) * 10000 : m->frame_end);
    RET(S_OK, 4);
}
static void p_SetSampleTimes(void) { RET(S_OK, 3); }
/* (this, flags, event, APC, APC data): the next frame, when its time has
 * come, in the surface; MS_S_ENDOFSTREAM after the last. Always done before
 * returning; an event given is set. */
static void p_Update(void) {
    uint32_t r = MS_S_ENDOFSTREAM;
#ifdef HLE_WITH_FFMPEG
    sample_t *s = SM(A32(0));
    movie_t *m = s->m;
    if (m->opened && !m->eos) {
        if (!m->state) m->state = 1, m->t0 = hle_ticks_ms();   /* an Update before SetState(RUN) runs it */
        if (next_frame(m)) {
            int64_t at = frame_ms(m);
            for (;;) {                                   /* wait for its time, the machine given up */
                int64_t now = (int64_t)(hle_ticks_ms() - m->t0);
                if (now >= at || !m->state) break;
                int64_t d = at - now > 20 ? 20 : at - now;
                hle_block_begin();
                usleep((useconds_t)(d * 1000));
                hle_block_end();
            }
            put_frame(m, s);
            m->frame_start = at * 10000, m->frame_end = m->frame_start + (int64_t)(1e7 / m->fps);
            r = S_OK;
        } else {
            m->eos = 1;
            TRACE("the end\n");
        }
    }
#endif
    if (A32(2)) hle_set_event(A32(2));
    RET(r, 5);
}
static void p_CompletionStatus(void) { RET(SM(A32(0))->m->eos ? MS_S_ENDOFSTREAM : S_OK, 3); }
static void p_GetSurface(void) {                         /* (this, &surface, &rect) */
    sample_t *s = SM(A32(0));
    if (A32(1)) MEM32(A32(1)) = s->surface, vcall(s->surface, 1, 0, NULL);
    if (A32(2)) for (int i = 0; i < 4; i++) MEM32(A32(2) + 4u * (uint32_t)i) = (uint32_t)s->rect[i];
    RET(S_OK, 3);
}
static void p_SetRect(void) {
    sample_t *s = SM(A32(0));
    if (A32(1)) for (int i = 0; i < 4; i++) s->rect[i] = (int32_t)MEM32(A32(1) + 4u * (uint32_t)i);
    RET(S_OK, 2);
}

/* ---- the class ---- */

static void vtables(void) {
    if (g_vt_movie) return;
    static const win32hle_shim mv[] = {
        { "IAMMultiMediaStream::QueryInterface", m_QueryInterface }, { "IAMMultiMediaStream::AddRef", m_AddRef },
        { "IAMMultiMediaStream::Release", m_Release }, { "IAMMultiMediaStream::GetInformation", m_GetInformation },
        { "IAMMultiMediaStream::GetMediaStream", m_GetMediaStream }, { "IAMMultiMediaStream::EnumMediaStreams", m_EnumMediaStreams },
        { "IAMMultiMediaStream::GetState", m_GetState }, { "IAMMultiMediaStream::SetState", m_SetState },
        { "IAMMultiMediaStream::GetTime", m_GetTime }, { "IAMMultiMediaStream::GetDuration", m_GetDuration },
        { "IAMMultiMediaStream::Seek", m_Seek }, { "IAMMultiMediaStream::GetEndOfStreamEventHandle", m_GetEndOfStreamEventHandle },
        { "IAMMultiMediaStream::Initialize", m_Initialize }, { "IAMMultiMediaStream::GetFilterGraph", m_GetFilterGraph },
        { "IAMMultiMediaStream::GetFilter", m_GetFilter }, { "IAMMultiMediaStream::AddMediaStream", m_AddMediaStream },
        { "IAMMultiMediaStream::OpenFile", m_OpenFile }, { "IAMMultiMediaStream::OpenMoniker", m_OpenMoniker },
        { "IAMMultiMediaStream::Render", m_Render }, { 0, 0 } };
    static const win32hle_shim vd[] = {
        { "IDirectDrawMediaStream::QueryInterface", s_QueryInterface }, { "IDirectDrawMediaStream::AddRef", s_AddRef },
        { "IDirectDrawMediaStream::Release", s_Release }, { "IDirectDrawMediaStream::GetMultiMediaStream", s_GetMultiMediaStream },
        { "IDirectDrawMediaStream::GetInformation", s_GetInformation }, { "IDirectDrawMediaStream::SetSameFormat", s_SetSameFormat },
        { "IDirectDrawMediaStream::AllocateSample", s_notimpl3 }, { "IDirectDrawMediaStream::CreateSharedSample", s_notimpl4 },
        { "IDirectDrawMediaStream::SendEndOfStream", s_SendEndOfStream }, { "IDirectDrawMediaStream::GetFormat", v_GetFormat },
        { "IDirectDrawMediaStream::SetFormat", v_SetFormat }, { "IDirectDrawMediaStream::GetDirectDraw", v_GetDirectDraw },
        { "IDirectDrawMediaStream::SetDirectDraw", v_SetDirectDraw }, { "IDirectDrawMediaStream::CreateSample", v_CreateSample },
        { "IDirectDrawMediaStream::GetTimePerFrame", v_GetTimePerFrame }, { 0, 0 } };
    static const win32hle_shim au[] = {
        { "IAudioMediaStream::QueryInterface", s_QueryInterface }, { "IAudioMediaStream::AddRef", s_AddRef },
        { "IAudioMediaStream::Release", s_Release }, { "IAudioMediaStream::GetMultiMediaStream", s_GetMultiMediaStream },
        { "IAudioMediaStream::GetInformation", s_GetInformation }, { "IAudioMediaStream::SetSameFormat", s_SetSameFormat },
        { "IAudioMediaStream::AllocateSample", s_notimpl3 }, { "IAudioMediaStream::CreateSharedSample", s_notimpl4 },
        { "IAudioMediaStream::SendEndOfStream", s_SendEndOfStream }, { 0, 0 } };
    static const win32hle_shim sp[] = {
        { "IDirectDrawStreamSample::QueryInterface", hle_com_QueryInterface }, { "IDirectDrawStreamSample::AddRef", p_AddRef },
        { "IDirectDrawStreamSample::Release", p_Release }, { "IDirectDrawStreamSample::GetMediaStream", p_GetMediaStream },
        { "IDirectDrawStreamSample::GetSampleTimes", p_GetSampleTimes }, { "IDirectDrawStreamSample::SetSampleTimes", p_SetSampleTimes },
        { "IDirectDrawStreamSample::Update", p_Update }, { "IDirectDrawStreamSample::CompletionStatus", p_CompletionStatus },
        { "IDirectDrawStreamSample::GetSurface", p_GetSurface }, { "IDirectDrawStreamSample::SetRect", p_SetRect }, { 0, 0 } };
    g_vt_movie = hle_com_vtable(mv), g_vt_video = hle_com_vtable(vd);
    g_vt_audio = hle_com_vtable(au), g_vt_sample = hle_com_vtable(sp);
}

static uint32_t create(const uint8_t *iid, uint32_t *out) {
    (void)iid;
    vtables();
#ifdef HLE_WITH_FFMPEG
    av_log_set_level(AV_LOG_ERROR);                      /* not swscale's notes on every movie */
#endif
    movie_t *m = (movie_t *)hle_alloc(sizeof *m);
#ifdef HLE_WITH_FFMPEG
    m->sound = -1;
#endif
    m->self = hle_com_new(g_vt_movie, 12);
    MEM32(m->self + 8) = hle_va(m);
    *out = m->self;
    TRACE("CoCreateInstance(CLSID_AMMultiMediaStream)\n");
    return S_OK;
}
void hle_amstream_register_com(void) { hle_com_register_class(CLSID_AMMultiMediaStream, create); }
