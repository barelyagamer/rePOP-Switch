/**
 * reSOT - Switch audio output for the emulated APU: the xa2_* interface of
 * src/apu/apu_xaudio2.h on libnx's audout (48 kHz stereo 16-bit, the APU's
 * own format, so nothing is resampled).
 *
 * The APU hands over one monitor frame at a time (256 samples, 5.33 ms).
 * Four of them fill one audout buffer (21.3 ms). The APU's clock and the
 * console's drift apart; as on Android the queue is held near its target: a
 * backlog of XA2_QUEUE_MAX buffers drops the oldest audio, an empty queue is
 * primed with silence, so neither ends in a lasting click train.
 */
#include <switch.h>

#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "apu_xaudio2.h"

#define XA2_SAMPLE_RATE  48000
#define XA2_CHANNELS     2
#define XA2_BUF_SAMPLES  256
#define FRAMES_PER_BUF   4
#define BUF_SAMPLES      (XA2_BUF_SAMPLES * FRAMES_PER_BUF)
#define BUF_BYTES        (BUF_SAMPLES * XA2_CHANNELS * 2)
#define BUF_ALLOC        ((BUF_BYTES + 0xFFF) & ~0xFFF)
#define NUM_BUFS         12
#define XA2_QUEUE_PRIME  2
#define XA2_QUEUE_MAX    8

static AudioOutBuffer s_buf[NUM_BUFS];
static int s_in_flight[NUM_BUFS];
static int16_t *s_data[NUM_BUFS];
static int s_active, s_fill_index = -1, s_fill_samples;
static int s_frames_written, s_queued, s_dropped, s_starved;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

static void reclaim(void)
{
    AudioOutBuffer *released = NULL;
    u32 count = 0;
    while (R_SUCCEEDED(audoutGetReleasedAudioOutBuffer(&released, &count)) && count) {
        for (int i = 0; i < NUM_BUFS; i++)
            if (released == &s_buf[i]) s_in_flight[i] = 0;
        released = NULL;
        count = 0;
    }
}

static int in_flight(void)
{
    int n = 0;
    for (int i = 0; i < NUM_BUFS; i++) n += s_in_flight[i];
    return n;
}

static int free_buffer(void)
{
    for (int i = 0; i < NUM_BUFS; i++)
        if (!s_in_flight[i] && i != s_fill_index) return i;
    return -1;
}

static void append(int i, u64 bytes)
{
    s_buf[i].next = NULL;
    s_buf[i].buffer = s_data[i];
    s_buf[i].buffer_size = BUF_ALLOC;
    s_buf[i].data_size = bytes;
    s_buf[i].data_offset = 0;
    armDCacheFlush(s_data[i], BUF_ALLOC);
    if (R_SUCCEEDED(audoutAppendAudioOutBuffer(&s_buf[i]))) s_in_flight[i] = 1;
}

int xa2_init(void)
{
    if (s_active) return 1;
    Result rc = audoutInitialize();
    if (R_SUCCEEDED(rc)) rc = audoutStartAudioOut();
    if (R_FAILED(rc)) {
        fprintf(stderr, "[XA2] audout unavailable (0x%X); no sound\n", rc);
        return 0;
    }
    for (int i = 0; i < NUM_BUFS; i++) {
        s_data[i] = memalign(0x1000, BUF_ALLOC);
        if (!s_data[i]) return 0;
        memset(s_data[i], 0, BUF_ALLOC);
        s_in_flight[i] = 0;
    }
    s_active = 1;
    s_fill_index = -1;
    s_frames_written = s_queued = s_dropped = s_starved = 0;
    fprintf(stderr, "[XA2] audout initialized (%u Hz, %u channels; %d-sample buffers, at most %d queued)\n",
            audoutGetSampleRate(), audoutGetChannelCount(), BUF_SAMPLES, XA2_QUEUE_MAX);
    return 1;
}

void xa2_shutdown(void)
{
    if (!s_active) return;
    audoutStopAudioOut();
    audoutExit();
    for (int i = 0; i < NUM_BUFS; i++) { free(s_data[i]); s_data[i] = NULL; }
    s_active = 0;
    fprintf(stderr, "[XA2] Shut down (%d frames written)\n", s_frames_written);
}

int xa2_is_active(void) { return s_active; }

int xa2_submit_samples(const int16_t *samples, int num_samples)
{
    if (!s_active || !samples || num_samples <= 0) return 0;
    if (num_samples > XA2_BUF_SAMPLES) num_samples = XA2_BUF_SAMPLES;
    pthread_mutex_lock(&s_lock);
    reclaim();
    int queued = in_flight();
    s_queued = queued;
    if (queued == 0) {
        /* Ran dry: a little silence first, so the next buffers do not each
         * underrun in turn. */
        if (s_frames_written) s_starved++;
        for (int k = 0; k < XA2_QUEUE_PRIME; k++) {
            int i = free_buffer();
            if (i < 0) break;
            memset(s_data[i], 0, BUF_BYTES);
            append(i, BUF_BYTES);
        }
    }
    if (s_fill_index < 0) {
        s_fill_index = free_buffer();
        s_fill_samples = 0;
        if (s_fill_index < 0 || queued >= XA2_QUEUE_MAX) {
            /* Too far ahead of the output: drop this frame. */
            s_fill_index = -1;
            s_dropped++;
            pthread_mutex_unlock(&s_lock);
            return 1;
        }
    }
    memcpy(s_data[s_fill_index] + s_fill_samples * XA2_CHANNELS, samples,
           (size_t)num_samples * XA2_CHANNELS * 2);
    s_fill_samples += num_samples;
    if (s_fill_samples + XA2_BUF_SAMPLES > BUF_SAMPLES) {
        append(s_fill_index, (u64)s_fill_samples * XA2_CHANNELS * 2);
        s_fill_index = -1;
    }
    s_frames_written++;
    pthread_mutex_unlock(&s_lock);
    return 1;
}

int xa2_get_buffer_size(void) { return XA2_BUF_SAMPLES; }

void xa2_get_stats(int *queued, int *dropped, int *starved)
{
    if (queued) *queued = s_queued * FRAMES_PER_BUF;
    if (dropped) *dropped = s_dropped;
    if (starved) *starved = s_starved;
}
