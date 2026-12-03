/**
 * SDL3 Audio Output Backend (Windows, Linux, macOS, Android)
 *
 * The xa2_* contract of apu_xaudio2.h over an SDL3 audio stream bound to the
 * default playback device (SDL_OpenAudioDeviceStream): the APU frame thread
 * hands over one EP period (256 stereo frames) at a time, and the stream
 * queue paces it (mcpx_apu_pace_step reads xa2_queued_samples). SDL's device
 * thread pulls one device buffer per callback from the stream and pads a
 * short pull with silence, which is why the pacing marks keep at least one
 * device buffer queued.
 *
 * Headless runs (RECOMP_HEADLESS=1) use SDL's "dummy" driver unless
 * SDL_AUDIO_DRIVER is set in the environment: it drains the queue in real
 * time without a device, so pacing behaves as on a real device and nothing
 * reaches the speakers. SDL_AUDIO_DRIVER=wasapi (or pulseaudio, pipewire,
 * coreaudio, aaudio) with RECOMP_HEADLESS=1 is the way to hear a headless run.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apu_xaudio2.h"

#if defined(XBOXRECOMP_APU_SDL3)

#include <SDL3/SDL.h>

#define SDLA_SAMPLE_RATE   48000
#define SDLA_CHANNELS      2
#define SDLA_FRAME_BYTES   (SDLA_CHANNELS * (int)sizeof(int16_t))
/* Device buffer size and count: the same defaults and knobs as the XAudio2
 * backend's buffer size (512: 10.7 ms), one more buffer of headroom (5:
 * 53 ms queued at the high mark, which disc loads used to underrun). The
 * count is a pacing mark here, not a slot limit: the stream is unbounded. */
#define SDLA_BUF_SAMPLES_DEFAULT 512
#define SDLA_NUM_BUFS_DEFAULT    5   /* 53 ms at the high mark: loads stall the mixer */
#define SDLA_BUF_SAMPLES_MIN     128
#define SDLA_BUF_SAMPLES_MAX     4096
#define SDLA_NUM_BUFS_MIN        2
#define SDLA_NUM_BUFS_MAX        8

static SDL_AudioStream *g_stream;
static int       g_buf_samples = SDLA_BUF_SAMPLES_DEFAULT;
static int       g_num_bufs    = SDLA_NUM_BUFS_DEFAULT;
static int       g_initialized;
static int       g_audio_opened;    /* this backend brought SDL audio up */
static int       g_frames_written;  /* periods handed to the stream */
static unsigned  g_underruns;
static uint64_t  g_samples_queued;  /* samples handed to the stream, ever */
static int       g_dry;
static uint64_t  g_underrun_logged_ms;

static int env_int(const char *name, int def, int lo, int hi)
{
    const char *e = getenv(name);
    int v;
    if (!e || !*e) return def;
    v = atoi(e);
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return v;
}

int xa2_init(void)
{
    SDL_AudioSpec spec, dev_spec;
    const char *e, *driver;
    char frames[16];
    int dev_frames = 0;

    if (g_initialized) return 1;

    g_buf_samples = env_int("RECOMP_AUDIO_BUF_SAMPLES", SDLA_BUF_SAMPLES_DEFAULT,
                            SDLA_BUF_SAMPLES_MIN, SDLA_BUF_SAMPLES_MAX);
    g_num_bufs = env_int("RECOMP_AUDIO_BUF_COUNT", SDLA_NUM_BUFS_DEFAULT,
                         SDLA_NUM_BUFS_MIN, SDLA_NUM_BUFS_MAX);

    /* SDL installs SIGINT/SIGTERM handlers that only post SDL_EVENT_QUIT,
     * which nothing reads in a headless run; keep the default handlers so
     * Ctrl-C still ends the process. */
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");

    /* Headless: no speakers unless the environment names a driver (an
     * environment variable outranks a normal-priority hint). Must be set
     * before the audio subsystem starts. */
    e = getenv("RECOMP_HEADLESS");
    if (e && *e && *e != '0')
        SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");

    /* Device buffer size: a request, honoured by most drivers. */
    snprintf(frames, sizeof(frames), "%d", g_buf_samples);
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, frames);

    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            fprintf(stderr, "[SDL3] audio init failed: %s\n", SDL_GetError());
            return 0;
        }
        g_audio_opened = 1;
    }

    /* The mixer's 48 kHz s16 stereo is the stream's input format; SDL
     * converts to whatever the device runs at. */
    SDL_zero(spec);
    spec.freq     = SDLA_SAMPLE_RATE;
    spec.format   = SDL_AUDIO_S16;
    spec.channels = SDLA_CHANNELS;
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
                                         &spec, NULL, NULL);
    if (!g_stream) {
        fprintf(stderr, "[SDL3] SDL_OpenAudioDeviceStream failed: %s\n", SDL_GetError());
        if (g_audio_opened) { SDL_QuitSubSystem(SDL_INIT_AUDIO); g_audio_opened = 0; }
        return 0;
    }

    SDL_zero(dev_spec);
    if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(g_stream),
                                 &dev_spec, &dev_frames)
        && dev_frames > 0 && dev_frames != g_buf_samples) {
        /* Device frames are at the device rate; the marks count stream
         * (48 kHz) samples. */
        int at48 = dev_spec.freq > 0
                 ? (int)((int64_t)dev_frames * SDLA_SAMPLE_RATE / dev_spec.freq)
                 : dev_frames;
        fprintf(stderr, "[SDL3] device buffer is %d frames at %d Hz (asked %d at 48000)\n",
                dev_frames, dev_spec.freq, g_buf_samples);
        if (at48 > g_buf_samples) {
            /* The queue marks and the pacer's stall window assume buffers
             * no larger than the env limit. A driver that grants more is
             * still fed, against marks sized for the limit, and may
             * underrun. A smaller grant keeps the asked size: deeper marks
             * only add latency. */
            g_buf_samples = at48 > SDLA_BUF_SAMPLES_MAX ? SDLA_BUF_SAMPLES_MAX : at48;
        }
    }

    g_frames_written = 0;
    g_samples_queued = 0;
    g_dry = 0;
    g_initialized = 1;
    if (!SDL_ResumeAudioStreamDevice(g_stream))
        fprintf(stderr, "[SDL3] resume failed: %s\n", SDL_GetError());

    driver = SDL_GetCurrentAudioDriver();
    fprintf(stderr, "[SDL3] audio initialized: driver %s (%d Hz stereo 16-bit, %d x %d-sample buffers, %.1f ms queued max)%s\n",
            driver ? driver : "?", SDLA_SAMPLE_RATE, g_num_bufs, g_buf_samples,
            1000.0 * g_num_bufs * g_buf_samples / SDLA_SAMPLE_RATE,
            driver && !strcmp(driver, "dummy") ? " [silent: no device output]" : "");
    return 1;
}

void xa2_shutdown(void)
{
    if (g_stream) {
        SDL_PauseAudioStreamDevice(g_stream);
        SDL_ClearAudioStream(g_stream);
        SDL_DestroyAudioStream(g_stream);   /* closes the device too */
        g_stream = NULL;
    }
    if (g_audio_opened) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        g_audio_opened = 0;
    }
    if (g_initialized)
        fprintf(stderr, "[SDL3] shut down (%d periods written, %u underruns)\n",
                g_frames_written, g_underruns);
    g_initialized = 0;
}

int xa2_is_active(void)
{
    return g_initialized;
}

/* Hand one EP period to the stream. SDL copies the samples, so the caller's
 * buffer is free on return. Nothing is ever refused by depth: the stream is
 * unbounded and pacing by queue depth holds it at the marks. */
int xa2_submit_samples(const int16_t *samples, int num_samples)
{
    if (!g_initialized || !g_stream || num_samples <= 0) return 0;
    if (!SDL_PutAudioStreamData(g_stream, samples, num_samples * SDLA_FRAME_BYTES)) {
        fprintf(stderr, "[SDL3] SDL_PutAudioStreamData failed: %s\n", SDL_GetError());
        return 0;
    }
    g_frames_written++;
    g_samples_queued += (uint64_t)num_samples;
    return 1;
}

int xa2_get_buffer_size(void)
{
    return g_buf_samples;
}

int xa2_get_buffer_count(void)
{
    return g_num_bufs;
}

/* Samples in the stream not yet pulled by the device thread. The device
 * holds up to one more buffer in flight, which this does not count, the
 * same way XAudio2's BuffersQueued does not count the one playing. Also the
 * underrun detector: an empty stream after audio has started means the
 * device's last pull was short and padded with silence; counted once per
 * dry spell and reported at most once a second. A drain announced by
 * xa2_expect_drain (the frame thread pausing) is not one. */
int xa2_queued_samples(void)
{
    int bytes;

    if (!g_initialized || !g_stream) return 0;
    bytes = SDL_GetAudioStreamQueued(g_stream);
    if (bytes < 0) bytes = 0;
    if (bytes == 0 && g_frames_written > 0) {
        if (!g_dry) {
            uint64_t now = SDL_GetTicks();
            g_dry = 1;
            g_underruns++;
            if (now - g_underrun_logged_ms >= 1000) {
                g_underrun_logged_ms = now;
                fprintf(stderr, "[SDL3] underrun x%u\n", g_underruns);
            }
        }
    } else {
        g_dry = 0;
    }
    return bytes / SDLA_FRAME_BYTES;
}

void xa2_expect_drain(void)
{
    g_dry = 1;
}

unsigned xa2_underruns(void)
{
    return g_underruns;
}

/* What the device thread has pulled off the stream; it pulls one device
 * buffer per callback, so this leads the speaker by up to one buffer. */
uint64_t xa2_samples_played(void)
{
    int bytes;
    uint64_t queued;

    if (!g_initialized || !g_stream) return 0;
    bytes = SDL_GetAudioStreamQueued(g_stream);
    queued = bytes > 0 ? (uint64_t)(bytes / SDLA_FRAME_BYTES) : 0;
    return g_samples_queued > queued ? g_samples_queued - queued : 0;
}

#else

typedef int apu_sdl3_unused;

#endif /* XBOXRECOMP_APU_SDL3 */
