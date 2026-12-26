/*
 * svc_audio.c
 *
 * ChronoLink V4 OS -- adhan playback service (v1).
 *
 * One task, one owned event queue, one asset. Sequence per playback
 * (docs/audio-adhan-design.md sections 3.2 / 4.1; THIS ORDER IS LOAD-BEARING):
 *
 *   1. svc_config_get()  -> adhan_mode read LIVE, adhan_volume sampled once
 *   2. fopen(asset)      -> class 1 failure: log + skip, NO event
 *   3. decode buffers    -> resident, allocated on the first adhan
 *   4. dec_open()        -> failure: ERROR(DECODE,0); nothing else acquired
 *   5. audio_output_start() -> amplifier enable then I2S (the driver owns the
 *                            MAX98357A order); false = amplifier enable or I2S
 *                            init failed -> ERROR(HAL_INIT,0), NO stop
 *                            (class 3a'/3a; the driver unwound the amplifier)
 *   6b. audio_set_volume() -> once per playback; false means this board has
 *                            no volume path (a DEBUG note, not a failure)
 *   7. first frame       -> class 2a/2a'' failure: ERROR(DECODE,0), stop
 *   8. EVENT_AUDIO_STARTED, immediately before the first PCM write
 *   9. find-sync -> decode -> downmix -> audio_play_pcm()
 *                            (the HAL scales the mono buffer in place inside
 *                             play(); there is no separate apply call)
 *  10. silence flush -> audio_output_stop() -> dec_close() -> fclose()
 *  11. EVENT_AUDIO_COMPLETED on a normal end
 *
 * TWO resources are acquired by this file, and each is released if and only if
 * it was acquired:
 *
 *   decoder   MP3InitDecoder()      -> MP3FreeDecoder()    step 4
 *   output    audio_output_start()  -> audio_output_stop() step 5
 *
 * The amplifier (MAX98357A SD_MODE, GPIO2 on the final PCB, through R27 56K 1%
 * into R15 10 kR to GND on the amp side of R27, R21 DNP) is part of that
 * output pair and is NOT sequenced here. Its order lives in the HAL
 * (HAL_Audio_OutputStart() / HAL_Audio_OutputStop()): SD_MODE goes high and
 * settles for tON (7-7.5 ms, datasheet EC table) before the first sample, so
 * the adhan's attack is not truncated, and goes low while SDIN is zero and
 * before the clocks stop. Those two also unwind the amplifier themselves when
 * I2S cannot come up, and on the ES3C40P rig the pair is the ES8311 backend's:
 * I2S + MCLK up, the codec's chip-id probe (0xFD/0xFE), its register table,
 * the DAC unmute, the FM8002E gate driven LOW (ACTIVE LOW) and the T_D wait
 * (>= 100 ms) -- a failed bring-up (or a codec that does not answer) fails the
 * start with nothing left running. The backend is chosen per board by the
 * board header's PDL_AUDIO_BACKEND_* (pdl_pins_v4.h: MAX98357A;
 * pdl_pins_es3c40p.h: ES8311), hal_audio_get_ops() hands out that backend's
 * const table (hal_audio_es8311.c), and that is why this file needs no board
 * #if.
 * Left on, an amplifier burns 340-400 uA standby instead of 0.6 uA.
 *
 * Deinit on a failed start is explicitly forbidden (section 4.5) -- that is
 * the bug this file exists to not have. A failed start is the one path that
 * skips the stop, and it still releases everything it acquired: the decoder.
 * Freeing a decoder that was never opened, or leaving the amplifier enabled
 * after a failed init, is the same mistake one layer down.
 *
 * Services reach audio through the HIL adapter (components/hil/audio_api.c),
 * not the HAL directly, per docs/Architecture.md section 2 rule 2 and
 * docs/hil.md "Usage rules" 1. "I2S ownership" below therefore means
 * ownership of the init/deinit lifecycle, whichever adapter carries the call.
 *
 * Decoder: chmorgan/esp-libhelix-mp3 (RealNetworks Helix, fixed-point). There
 * is no floating point in the playback path -- Xtensa has no SIMD, and float
 * is slower than integer even on the S3's single-precision FPU. Every
 * libhelix symbol in this file lives inside dec_open() / dec_frame() /
 * dec_close(); nothing else knows the decoder exists.
 */
#include "svc_audio.h"

#include "audio_api.h"   /* HIL: audio_output_start / audio_output_stop / audio_set_volume / audio_play_pcm */
#include "svc_config.h"  /* svc_config_get, svc_config_adhan_mode_t          */
#include "event_bus.h"   /* EVENT_AUDIO_*, payload structs                   */
#include "time_events.h" /* prayer_time_event_t, PRAYER_KIND_ADHAN           */

#include "mp3dec.h"      /* libhelix-mp3: HMP3Decoder, MP3FrameInfo, ERR_*   */

#include "esp_log.h"
#include "esp_system.h"  /* esp_get_free_heap_size                           */
#include "esp_timer.h"   /* esp_timer_get_time, per-frame decode timing      */

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "svc_audio";

/* The one asset. Per-prayer files are v2 (design section 1.2). */
#define AUDIO_ASSET_PATH "/storage/adhan.mp3"

/* One queued bench trigger (svc_audio_play_asset): the path the caller named,
   copied so the request outlives the caller's stack frame. One slot -- a
   second request while one is pending is refused by the API, not queued (v1
   has no pre-emption, design section 1.2). */
typedef struct {
    char path[SVC_AUDIO_PATH_MAX];
} audio_manual_req_t;

/* Idle wait of the audio task, in ms. Bounded so a bench trigger posted while
   the event queue is empty is picked up within 100 ms: the task blocks on
   s_queue and on nothing else (see audio_task), so the manual queue needs a
   wake path, and a 100 ms poll is the cheapest one that keeps s_queue's
   contract with event_bus_subscribe untouched. */
#define AUDIO_IDLE_POLL_MS 100

/* Owned subscriber queue. Length 4 is enough for the worst case: one event
   being handled plus a handful that arrive during a 3-minute adhan, all of
   which are dropped as stale afterwards. */
#define AUDIO_QUEUE_LEN 4

/* Task stack. NOTHING large lives on this stack: libhelix's decoder state is
   heap (inside MP3InitDecoder) and the PCM / mono / compressed buffers are in
   the resident decode context. No decoder API here puts a scratch structure
   on the caller's stack. 6 KB is the starting point -- the "stack high-water"
   line logged after each playback decides the final value (design section 7).
   Do not tune it on a guess. */
#define AUDIO_TASK_STACK 6144

/* Above the 1 Hz services (tskIDLE_PRIORITY + 2): playback must refill the
   I2S DMA promptly when audio_play_pcm() returns. It only runs while an
   adhan is playing and blocks inside the I2S write otherwise, so it cannot
   starve the scheduler. */
#define AUDIO_TASK_PRIO (tskIDLE_PRIORITY + 3)
#define AUDIO_TASK_CORE 0

/* Compressed-data buffer, held in the decode context (heap) and refilled by
   memmove + fread -- never by reallocation, so the audio task never asks the
   allocator for anything while it is playing. */
#define AUDIO_READ_CHUNK 8192

/* Bytes that must be queued before MP3Decode() may run, while the file has
   not ended. MAINBUF_SIZE (mp3dec.h, 1940) is libhelix's own
   "largest possible main_data section" bound: up to 511 bytes of bit
   reservoir (9-bit main_data_begin) plus the largest Layer III frame
   (1428 slots), rounded up to 1940 for 4-byte alignment. With that much
   available the decoder can always resolve the reservoir reference it is
   about to unpack. Near EOF the rule is relaxed -- the loop tries with
   whatever is left, because a final frame can still be complete. */
#define AUDIO_MIN_DECODE_BYTES MAINBUF_SIZE

/* Interleaved 16-bit output for one MPEG1 Layer III frame:
   2 granules x 576 samples x 2 channels = 2304 shorts = 4608 bytes.
   MPEG2 / MPEG2.5 frames use one granule and report half of that. */
#define AUDIO_PCM_MAX_SHORTS (MAX_NSAMP * MAX_NGRAN * MAX_NCHAN)

/* Stereo is downmixed into this many mono samples (1152 for MPEG1). */
#define AUDIO_MONO_MAX_SHORTS (AUDIO_PCM_MAX_SHORTS / MAX_NCHAN)

/* Bounded recovery (MANDATORY, design section 3.3). libhelix can report
   "zero output samples" indefinitely on damaged input, and a false sync word
   inside ID3 data would otherwise spin the audio task forever. Two hard
   limits, either of which aborts as class 2c:
     - consecutive decode attempts that consume nothing (a stall), and
     - bytes scanned without producing a frame.
   Reaching either bound is a decode failure, never "end of stream".
   The attempt test is `stall > AUDIO_RESYNC_ATTEMPTS`: up to 8 consecutive
   non-productive decodes are tolerated, the 9th aborts. The byte test is
   `scanned > AUDIO_RESYNC_BYTES`: 64 KB may be scanned, the byte that takes it
   past 64 KB aborts. Either way the loop terminates -- that is the property
   that matters, and it is what stops libhelix's zero-sample loop. */
#define AUDIO_RESYNC_ATTEMPTS 8
#define AUDIO_RESYNC_BYTES    65536

/* Silence flush before audio_output_stop() (design AMEND-2). Two full HAL DMA
   chunks of digital zeros; HAL_AUDIO_CHUNK_SAMPLES in
   chronolink_hal/src/hal_audio_i2s.c is 1024 samples, so
   2 x 1024 satisfies "at least two full chunks" without this service having
   to include a HAL header (layering). The MAX98357A datasheet recommends
   ramping SDIN to zero before power-down; this is the v1 click/pop
   mitigation. */
#define AUDIO_SILENCE_CHUNK  1024
#define AUDIO_SILENCE_CHUNKS 2

/* Software volume lives in the HAL (design AMEND-1, applied 2026-12-22): the
   ceiling is derived per board from the fitted amplifier gain, and the scaling
   itself is done in place inside the backend's play() (MAX98357A:
   HAL_Audio_ApplyVolume(), called from HAL_Audio_Play() before the I2S
   write). This service therefore holds no Q15 constant and scales no sample
   itself -- see AUDIO_VOLUME_MAX_Q15 in
   chronolink_hal/src/hal_audio_max98357a.c for the per-board values (Q15 19074
   at the 12 dB strap, 13503 at 15 dB) and docs/audio-adhan-design.md section
   3.1 for the derivation. Volume 100 is still NOT digital full scale.
   The old HIL verb audio_apply_volume() was deleted on 2026-12-24: there is no
   apply step in the contract any more. */

_Static_assert(AUDIO_READ_CHUNK > AUDIO_MIN_DECODE_BYTES,
               "read chunk must hold one full decode window plus a refill");
_Static_assert(sizeof(int16_t) == sizeof(short),
               "MP3Decode() writes shorts and audio_play_pcm() takes int16_t");
_Static_assert(AUDIO_PCM_MAX_SHORTS == 2304,
               "MPEG1 Layer III frame is 1152 samples x 2 channels");
_Static_assert(AUDIO_SILENCE_CHUNK * AUDIO_SILENCE_CHUNKS <= AUDIO_PCM_MAX_SHORTS,
               "silence flush reuses the PCM buffer");
_Static_assert(AUDIO_READ_CHUNK <= 32768,
               "MP3Decode()/MP3FindSyncWord() take an int byte count");

/* Everything one playback needs that is worth keeping between playbacks,
   allocated ONCE on the first adhan and kept resident (released only by a
   reboot). Buffers only: the decoder object is per-playback heap, so a
   damaged stream can never leave a stale bit reservoir behind for the next
   adhan. ~15 KB, of which 8 KB is the compressed-data buffer. A malloc/free
   pair per adhan would fragment the heap for no benefit, and the free-heap
   target in design section 7 already budgets for it. */
typedef struct {
    int16_t pcm[AUDIO_PCM_MAX_SHORTS];   /* 4608 B interleaved         */
    int16_t mono[AUDIO_MONO_MAX_SHORTS]; /* 2304 B, 1152 mono samples  */
    uint8_t in[AUDIO_READ_CHUNK];        /* 8 KB compressed            */
} audio_decode_ctx_t;

static const char *const kPrayerNames[SVC_CONFIG_PRAYER_COUNT] = {
    "Fajr", "Dhuhr", "Asr", "Maghrib", "Isha"
};

static QueueHandle_t      s_queue   = NULL;  /* owned by this service      */
/* Bench triggers posted by svc_audio_play_asset(), length 1. A SEPARATE queue
   from s_queue on purpose: s_queue carries event_t items the kernel's
   event_bus_subscribe() fan-out writes, and this one carries a path the event
   bus never sees. The audio task drains it between events (AUDIO_IDLE_POLL_MS
   below). */
static QueueHandle_t      s_manual_queue = NULL;
static TaskHandle_t       s_task    = NULL;
static bool               s_started = false;
/* True while the audio task is inside a playback; read by
   svc_audio_play_asset() to refuse a second trigger instead of disturbing the
   one in flight. Written ONLY by play_asset() on the audio task. */
static volatile bool      s_playing = false;
static audio_decode_ctx_t *s_ctx    = NULL;  /* touched only by audio_task */

/* SVC_AUDIO_PRAYER_MANUAL (0xFF) is the bench trigger's id: no prayer asked
   for that playback, and printing "?" for it would read like an upstream bug
   in the log lines that name the prayer. */
static const char *prayer_name(uint8_t id)
{
    if (id == (uint8_t)SVC_AUDIO_PRAYER_MANUAL) {
        return "Manual";
    }
    return (id < SVC_CONFIG_PRAYER_COUNT) ? kPrayerNames[id] : "?";
}

/* --------------------------------------------------------------------------
 * Event publishing
 * ----------------------------------------------------------------------- */

/* 98 / 99: identical 16-byte payload. Telemetry only -- the void publish
   wrapper is correct here, a dropped lifecycle event needs no retry. */
static void publish_play_event(event_type_t type, uint8_t prayer_id,
                               uint8_t mode, int64_t scheduled_epoch)
{
    audio_play_payload_t payload;
    event_t evt;

    memset(&payload, 0, sizeof(payload));
    payload.prayer_id       = prayer_id;
    payload.mode            = mode;
    payload.scheduled_epoch = scheduled_epoch;

    event_init_payload(&evt, type, &payload, sizeof(payload));
    event_bus_publish(&evt);
}

/* 100. `partial` is 1 if and only if at least one PCM buffer had been written
   before the failure (design section 4, "partial semantics"). */
static void publish_error(uint8_t prayer_id, uint8_t stage, uint8_t partial,
                          int32_t err)
{
    audio_error_payload_t payload;
    event_t evt;

    memset(&payload, 0, sizeof(payload));
    payload.prayer_id = prayer_id;
    payload.stage     = stage;
    payload.partial   = partial;
    payload.err       = err;

    event_init_payload(&evt, EVENT_AUDIO_ERROR, &payload, sizeof(payload));
    event_bus_publish(&evt);
}

/* --------------------------------------------------------------------------
 * Sample processing
 * ----------------------------------------------------------------------- */

/* Volume is not computed or applied here. The Q15 multiplier and the multiply
   itself belong to the amplifier's owner (the HAL), because the ceiling is a
   property of the fitted gain strap, not of this service; this file asks for
   the volume once per playback (audio_set_volume) and then hands each decoded
   buffer straight to audio_play_pcm(), whose backend applies that volume
   inside play(). Design H3 holds: the sample happens once, never re-read
   inside the decode loop, so a mid-playback change lands on the NEXT adhan. */

/* Stereo -> mono by averaging L/R BEFORE scaling (design section 3.1). The
   I2S channel is mono, and upload-time stereo rejection belongs to the
   deferred endpoint PR (section 1.3), so a stereo file must still play.
   Returns the number of mono samples written. */
static size_t downmix_stereo(const int16_t *interleaved, size_t frames,
                             int16_t *mono)
{
    size_t i;

    for (i = 0; i < frames; i++) {
        mono[i] = (int16_t)(((int32_t)interleaved[2 * i] +
                             (int32_t)interleaved[2 * i + 1]) / 2);
    }
    return frames;
}

/* --------------------------------------------------------------------------
 * Decoder seam -- every libhelix symbol in this file lives in these three
 * helpers. Nothing above them knows which MP3 decoder is linked in.
 * ----------------------------------------------------------------------- */

/* MP3InitDecoder() allocates its own state on the heap (MP3DecInfo plus the
   frame-header / side-info / scale-factor / Huffman / dequant / IMDCT /
   subband buffers). NULL therefore means "allocation failed"; libhelix
   reports nothing finer, and SVC_AUDIO_ERR_NO_MEM is what it maps to. */
static HMP3Decoder dec_open(void)
{
    return MP3InitDecoder();
}

static void dec_close(HMP3Decoder dec)
{
    if (dec) {
        MP3FreeDecoder(dec);
    }
}

typedef enum {
    DEC_FRAME_OK = 0,     /* one frame decoded into the PCM buffer        */
    DEC_FRAME_NEED_DATA,  /* more bytes needed, or the reservoir fills    */
    DEC_FRAME_ERROR,      /* bad frame here: resync, bounded by the caller */
} dec_frame_status_t;

typedef struct {
    dec_frame_status_t status;
    size_t consumed;      /* bytes of input the decoder moved past      */
    int    shorts;        /* interleaved 16-bit samples written to pcm  */
    int    channels;      /* 1 or 2                                     */
    int    sample_rate;   /* Hz                                         */
    int    rc;            /* raw libhelix return, for the log line      */
} dec_frame_result_t;

/* Decode at most one frame. libhelix consumes input by advancing *inbuf and
   decrementing *bytesLeft, so the caller learns the frame length from
   `consumed` -- which is also how it skips garbage and ID3 data.
 *
 * The sync search is explicit instead of being left to MP3Decode: the
 * component README documents this loop, because an ID3 tag routinely contains
 * 0xFF 0xFB and a false sync there makes MP3Decode return an error rather
 * than the frame. Skipping to the next real sync word and retrying recovers;
 * treating that error as end of stream would truncate the adhan at the tag.
 *
 * `pcm` must hold AUDIO_PCM_MAX_SHORTS shorts: useSize = 0 tells libhelix the
 * output buffer is its full MAX_NSAMP * MAX_NGRAN * MAX_NCHAN size.
 */
static void dec_frame(HMP3Decoder dec, uint8_t *in, size_t avail,
                      int16_t *pcm, dec_frame_result_t *out)
{
    /* Pinned libhelix 1.0.3 -- libhelix-mp3/pub/mp3dec.h, the header the
       component manager actually fetches:
           int MP3Decode(HMP3Decoder, unsigned char **inbuf, int *bytesLeft,
                         short *outbuf, int useSize);
           int MP3FindSyncWord(unsigned char *buf, int nBytes);
       NON-const pointers and `int` counts. Upstream master differs
       (const unsigned char **, size_t *), and the two are not interchangeable:
       copying master's signature here is an incompatible-pointer error under
       -Werror. The fetched header wins -- do not "restore" const. */
    unsigned char *p = in;      /* advanced by MP3Decode; the buffer is ours */
    const int avail_i = (int)avail;
    int left = avail_i;         /* int *, not size_t *                      */
    int offset;
    int rc;

    memset(out, 0, sizeof(*out));

    offset = MP3FindSyncWord(p, avail_i);
    if (offset < 0) {
        /* No sync word anywhere in the window. Keep the last 3 bytes: the
           next sync word can straddle the read boundary, and resuming the
           search before them would drop a frame. */
        out->consumed = (avail > 3) ? (avail - 3) : 0;
        out->status   = DEC_FRAME_NEED_DATA;
        return;
    }
    if (offset > 0) {
        /* Garbage (or ID3 data) before the sync word: skip it, retry. */
        out->consumed = (size_t)offset;
        out->status   = DEC_FRAME_NEED_DATA;
        return;
    }

    rc = MP3Decode(dec, &p, &left, (short *)pcm, 0);

    out->rc       = rc;
    out->consumed = (left >= 0 && left <= avail_i) ? (size_t)(avail_i - left) : 0;

    if (rc == ERR_MP3_NONE) {
        MP3FrameInfo info;

        memset(&info, 0, sizeof(info));
        MP3GetLastFrameInfo(dec, &info);

        out->shorts      = info.outputSamps;
        out->channels    = info.nChans;
        out->sample_rate = info.samprate;
        out->status      = (info.outputSamps > 0) ? DEC_FRAME_OK
                                                  : DEC_FRAME_NEED_DATA;
        return;
    }

    /* Underflow is NOT fatal:
         ERR_MP3_INDATA_UNDERFLOW   the frame's bytes are not all here yet;
         ERR_MP3_MAINDATA_UNDERFLOW normal while the bit reservoir fills over
                                    the first frames of a stream;
         ERR_MP3_FREE_BITRATE_SYNC  the bitrate needs one more frame header.
       All three resolve by supplying more data. */
    if (rc == ERR_MP3_INDATA_UNDERFLOW ||
        rc == ERR_MP3_MAINDATA_UNDERFLOW ||
        rc == ERR_MP3_FREE_BITRATE_SYNC) {
        out->status = DEC_FRAME_NEED_DATA;
        return;
    }

    /* Anything else (INVALID_FRAMEHEADER, INVALID_SIDEINFO, the other
       INVALID_*, OUT_OF_MEMORY, NULL_POINTER) means "no frame here". It is
       reported as a bad frame, not as end of stream: the caller resyncs past
       it and the bounded-recovery counters decide when to give up. */
    out->status = DEC_FRAME_ERROR;
}

/* --------------------------------------------------------------------------
 * Decode context -- buffers only; the decoder object is dec_open()'s
 * ----------------------------------------------------------------------- */

/* Allocate the resident buffers on first use. Returns NULL on allocation
   failure; the caller maps that to stage=DECODE, partial=0 and, because no
   I2S resource has been acquired at that point, no deinit. */
static audio_decode_ctx_t *decode_ctx_get(void)
{
    uint32_t heap_before;

    if (s_ctx) {
        return s_ctx;
    }

    heap_before = esp_get_free_heap_size();
    s_ctx = (audio_decode_ctx_t *)malloc(sizeof(audio_decode_ctx_t));
    if (!s_ctx) {
        ESP_LOGE(TAG, "decode buffer alloc failed (%u bytes)",
                 (unsigned)sizeof(audio_decode_ctx_t));
        return NULL;
    }

    ESP_LOGI(TAG, "decode buffers: %u bytes (pcm %u B, mono %u B, in %u B); "
                  "free heap %u -> %u (delta %d)",
             (unsigned)sizeof(audio_decode_ctx_t),
             (unsigned)sizeof(s_ctx->pcm), (unsigned)sizeof(s_ctx->mono),
             (unsigned)sizeof(s_ctx->in), (unsigned)heap_before,
             (unsigned)esp_get_free_heap_size(),
             (int)((int32_t)heap_before - (int32_t)esp_get_free_heap_size()));
    return s_ctx;
}

/* --------------------------------------------------------------------------
 * Playback
 * ----------------------------------------------------------------------- */

/* Decode the open asset and push PCM to the HIL.
 *
 * Publishes EVENT_AUDIO_STARTED immediately before the first write and
 * EVENT_AUDIO_ERROR on a class 2 / 3b failure. Never touches init, deinit or
 * the two resource handles: the caller owns those.
 *
 * Returns true on a NORMAL completion -- end of file, the SHORT sample cap, or
 * a trailing partial frame that cannot be completed -- and false when an error
 * event was published (the caller then flushes, deinits and frees).
 */
static bool stream_playback(FILE *f, audio_decode_ctx_t *ctx, HMP3Decoder dec,
                            uint8_t prayer_id, uint8_t mode,
                            int64_t scheduled_epoch)
{
    const size_t short_cap =
        (size_t)SVC_AUDIO_SAMPLE_RATE_HZ * (size_t)SVC_AUDIO_SHORT_DURATION_S;
    size_t   pos       = 0;   /* read position inside ctx->in             */
    size_t   used      = 0;   /* valid bytes in ctx->in                   */
    size_t   played    = 0;   /* mono samples successfully written        */
    size_t   scanned   = 0;   /* bytes consumed since the last good frame */
    unsigned stall     = 0;   /* consecutive non-productive decodes       */
    unsigned frames    = 0;   /* decoded frames, for the timing stats     */
    int64_t  sum_us    = 0;
    int64_t  max_us    = 0;
    bool     eof       = false;
    bool     started   = false;
    bool     saw_frame = false;

    for (;;) {
        dec_frame_result_t res;
        int16_t *dst;
        size_t   per_channel;
        size_t   n_samples;
        int64_t  t0;
        int64_t  dt_us;

        /* ---- refill ---------------------------------------------------
           Only while the file has not ended: at EOF the residual is all we
           will ever get, and decoding is allowed to try with less than
           AUDIO_MIN_DECODE_BYTES so a complete final frame still plays. */
        if (!eof && (used - pos) < AUDIO_MIN_DECODE_BYTES) {
            size_t got;

            memmove(ctx->in, ctx->in + pos, used - pos);
            used -= pos;
            pos = 0;

            got = fread(ctx->in + used, 1, sizeof(ctx->in) - used, f);
            if (got == 0) {
                /* ferror() is the wear-levelling / I/O failure class 2b is
                   about. A clean fread()==0 with feof() set is simply the
                   end of the asset (design section 3.2). */
                if (ferror(f)) {
                    ESP_LOGE(TAG, "read failed after %u samples -- aborting",
                             (unsigned)played);
                    publish_error(prayer_id, SVC_AUDIO_STAGE_READ,
                                  (uint8_t)(played > 0), SVC_AUDIO_ERR_READ);
                    return false;
                }
                eof = true;
            }
            used += got;
        }

        if (used == pos) {
            if (!saw_frame) {
                /* Opened, but nothing decodable: zero-byte or non-MP3 file. */
                ESP_LOGE(TAG, "no MP3 frame in the asset");
                publish_error(prayer_id, SVC_AUDIO_STAGE_DECODE, 0,
                              SVC_AUDIO_ERR_DECODE);
                return false;
            }
            break;                        /* clean end of the asset */
        }

        /* ---- one frame ------------------------------------------------- */
        t0 = esp_timer_get_time();
        dec_frame(dec, ctx->in + pos, used - pos, ctx->pcm, &res);
        dt_us = esp_timer_get_time() - t0;
        frames++;
        sum_us += dt_us;
        if (dt_us > max_us) {
            max_us = dt_us;
        }

        if (res.status != DEC_FRAME_OK) {
            /* Progress accounting for the bounded recovery: skipping bytes
               (ID3 tag, inter-frame garbage, a bad frame) is progress;
               consuming nothing is a stall. */
            if (res.consumed > 0) {
                pos     += res.consumed;
                scanned += res.consumed;
                stall    = 0;
            } else {
                stall++;
                if (res.status == DEC_FRAME_ERROR) {
                    /* Forced resync: step over the byte that produced the
                       pseudo-sync so the next pass cannot find it again. */
                    pos++;
                    scanned++;
                }
            }

            if (stall > AUDIO_RESYNC_ATTEMPTS || scanned > AUDIO_RESYNC_BYTES) {
                if (!saw_frame) {
                    ESP_LOGE(TAG, "no MP3 frame in %u byte(s) -- aborting",
                             (unsigned)scanned);
                } else {
                    ESP_LOGE(TAG, "decoder gave up after %u byte(s) without a "
                                  "frame (rc=%d) -- aborting",
                             (unsigned)scanned, res.rc);
                }
                publish_error(prayer_id, SVC_AUDIO_STAGE_DECODE,
                              (uint8_t)(played > 0), SVC_AUDIO_ERR_DECODE);
                return false;
            }

            if (eof && (pos >= used ||
                        (res.status == DEC_FRAME_NEED_DATA &&
                         res.consumed == 0))) {
                /* Nothing more will arrive and the decoder cannot make
                   further progress (NEED_DATA with nothing consumed, or the
                   window is exhausted). A tail that is not a complete frame
                   is a truncated asset, not an error: everything the file
                   contained has played. */
                if (!saw_frame) {
                    ESP_LOGE(TAG, "no decodable MP3 frame in the asset");
                    publish_error(prayer_id, SVC_AUDIO_STAGE_DECODE, 0,
                                  SVC_AUDIO_ERR_DECODE);
                    return false;
                }
                ESP_LOGW(TAG, "asset ends with %u byte(s) that do not form a "
                              "complete frame -- ignored",
                         (unsigned)(used - pos));
                break;
            }
            continue;
        }

        /* ---- a decoded frame ------------------------------------------- */
        if (res.consumed == 0) {
            /* Defensive: a decoded frame always consumes input. Without this
               guard a zero-length advance would replay the same frame for the
               whole adhan. */
            ESP_LOGE(TAG, "decoder produced audio without consuming input");
            publish_error(prayer_id, SVC_AUDIO_STAGE_DECODE,
                          (uint8_t)(played > 0), SVC_AUDIO_ERR_DECODE);
            return false;
        }

        saw_frame = true;
        stall     = 0;      /* a frame resets both recovery counters */
        scanned   = 0;
        pos      += res.consumed;

        if (res.channels < 1 || res.shorts <= 0 ||
            (size_t)res.shorts > AUDIO_PCM_MAX_SHORTS) {
            ESP_LOGE(TAG, "decoder reported %d sample(s) in %d channel(s) -- "
                          "aborting", res.shorts, res.channels);
            publish_error(prayer_id, SVC_AUDIO_STAGE_DECODE,
                          (uint8_t)(played > 0), SVC_AUDIO_ERR_DECODE);
            return false;
        }

        /* The HAL's I2S channel is fixed at 44.1 kHz and there is no
           resampler (design D2), so any other rate is a failure -- the
           message names the file's rate so the operator can re-encode it. */
        if (res.sample_rate != SVC_AUDIO_SAMPLE_RATE_HZ) {
            ESP_LOGE(TAG, "decoded sample rate %d Hz != %d Hz (no resampler) "
                          "-- aborting",
                     res.sample_rate, (int)SVC_AUDIO_SAMPLE_RATE_HZ);
            publish_error(prayer_id, SVC_AUDIO_STAGE_DECODE,
                          (uint8_t)(played > 0), SVC_AUDIO_ERR_DECODE);
            return false;
        }

        per_channel = (size_t)res.shorts / (size_t)res.channels;
        if (res.channels == 2) {
            n_samples = downmix_stereo(ctx->pcm, per_channel, ctx->mono);
            dst = ctx->mono;
        } else {
            n_samples = per_channel;
            dst = ctx->pcm;
        }

        /* SHORT: at most SVC_AUDIO_SHORT_DURATION_S of DECODED samples (not
           wall-clock). Reaching the cap is a normal completion, never an
           error (design M1). */
        if (mode == SVC_AUDIO_MODE_SHORT) {
            if (played >= short_cap) {
                ESP_LOGI(TAG, "SHORT cap reached (%u samples) -- complete",
                         (unsigned)played);
                break;
            }
            if (n_samples > short_cap - played) {
                n_samples = short_cap - played;
            }
        }

        /* No apply step: the HAL's play() scales the mono buffer in place by
           the multiplier audio_set_volume() stored at step 6b (MAX98357A:
           HAL_Audio_ApplyVolume(), inside HAL_Audio_Play()). A board with no
           volume path REFUSES the write rather than playing unattenuated (the
           HAL will not emit samples at an unknown level), so that lands in the
           failure branch below as any other write failure -- the adhan ends
           with EVENT_AUDIO_ERROR. */

        if (!started) {
            /* 98: the decoder produced a valid, correctly-rated frame and
               playback is about to begin. */
            publish_play_event(EVENT_AUDIO_STARTED, prayer_id, mode,
                               scheduled_epoch);
            started = true;
        }

        if (!audio_play_pcm(dst, n_samples)) {
            /* Class 3b: I2S write timeout / DMA stall. */
            ESP_LOGE(TAG, "audio_play_pcm failed after %u samples -- aborting",
                     (unsigned)played);
            publish_error(prayer_id, SVC_AUDIO_STAGE_HAL_WRITE,
                          (uint8_t)(played > 0), SVC_AUDIO_ERR_WRITE);
            return false;
        }

        played += n_samples;
    }

    if (played == 0) {
        /* Reached only by a stream that decoded frames but never wrote a
           sample (all frames empty). Class 2a in event terms: opened, and no
           audio resulted. */
        ESP_LOGE(TAG, "asset produced no decodable audio samples");
        publish_error(prayer_id, SVC_AUDIO_STAGE_DECODE, 0,
                      SVC_AUDIO_ERR_DECODE);
        return false;
    }

    /* Per-frame decode cost against the real-time budget: 44100 / 1152 =
       ~38.3 frames per second, i.e. ~26 ms per frame available at 44.1 kHz.
       The mean must stay far below that or the I2S DMA starves. */
    ESP_LOGI(TAG, "%s decode: %u frame(s), mean %lld us, max %lld us "
                  "(budget ~26000 us/frame)",
             prayer_name(prayer_id), frames,
             (long long)(frames ? (sum_us / (int64_t)frames) : 0),
             (long long)max_us);

    return true;
}

/* AMEND-2: ramp SDIN to zero before the amplifier is powered down. Writes two
   full HAL DMA chunks of digital zeros. Reuses the resident PCM buffer, so
   nothing large touches the task stack, and a failed write is only logged:
   the stop that follows is what actually silences the amp. Only ever called
   after audio_output_start() succeeded, so ctx is non-NULL by construction. */
static void silence_flush(audio_decode_ctx_t *ctx)
{
    int i;

    memset(ctx->pcm, 0, AUDIO_SILENCE_CHUNK * sizeof(int16_t));
    for (i = 0; i < AUDIO_SILENCE_CHUNKS; i++) {
        if (!audio_play_pcm(ctx->pcm, AUDIO_SILENCE_CHUNK)) {
            ESP_LOGW(TAG, "silence flush write failed -- continuing to deinit");
            return;
        }
    }
}

/* What one playback needs from whoever asked for it. The scheduler path fills
   it from prayer_time_event_t (handle_event), the bench path from
   svc_audio_play_asset() (audio_task). Everything after this -- config, open,
   buffers, decoder, output, events -- is the ONE sequence below, so the two
   callers cannot drift apart. */
typedef struct {
    const char *asset_path;      /* resolved by the caller; never NULL         */
    uint8_t     prayer_id;       /* 0..SVC_CONFIG_PRAYER_COUNT-1, or MANUAL    */
    int64_t     scheduled_epoch; /* 0 for a manual trigger                     */
    bool        manual;          /* bench trigger: adhan_mode OFF does not
                                    silence it -- see step (1) below          */
} playback_request_t;

/* One playback request, start to finish (steps 1-11 of the design). The
   output lifecycle (one audio_output_start() / audio_output_stop() pair) and
   the decoder lifecycle both live entirely inside this function, so no other
   task can ever race a stop against a write (design section 5-I2).

   Callers: handle_event() (a prayer time) and audio_task() (a queued bench
   trigger), both through play_asset(), which owns the s_playing flag. Never
   call this directly. */
static void playback_run(const playback_request_t *req)
{
    svc_config_t cfg;
    audio_decode_ctx_t *ctx;
    HMP3Decoder dec;
    FILE *f;
    uint8_t mode;
    uint8_t volume;
    uint32_t heap_before;
    uint32_t heap_after;
    bool completed;

    /* (1) Config is read LIVE, once per playback: adhan_mode every time
       (I1 -- a mosque flipping OFF -> FULL must hear the next adhan) and
       adhan_volume sampled here, never re-read in the decode loop (H3). One
       svc_config_get() gives both from a single consistent snapshot. */
    if (svc_config_get(&cfg) != ESP_OK) {
        ESP_LOGW(TAG, "%s adhan due, but svc_config is unavailable -- skipped",
                 prayer_name(req->prayer_id));
        return;                        /* no I2S, no event */
    }

    mode = (uint8_t)cfg.adhan_mode;
    if (mode == SVC_AUDIO_MODE_OFF) {
        if (!req->manual) {
            ESP_LOGI(TAG, "%s adhan due -- adhan_mode is OFF, nothing to play",
                     prayer_name(req->prayer_id));
            return;                    /* no I2S, no event */
        }
        /* A bench trigger names THIS FILE, so adhan_mode OFF -- a scheduling
           policy for prayer times, and the value a fresh svc_config starts
           with -- must not silence a command an operator typed. The volume is
           still the configured one, and the run is FULL: SHORT is a policy
           too. */
        ESP_LOGI(TAG, "manual trigger: adhan_mode is OFF -- playing FULL");
        mode = SVC_AUDIO_MODE_FULL;
    }
    if (mode != SVC_AUDIO_MODE_FULL && mode != SVC_AUDIO_MODE_SHORT) {
        ESP_LOGW(TAG, "unknown adhan_mode %u -- treating as FULL",
                 (unsigned)mode);
        mode = SVC_AUDIO_MODE_FULL;
    }
    volume = (cfg.adhan_volume > 100) ? 100 : cfg.adhan_volume;

    ESP_LOGI(TAG, "%s adhan: mode=%s volume=%u free_heap=%u",
             prayer_name(req->prayer_id),
             (mode == SVC_AUDIO_MODE_SHORT) ? "SHORT" : "FULL",
             (unsigned)volume, (unsigned)esp_get_free_heap_size());

    /* (2) Open. Class 1: log + skip, NO event and nothing acquired yet. */
    f = fopen(req->asset_path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "%s is absent or unreadable -- adhan skipped",
                 req->asset_path);
        return;
    }

    /* (3) Resident buffers, allocated on the first adhan only. Neither this
       nor the decoder open below touches I2S, so a failure here leaves I2S
       down and there is nothing to deinit. */
    ctx = decode_ctx_get();
    if (!ctx) {
        publish_error(req->prayer_id, SVC_AUDIO_STAGE_DECODE, 0,
                      SVC_AUDIO_ERR_NO_MEM);
        fclose(f);
        return;
    }

    /* (4) A FRESH decoder per playback: no bit reservoir, no free-format
       bitrate and no Huffman state can leak from the previous adhan. */
    heap_before = esp_get_free_heap_size();
    dec = dec_open();
    if (!dec) {
        /* libhelix allocates its state inside MP3InitDecoder(), so a NULL
           handle is an allocation failure. I2S was never initialised. */
        ESP_LOGE(TAG, "MP3InitDecoder failed -- adhan skipped, I2S stays down");
        publish_error(req->prayer_id, SVC_AUDIO_STAGE_DECODE, 0,
                      SVC_AUDIO_ERR_NO_MEM);
        fclose(f);
        return;
    }
    heap_after = esp_get_free_heap_size();
    ESP_LOGI(TAG, "decoder opened: free heap %u -> %u (delta %d bytes)",
             (unsigned)heap_before, (unsigned)heap_after,
             (int)((int32_t)heap_before - (int32_t)heap_after));

    /* (5)-(6) Output up: amplifier out of shutdown (blocking through the tON
       guard) and THEN the I2S clocks, on this task, for this playback. That
       order is the MAX98357A's, not this service's: it lives in
       HAL_Audio_OutputStart() (audio_output_start()), which also unwinds the
       amplifier itself if I2S cannot come up -- so the two old failure paths
       (3a' amplifier enable failed, 3a init failed) are one here, and a board
       whose backend cannot bring its output up (the ES3C40P rig: the ES8311's
       probe, register init or amp enable failed, so hal_audio_es8311.c's
       output_start verb -- reached through hal_audio_get_ops() -- returns
       HAL_ERR_DEV with the channel stopped again) fails here too instead of
       decoding into an unconfigured codec -- no board #if on this side. A
       failure is class 3a'/3a: the decoder is already acquired and must be
       released; the output was unwound by the driver, so there is nothing to
       stop. */
    if (!audio_output_start()) {
        ESP_LOGE(TAG, "output start failed -- adhan skipped, I2S stays down");
        publish_error(req->prayer_id, SVC_AUDIO_STAGE_HAL_INIT, 0,
                      SVC_AUDIO_ERR_INIT);
        dec_close(dec);
        fclose(f);
        return;
    }

    /* (6b) Volume, sampled ONCE per playback (H3). The HAL stores the Q15
       multiplier derived from this value below the board's analog ceiling and
       applies it inside play(), to every buffer this service writes -- there is
       no separate apply call in the contract (audio_apply_volume() was deleted
       2026-12-24; the MAX98357A's per-frame scale step lives in
       HAL_Audio_Play()). A false return means this board has no volume path at
       all -- no amplifier strap to derive a ceiling from -- and in that case
       the HAL's play() refuses as well: no samples are emitted at an unknown
       level, so the adhan does not play. The DEBUG note is the only trace here;
       the refusal itself is reported by the write failure below. */
    if (!audio_set_volume(volume)) {
        ESP_LOGD(TAG, "adhan_volume %u has no effect on this board (no volume "
                      "path) -- the HAL will refuse the write", (unsigned)volume);
    }

    /* (7)-(9) Decode and write. stream_playback returns false only when it
       published EVENT_AUDIO_ERROR itself. */
    completed = stream_playback(f, ctx, dec, req->prayer_id, mode,
                                req->scheduled_epoch);

    /* (10) Shut the resources down in reverse order of acquisition: zeros into
       the amplifier first (AMEND-2 -- the part has no ramp-down of its own),
       then the output itself (amplifier into 0.6 uA shutdown, then the clocks;
       that order is HAL_Audio_OutputStop()'s, audio_output_stop()), then the
       decoder. Reached only because the start above succeeded, so every
       release here is paired. */
    silence_flush(ctx);

    if (!audio_output_stop()) {
        /* Not swallowed: the HAL_AUDIO log lines above name the step that
           failed. An amplifier left on drains 340-400 uA; a retained channel
           blocks the next start until HAL_Audio_Deinit() is retried. */
        ESP_LOGW(TAG, "output stop reported a failure -- see the HAL_AUDIO "
                      "lines above");
    }

    dec_close(dec);
    fclose(f);

    /* (11) Normal end: both resources are down, so COMPLETED is published
       with the device back in its idle state. Error paths published their own
       event above. */
    if (completed) {
        publish_play_event(EVENT_AUDIO_COMPLETED, req->prayer_id, mode,
                           req->scheduled_epoch);
        ESP_LOGI(TAG, "%s adhan complete", prayer_name(req->prayer_id));
    }

    /* Measurement for design section 7 -- do not tune the stack on a guess.
       uxTaskGetStackHighWaterMark(), NOT the ...2 variant: ESP-IDF's
       FreeRTOSConfig.h sets INCLUDE_uxTaskGetStackHighWaterMark to 1 and leaves
       INCLUDE_uxTaskGetStackHighWaterMark2 at its 0 default (FreeRTOS.h), so
       ...2 is not declared at all in this build. The base variant reports
       configSTACK_DEPTH_TYPE in stack units, and this port's portSTACK_TYPE is
       uint8_t -- which is why xTaskCreatePinnedToCore() above also takes bytes
       -- so the count is already BYTES, not words. */
    ESP_LOGI(TAG, "stack high-water: %u bytes free of %d",
             (unsigned)uxTaskGetStackHighWaterMark(NULL), AUDIO_TASK_STACK);
}

/* The ONE gate into playback_run(), and the owner of s_playing -- the flag
   svc_audio_play_asset() reads to refuse a second trigger. Set here and
   cleared on EVERY exit of playback_run(), including the class 1 (asset
   absent) and class 3a (output start failed) early returns: that is why it is
   a wrapper and not a pair of assignments at the top and bottom of the body.
   A flag left set by an early return would refuse every bench trigger for the
   rest of the uptime. */
static void play_asset(const playback_request_t *req)
{
    s_playing = true;
    playback_run(req);
    s_playing = false;
}

/* Drop everything that queued up while we were playing.
 *
 * Playback blocks this task for the whole adhan, so the kernel dispatcher
 * keeps forwarding EVENT_PRAYER_TIME_REACHED copies into s_queue (length 4).
 * Those requests are stale by the time we return: playing one would start a
 * second adhan minutes late. Duplicate requests are LOGGED AND DROPPED,
 * before any stop decision -- v1 has no pre-emption (design sections 3.1,
 * 4.2). Runs after every handled event, i.e. as soon as the device is idle
 * again. */
static void drain_stale_requests(void)
{
    event_t evt;

    while (xQueueReceive(s_queue, &evt, 0) == pdTRUE) {
        ESP_LOGW(TAG, "dropped adhan request that arrived during playback "
                      "(event type %d)", (int)evt.type);
    }
}

/* Filter and dispatch one received event. */
static void handle_event(const event_t *evt)
{
    prayer_time_event_t req;

    if (evt->type != EVENT_PRAYER_TIME_REACHED) {
        ESP_LOGD(TAG, "ignoring event type %d", (int)evt->type);
        return;
    }

    memcpy(&req, evt->data, sizeof(req));

    /* M2: adhan tier only. PRAYER_KIND_JAMAT is reserved and never fired in
       v1; anything else is a bug upstream, not a reason to play audio. */
    if (req.kind != (uint8_t)PRAYER_KIND_ADHAN) {
        ESP_LOGD(TAG, "prayer %u kind %u is not an adhan -- ignored",
                 (unsigned)req.prayer_id, (unsigned)req.kind);
        return;
    }

    {
        /* The scheduler path. The asset is the one v1 asset: which file a
           prayer gets (Fajr -> fajr.mp3) is decided in a separate PR, and
           when it lands the resolution belongs HERE -- the one place that
           still knows a prayer id and an asset path together. */
        playback_request_t preq;

        memset(&preq, 0, sizeof(preq));
        preq.asset_path      = AUDIO_ASSET_PATH;
        preq.prayer_id       = req.prayer_id;
        preq.scheduled_epoch = req.scheduled_epoch;
        preq.manual          = false;
        play_asset(&preq);
    }
}

static void audio_task(void *arg)
{
    (void)arg;

    ESP_LOGI(TAG, "task started (core %d, stack %d bytes, prio %d)",
             AUDIO_TASK_CORE, AUDIO_TASK_STACK, AUDIO_TASK_PRIO);

    for (;;) {
        event_t evt;
        audio_manual_req_t mreq;

        /* A bench trigger first. svc_audio_play_asset() already validated the
           path and refused while a playback is active, so a request found
           here is always playable. It runs through the same play_asset() as
           an adhan, on THIS task -- the caller's task never decodes and never
           owns I2S (design section 5-I2). */
        if (xQueueReceive(s_manual_queue, &mreq, 0) == pdTRUE) {
            playback_request_t preq;

            memset(&preq, 0, sizeof(preq));
            preq.asset_path = mreq.path;
            preq.prayer_id  = (uint8_t)SVC_AUDIO_PRAYER_MANUAL;
            preq.manual     = true;      /* scheduled_epoch stays 0 */
            play_asset(&preq);
            drain_stale_requests();
            continue;
        }

        /* The idle wait is bounded (AUDIO_IDLE_POLL_MS) for one reason: a
           bench trigger posted while the event queue is empty must be picked
           up, and this task blocks on s_queue alone. 10 wakeups/s at idle,
           none while a playback runs (the task is inside play_asset()). A
           queue set would add a third kernel object and a second wake path
           for a bench-only trigger; s_queue's contract with
           event_bus_subscribe() is untouched either way. */
        if (xQueueReceive(s_queue, &evt, pdMS_TO_TICKS(AUDIO_IDLE_POLL_MS)) != pdTRUE) {
            continue;                  /* idle poll: re-check the manual queue */
        }

        handle_event(&evt);

        /* Back to idle: nothing that arrived during playback may play. */
        drain_stale_requests();
    }
}

esp_err_t svc_audio_start(void)
{
    if (s_started) {
        return ESP_OK;
    }

    /* Section 7 instrumentation: the build's real sizes, so the human can
       write measured numbers back into the doc after the first flash. */
    ESP_LOGI(TAG, "libhelix: PCM %d shorts/frame, buffers %u bytes, "
                  "decode window %d bytes, asset %s",
             AUDIO_PCM_MAX_SHORTS, (unsigned)sizeof(audio_decode_ctx_t),
             (int)AUDIO_MIN_DECODE_BYTES, AUDIO_ASSET_PATH);

    s_queue = xQueueCreate(AUDIO_QUEUE_LEN, sizeof(event_t));
    if (!s_queue) {
        ESP_LOGE(TAG, "failed to create event queue");
        return ESP_ERR_NO_MEM;
    }

    /* One slot: one pending bench trigger. Created BEFORE the task, like
       s_queue, so audio_task cannot dequeue from a NULL handle. */
    s_manual_queue = xQueueCreate(1, sizeof(audio_manual_req_t));
    if (!s_manual_queue) {
        ESP_LOGE(TAG, "failed to create manual request queue");
        vQueueDelete(s_queue);
        s_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreatePinnedToCore(audio_task, "svc_audio", AUDIO_TASK_STACK,
                                NULL, AUDIO_TASK_PRIO, &s_task,
                                AUDIO_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "failed to create task");
        s_task = NULL;
        vQueueDelete(s_manual_queue);
        s_manual_queue = NULL;
        vQueueDelete(s_queue);
        s_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    /* The one subscription this service needs: an owned queue, one type. The
       kernel queue is never drained here (M2). A failure means no adhan can
       ever arrive, so log it loudly -- but do NOT fail start(): the contract
       is task creation only, and main.c must keep booting (section 4.3). */
    if (!event_bus_subscribe(s_queue, EVENT_PRAYER_TIME_REACHED)) {
        ESP_LOGE(TAG, "subscribe(EVENT_PRAYER_TIME_REACHED) failed -- "
                      "no adhan will ever be received");
    }

    s_started = true;
    ESP_LOGI(TAG, "started");
    return ESP_OK;
}

/* Bench trigger (svc_audio.h has the contract). The caller's task does two
   things and returns: validate, and hand the path to the audio task. It never
   opens the asset, never touches I2S and never decodes -- design section 5-I2
   gives the audio task the whole lifecycle, and a second task calling
   audio_output_start() would race the stop against a write. */
esp_err_t svc_audio_play_asset(const char *path)
{
    audio_manual_req_t req;
    size_t len;

    if (!path || path[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_started || !s_manual_queue) {
        return ESP_ERR_INVALID_STATE;  /* svc_audio_start() has not run */
    }

    len = strlen(path);
    if (len >= sizeof(req.path)) {
        /* Refused, never truncated: a truncated path is a different file. */
        ESP_LOGE(TAG, "asset path too long (%u chars, max %u): %s",
                 (unsigned)len, (unsigned)(sizeof(req.path) - 1), path);
        return ESP_ERR_INVALID_ARG;
    }

    /* Refuse rather than disturb: v1 has no pre-emption (design section 1.2),
       so a second trigger while one plays -- or while one is already queued --
       leaves the playback in flight completely alone. */
    if (s_playing || uxQueueMessagesWaiting(s_manual_queue) > 0) {
        ESP_LOGW(TAG, "playback already active -- manual trigger for %s refused", path);
        return ESP_ERR_INVALID_STATE;
    }

    memset(&req, 0, sizeof(req));
    memcpy(req.path, path, len);       /* the rest is already NUL */

    if (xQueueSend(s_manual_queue, &req, 0) != pdTRUE) {
        /* Lost a race with a concurrent caller: the slot filled between the
           check above and here. Same answer as "active". */
        ESP_LOGW(TAG, "manual trigger queue is full -- %s refused", path);
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "manual playback queued: %s", req.path);
    return ESP_OK;
}
