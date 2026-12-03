/* Video playback through the PS4 system player (libSceAvPlayer) with
 * audio sent to libSceAudioOut. Struct layouts follow the shadPS4 project's
 * reverse-engineered definitions. */
#include "platform.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"
#include <orbis/AudioOut.h>
#include <orbis/Sysmodule.h>
#include <orbis/libkernel.h>

/* ------------------------------------------------------------ AvPlayer ABI */
typedef void *AvHandle;

typedef struct {
    void *object_ptr;
    void *(*allocate)(void *p, uint32_t align, uint32_t size);
    void (*deallocate)(void *p, void *mem);
    void *(*allocate_texture)(void *p, uint32_t align, uint32_t size);
    void (*deallocate_texture)(void *p, void *mem);
} AvMemAllocator;

typedef struct {
    void *object_ptr;
    int32_t (*open)(void *p, const char *name);
    int32_t (*close)(void *p);
    int32_t (*read_offset)(void *p, uint8_t *buf, uint64_t pos, uint32_t len);
    uint64_t (*size)(void *p);
} AvFileReplacement;

typedef struct {
    void *object_ptr;
    void (*event_callback)(void *p, int32_t event, int32_t src_id, void *data);
} AvEventReplacement;

typedef struct {
    AvMemAllocator memory_replacement;
    AvFileReplacement file_replacement;
    AvEventReplacement event_replacement;
    int32_t debug_level;
    uint32_t base_priority;
    int32_t num_output_video_framebuffers;
    bool auto_start;
    uint8_t reserved[3];
    const char *default_language;
} AvInitData;

typedef struct {
    uint16_t channel_count;
    uint8_t reserved1[2];
    uint32_t sample_rate;
    uint32_t size;
    char language_code[4];
} AvAudio;

typedef struct {
    uint8_t *p_data;
    uint8_t reserved[4];
    uint64_t timestamp;
    union {
        uint8_t reserved[16];
        AvAudio audio;
    } details;
} AvFrameInfo;

typedef struct {
    uint32_t width;
    uint32_t height;
    float aspect_ratio;
    uint8_t language_code[4];
    uint32_t framerate;
    uint32_t crop_left_offset;
    uint32_t crop_right_offset;
    uint32_t crop_top_offset;
    uint32_t crop_bottom_offset;
    uint32_t pitch;
    uint8_t luma_bit_depth;
    uint8_t chroma_bit_depth;
    bool video_full_range_flag;
    uint8_t reserved1[37];
} AvVideoEx;

typedef struct {
    void *p_data;
    uint8_t reserved[4];
    uint64_t timestamp;
    union {
        AvVideoEx video;
        uint8_t reserved1[80];
    } details;
} AvFrameInfoEx;

_Static_assert(sizeof(AvVideoEx) == 80, "AvVideoEx size");
_Static_assert(sizeof(AvFrameInfoEx) == 104, "AvFrameInfoEx size");
_Static_assert(sizeof(AvFrameInfo) == 40, "AvFrameInfo size");

AvHandle sceAvPlayerInit(AvInitData *data);
int32_t sceAvPlayerAddSource(AvHandle h, const char *path);
int32_t sceAvPlayerClose(AvHandle h);
int32_t sceAvPlayerStop(AvHandle h);
bool sceAvPlayerIsActive(AvHandle h);
bool sceAvPlayerGetAudioData(AvHandle h, AvFrameInfo *info);
bool sceAvPlayerGetVideoDataEx(AvHandle h, AvFrameInfoEx *info);
int32_t sceAvPlayerStreamCount(AvHandle h);

enum { EV_STOP = 1, EV_READY = 2, EV_PLAY = 3, EV_PAUSE = 4, EV_BUFFERING = 5, EV_WARNING = 0x20,
       EV_ENCRYPTION = 0x30, EV_DRM_ERROR = 0x40 };

/* ------------------------------------------------------------ state */
static int g_user;
static AvHandle g_av;
static volatile int g_state = PLAYER_IDLE;
static volatile int g_last_event;
static volatile int g_warning;
static volatile int g_ever_played;
static uint64_t g_open_ms;
static int g_audio_port = -1;
static pthread_t g_audio_thr;
static volatile int g_audio_run;
static pthread_mutex_t g_av_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_debug[256];
static int g_add_rc;

/* ------------------------------------------------------------ memory for the player */
typedef struct { void *addr; off_t off; size_t size; } DmemBlock;
#define MAX_DMEM 128
static DmemBlock g_dmem[MAX_DMEM];
static pthread_mutex_t g_dmem_lock = PTHREAD_MUTEX_INITIALIZER;

static void *av_alloc(void *p, uint32_t align, uint32_t size) {
    (void)p;
    if (align < 16) align = 16;
    size_t sz = ((size_t)size + align - 1) / align * align;
    return aligned_alloc(align, sz ? sz : align);
}

static void av_free(void *p, void *mem) { (void)p; free(mem); }

/* Decoded frames live in direct memory the decoder and the CPU can both see. */
static void *av_alloc_tex(void *p, uint32_t align, uint32_t size) {
    (void)p;
    size_t a = align < 0x10000 ? 0x10000 : align;
    size_t sz = ((size_t)size + 0xFFFF) & ~(size_t)0xFFFF;
    off_t off = 0;
    if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), sz, a, ORBIS_KERNEL_WB_ONION, &off) < 0)
        return NULL;
    void *addr = NULL;
    if (sceKernelMapDirectMemory(&addr, sz, 0x33, 0, off, a) < 0) {
        sceKernelReleaseDirectMemory(off, sz);
        return NULL;
    }
    pthread_mutex_lock(&g_dmem_lock);
    for (int i = 0; i < MAX_DMEM; i++) {
        if (!g_dmem[i].addr) {
            g_dmem[i].addr = addr;
            g_dmem[i].off = off;
            g_dmem[i].size = sz;
            break;
        }
    }
    pthread_mutex_unlock(&g_dmem_lock);
    return addr;
}

static void av_free_tex(void *p, void *mem) {
    (void)p;
    if (!mem) return;
    pthread_mutex_lock(&g_dmem_lock);
    for (int i = 0; i < MAX_DMEM; i++) {
        if (g_dmem[i].addr == mem) {
            sceKernelMunmap(g_dmem[i].addr, g_dmem[i].size);
            sceKernelReleaseDirectMemory(g_dmem[i].off, g_dmem[i].size);
            g_dmem[i].addr = NULL;
            break;
        }
    }
    pthread_mutex_unlock(&g_dmem_lock);
}

static void av_event(void *p, int32_t ev, int32_t src, void *data) {
    (void)p; (void)src; (void)data;
    g_last_event = ev;
    switch (ev) {
    case EV_READY: if (g_state == PLAYER_CONNECTING) g_state = PLAYER_BUFFERING; break;
    case EV_PLAY: g_state = PLAYER_PLAYING; g_ever_played = 1; break;
    case EV_BUFFERING: g_state = PLAYER_BUFFERING; break;
    case EV_STOP: g_state = g_ever_played ? PLAYER_ENDED : PLAYER_ERROR; break;
    case EV_WARNING: g_warning++; break;
    case EV_ENCRYPTION:
    case EV_DRM_ERROR: g_state = PLAYER_ERROR; break;
    default: break;
    }
}

/* ------------------------------------------------------------ audio */
#define AUDIO_GRAIN 1024           /* samples per AudioOut call */
#define RING_FRAMES (48000 * 2)    /* 2 seconds of stereo */

static int16_t g_ring[RING_FRAMES * 2];
static int g_ring_r, g_ring_w, g_ring_n;
static double g_rs_pos;            /* resampler position */
static int16_t g_rs_prev[2];

static void ring_push(int16_t l, int16_t r) {
    if (g_ring_n >= RING_FRAMES) { /* overflow: drop oldest */
        g_ring_r = (g_ring_r + 1) % RING_FRAMES;
        g_ring_n--;
    }
    g_ring[g_ring_w * 2] = l;
    g_ring[g_ring_w * 2 + 1] = r;
    g_ring_w = (g_ring_w + 1) % RING_FRAMES;
    g_ring_n++;
}

static inline int16_t sat16(int v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

static void push_audio(const AvFrameInfo *fi) {
    int ch = fi->details.audio.channel_count;
    int rate = (int)fi->details.audio.sample_rate;
    if (ch <= 0 || !fi->p_data) return;
    int frames = (int)(fi->details.audio.size / (uint32_t)(2 * ch));
    const int16_t *s = (const int16_t *)fi->p_data;
    if (rate <= 0) rate = 48000;
    double step = (double)rate / 48000.0;
    for (int i = 0; i < frames; i++) {
        const int16_t *f = s + i * ch;
        int l, r;
        if (ch == 1) { l = r = f[0]; }
        else if (ch == 2) { l = f[0]; r = f[1]; }
        else { /* 5.1 / 7.1 down-mix: FL FR C LFE SL SR ... */
            int c = ch > 2 ? f[2] : 0;
            int sl = ch > 4 ? f[4] : 0, sr = ch > 5 ? f[5] : 0;
            l = (f[0] * 10 + c * 7 + sl * 7) / 20;
            r = (f[1] * 10 + c * 7 + sr * 7) / 20;
        }
        if (rate == 48000) {
            ring_push(sat16(l), sat16(r));
        } else {
            /* linear resample to 48 kHz */
            while (g_rs_pos <= 1.0) {
                double t = g_rs_pos;
                ring_push(sat16((int)(g_rs_prev[0] + (l - g_rs_prev[0]) * t)),
                          sat16((int)(g_rs_prev[1] + (r - g_rs_prev[1]) * t)));
                g_rs_pos += step;
            }
            g_rs_pos -= 1.0;
            g_rs_prev[0] = sat16(l);
            g_rs_prev[1] = sat16(r);
        }
    }
}

static void *audio_main(void *arg) {
    (void)arg;
    static int16_t out[AUDIO_GRAIN * 2];
    while (g_audio_run) {
        int got = 0;
        pthread_mutex_lock(&g_av_lock);
        if (g_av) {
            AvFrameInfo fi;
            memset(&fi, 0, sizeof(fi));
            if (sceAvPlayerGetAudioData(g_av, &fi)) { push_audio(&fi); got = 1; }
        }
        pthread_mutex_unlock(&g_av_lock);

        if (g_ring_n >= AUDIO_GRAIN && g_audio_port >= 0) {
            for (int i = 0; i < AUDIO_GRAIN; i++) {
                out[i * 2] = g_ring[g_ring_r * 2];
                out[i * 2 + 1] = g_ring[g_ring_r * 2 + 1];
                g_ring_r = (g_ring_r + 1) % RING_FRAMES;
            }
            g_ring_n -= AUDIO_GRAIN;
            sceAudioOutOutput(g_audio_port, out); /* blocks for ~21 ms, which paces this loop */
        } else if (!got) {
            sceKernelUsleep(2000);
        }
    }
    return NULL;
}

/* ------------------------------------------------------------ API */
int ps4_player_init(int user) {
    g_user = user;
    sceSysmoduleLoadModule(ORBIS_SYSMODULE_AV_PLAYER);
    sceAudioOutInit();
    g_audio_port = sceAudioOutOpen(user, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, AUDIO_GRAIN, 48000,
                                   ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    return g_audio_port >= 0;
}

int player_open(const char *url) {
    player_close();
    g_state = PLAYER_CONNECTING;
    g_ever_played = 0;
    g_warning = 0;
    g_last_event = 0;
    g_open_ms = plat_now_ms();

    AvInitData init;
    memset(&init, 0, sizeof(init));
    init.memory_replacement.allocate = av_alloc;
    init.memory_replacement.deallocate = av_free;
    init.memory_replacement.allocate_texture = av_alloc_tex;
    init.memory_replacement.deallocate_texture = av_free_tex;
    init.event_replacement.event_callback = av_event;
    init.debug_level = 0;
    init.base_priority = 700;
    init.num_output_video_framebuffers = 2;
    init.auto_start = true;
    init.default_language = "eng";

    AvHandle h = sceAvPlayerInit(&init);
    if (!h) {
        g_state = PLAYER_ERROR;
        snprintf(g_debug, sizeof(g_debug), "sceAvPlayerInit failed");
        return 0;
    }
    g_add_rc = sceAvPlayerAddSource(h, url);
    if (g_add_rc < 0) {
        sceAvPlayerClose(h);
        g_state = PLAYER_ERROR;
        snprintf(g_debug, sizeof(g_debug), "AddSource error 0x%08X", (unsigned)g_add_rc);
        return 0;
    }
    pthread_mutex_lock(&g_av_lock);
    g_av = h;
    g_ring_r = g_ring_w = g_ring_n = 0;
    g_rs_pos = 0;
    g_rs_prev[0] = g_rs_prev[1] = 0;
    pthread_mutex_unlock(&g_av_lock);

    g_audio_run = 1;
    thread_start(&g_audio_thr, audio_main, NULL, 512 * 1024);
    return 1;
}

void player_close(void) {
    if (g_audio_run) {
        g_audio_run = 0;
        pthread_join(g_audio_thr, NULL);
    }
    pthread_mutex_lock(&g_av_lock);
    AvHandle h = g_av;
    g_av = NULL;
    pthread_mutex_unlock(&g_av_lock);
    if (h) {
        sceAvPlayerStop(h);
        sceAvPlayerClose(h);
    }
    g_state = PLAYER_IDLE;
}

int player_state(void) {
    if (!g_av) return g_state;
    if (g_state == PLAYER_PLAYING && !sceAvPlayerIsActive(g_av)) g_state = PLAYER_ENDED;
    return g_state;
}

int player_get_frame(VideoFrame *f) {
    if (!g_av) return 0;
    AvFrameInfoEx fi;
    memset(&fi, 0, sizeof(fi));
    if (!sceAvPlayerGetVideoDataEx(g_av, &fi) || !fi.p_data) return 0;
    if (g_state != PLAYER_PLAYING) { g_state = PLAYER_PLAYING; g_ever_played = 1; }
    memset(f, 0, sizeof(*f));
    f->data = (const uint8_t *)fi.p_data;
    f->width = (int)fi.details.video.width;
    f->height = (int)fi.details.video.height;
    f->pitch = (int)fi.details.video.pitch;
    f->crop_left = (int)fi.details.video.crop_left_offset;
    f->crop_right = (int)fi.details.video.crop_right_offset;
    f->crop_top = (int)fi.details.video.crop_top_offset;
    f->crop_bottom = (int)fi.details.video.crop_bottom_offset;
    f->aspect = fi.details.video.aspect_ratio;
    f->full_range = fi.details.video.video_full_range_flag;
    /* sanity: ignore crop values that make no sense */
    if (f->crop_left + f->crop_right >= f->width || f->crop_top + f->crop_bottom >= f->height)
        f->crop_left = f->crop_right = f->crop_top = f->crop_bottom = 0;
    if (f->pitch < f->width) f->pitch = 0;
    if (!(f->aspect > 0.3f && f->aspect < 4.0f)) f->aspect = 0;
    return 1;
}

const char *player_debug(void) {
    static char buf[256];
    snprintf(buf, sizeof(buf), "state %d, last event 0x%X, warnings %d, add 0x%08X, open %llus ago %s",
             g_state, g_last_event, g_warning, (unsigned)g_add_rc,
             (unsigned long long)((plat_now_ms() - g_open_ms) / 1000), g_debug);
    return buf;
}
