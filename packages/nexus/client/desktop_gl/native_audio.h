// Nexus Native Desktop Procedural & Spatial Voice Audio Mixer (`native_audio.h`):
// SDL2 44.1 kHz stereo (`channels = 2`) float32 audio output mixing:
//   - Continuous ambient beds (ocean surf, hilltop wind, hearth crackle)
//   - Pre-synthesized material-aware footsteps from `nexus_creative::ambient::synth_footstep_pcm`
//   - Spatial chimes & UI tones from `nexus_creative::ambient::synth_chime_pcm`
//   - Real-time spatial remote peer voice streams (16 kHz PCM resampled -> 44.1 kHz stereo)
//   - Equal-power stereo panning + inverse-distance attenuation (`1 / (1 + d * 0.22)`)
//     from live 3D listener pose `(eye_x, eye_y, eye_z, right_x, right_y, right_z)`
//   - 16 kHz mono microphone capture ring buffer for live Iroh relay voice + avatar lip-sync
//
// CRITICAL SAFETY GUARANTEE:
// Whenever `NEXUS_HIDDEN=1`, `NEXUS_MUTE=1`, `--mute`, or `SDL_AUDIODRIVER=dummy`, this module
// NEVER opens an audible SDL speaker or microphone device and emits 0 sound to host speakers.

#ifndef NEXUS_NATIVE_AUDIO_H
#define NEXUS_NATIVE_AUDIO_H

#include <SDL2/SDL.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define NEXUS_AUDIO_SR                44100
#define NEXUS_MIC_SR                  16000
#define NEXUS_AUDIO_MIC_FRAME_SAMPLES 320
#define NEXUS_AUDIO_MAX_VOICES        16
#define NEXUS_VOICE_MAX_STREAMS       4
#define NEXUS_VOICE_RING_CAP          16384
#define NEXUS_MIC_RING_CAP            8192
#define NEXUS_FOOTSTEP_MATS           5

typedef struct {
    int active;
    const float *pcm;
    size_t len;
    size_t pos;
    int owns_pcm;
    float gain_l;
    float gain_r;
} NexusAudioVoice;

typedef struct {
    int active;
    float ring[NEXUS_VOICE_RING_CAP];
    uint32_t rpos;
    uint32_t wpos;
    uint32_t count;
    float src_pos[3];
    float gain_l;
    float gain_r;
    float last_sample;
    uint32_t idle_ticks;
} NexusVoiceStream;

typedef struct {
    int enabled;
    int muted;
    SDL_AudioDeviceID dev;

    float listener_eye[3];
    float listener_right[3];

    float target_surf;
    float target_wind;
    float target_hearth;
    float cur_surf;
    float cur_wind;
    float cur_hearth;

    uint32_t rng_state;
    float surf_lp;
    float wind_lp1, wind_lp2;
    float hearth_lp1, hearth_lp2;

    float *footstep_pcm[NEXUS_FOOTSTEP_MATS];
    size_t footstep_len[NEXUS_FOOTSTEP_MATS];

    NexusAudioVoice voices[NEXUS_AUDIO_MAX_VOICES];
    NexusVoiceStream voice_streams[NEXUS_VOICE_MAX_STREAMS];

    // Live 16kHz microphone capture for spatial voice over Iroh relay + 3D VRM avatar lip-sync
    // (strictly disabled when muted/hidden/dummy)
    int mic_enabled;
    SDL_AudioDeviceID mic_dev;
    float mic_rms;
    int16_t mic_ring[NEXUS_MIC_RING_CAP];
    uint32_t mic_rpos;
    uint32_t mic_wpos;
    uint32_t mic_count;
} NexusNativeAudio;

static void nexus_audio_spatial_gains(
    const NexusNativeAudio *a,
    float sx,
    float sy,
    float sz,
    float base_vol,
    float *out_gl,
    float *out_gr
) {
    float vol = base_vol < 0.0f ? 0.0f : (base_vol > 1.5f ? 1.5f : base_vol);
    if (!a) {
        if (out_gl) *out_gl = vol * 0.70710678f;
        if (out_gr) *out_gr = vol * 0.70710678f;
        return;
    }
    float dx = sx - a->listener_eye[0];
    float dy = sy - a->listener_eye[1];
    float dz = sz - a->listener_eye[2];
    float d = sqrtf(dx * dx + dy * dy + dz * dz);
    float att = 1.0f / (1.0f + d * 0.22f);
    float pan = 0.0f;
    if (d > 0.05f) {
        float rx = a->listener_right[0];
        float ry = a->listener_right[1];
        float rz = a->listener_right[2];
        float rlen = sqrtf(rx * rx + ry * ry + rz * rz);
        if (rlen > 0.0001f) {
            pan = (dx * rx + dy * ry + dz * rz) / (d * rlen);
            if (pan < -1.0f) pan = -1.0f;
            else if (pan > 1.0f) pan = 1.0f;
        }
    }
    float gain = vol * att;
    float gl = gain * sqrtf(0.5f * (1.0f - pan));
    float gr = gain * sqrtf(0.5f * (1.0f + pan));
    if (out_gl) *out_gl = gl;
    if (out_gr) *out_gr = gr;
}

static void nexus_audio_set_listener(
    NexusNativeAudio *a,
    float ex,
    float ey,
    float ez,
    float rx,
    float ry,
    float rz
) {
    if (!a) return;
    float rlen = sqrtf(rx * rx + ry * ry + rz * rz);
    if (rlen > 0.0001f) {
        rx /= rlen;
        ry /= rlen;
        rz /= rlen;
    } else {
        rx = 1.0f;
        ry = 0.0f;
        rz = 0.0f;
    }
    if (a->dev != 0 && a->enabled && !a->muted) {
        SDL_LockAudioDevice(a->dev);
    }
    a->listener_eye[0] = ex;
    a->listener_eye[1] = ey;
    a->listener_eye[2] = ez;
    a->listener_right[0] = rx;
    a->listener_right[1] = ry;
    a->listener_right[2] = rz;
    for (int s = 0; s < NEXUS_VOICE_MAX_STREAMS; s++) {
        NexusVoiceStream *vs = &a->voice_streams[s];
        if (!vs->active) continue;
        nexus_audio_spatial_gains(a, vs->src_pos[0], vs->src_pos[1], vs->src_pos[2],
                                  0.92f, &vs->gain_l, &vs->gain_r);
    }
    if (a->dev != 0 && a->enabled && !a->muted) {
        SDL_UnlockAudioDevice(a->dev);
    }
}

static void nexus_audio_mic_callback(void *userdata, Uint8 *stream, int len_bytes) {
    NexusNativeAudio *a = (NexusNativeAudio *)userdata;
    if (!a || a->muted || !a->mic_enabled || !stream || len_bytes < (int)sizeof(float)) return;
    const float *samples = (const float *)stream;
    int count = len_bytes / (int)sizeof(float);
    double sum_sq = 0.0;
    for (int i = 0; i < count; i++) {
        float sf = samples[i];
        double s = (double)sf;
        sum_sq += s * s;
        float scaled = sf * 32767.0f;
        if (scaled > 32767.0f) scaled = 32767.0f;
        else if (scaled < -32768.0f) scaled = -32768.0f;
        int16_t s16 = (int16_t)scaled;
        if (a->mic_count >= NEXUS_MIC_RING_CAP) {
            a->mic_rpos = (a->mic_rpos + 1u) % NEXUS_MIC_RING_CAP;
            a->mic_count--;
        }
        a->mic_ring[a->mic_wpos] = s16;
        a->mic_wpos = (a->mic_wpos + 1u) % NEXUS_MIC_RING_CAP;
        a->mic_count++;
    }
    float rms = (count > 0) ? sqrtf((float)(sum_sq / (double)count)) : 0.0f;
    // Apply gentle noise gate and boost to [0, 1] range for VRM viseme weights
    float lvl = (rms > 0.008f) ? (rms * 4.5f) : 0.0f;
    if (lvl > 1.0f) lvl = 1.0f;
    a->mic_rms = a->mic_rms * 0.45f + lvl * 0.55f;
}

static uint32_t nexus_audio_pop_mic_pcm(NexusNativeAudio *a, int16_t *out, uint32_t want_samples) {
    if (!a || !out || want_samples == 0u || a->muted || !a->mic_enabled || a->mic_dev == 0) {
        return 0u;
    }
    uint32_t got = 0u;
    SDL_LockAudioDevice(a->mic_dev);
    if (a->mic_count >= want_samples) {
        for (uint32_t i = 0u; i < want_samples; i++) {
            out[i] = a->mic_ring[a->mic_rpos];
            a->mic_rpos = (a->mic_rpos + 1u) % NEXUS_MIC_RING_CAP;
        }
        a->mic_count -= want_samples;
        got = want_samples;
    }
    SDL_UnlockAudioDevice(a->mic_dev);
    return got;
}

static float nexus_audio_noise(uint32_t *st) {
    uint32_t x = *st;
    if (x == 0u) x = 2463534242u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *st = x;
    return ((float)(x & 65535u) / 32767.5f) - 1.0f;
}

static void nexus_audio_callback(void *userdata, Uint8 *stream, int len_bytes) {
    NexusNativeAudio *a = (NexusNativeAudio *)userdata;
    float *out = (float *)stream;
    int frames = len_bytes / (int)(sizeof(float) * 2);
    if (!a || a->muted || !a->enabled) {
        memset(stream, 0, (size_t)len_bytes);
        return;
    }

    for (int i = 0; i < frames; i++) {
        // Smooth ambient bed gains (~120ms time constant)
        a->cur_surf   += (a->target_surf   - a->cur_surf)   * 0.00025f;
        a->cur_wind   += (a->target_wind   - a->cur_wind)   * 0.00025f;
        a->cur_hearth += (a->target_hearth - a->cur_hearth) * 0.00025f;

        float n = nexus_audio_noise(&a->rng_state);
        // Ocean surf: warm lowpass brown/pink noise (~240 Hz)
        a->surf_lp += 0.034f * (n - a->surf_lp);
        float surf_s = a->surf_lp * a->cur_surf * 0.10f;

        // Hilltop wind: gentle bandpass around ~520 Hz
        float n2 = nexus_audio_noise(&a->rng_state);
        a->wind_lp1 += 0.075f * (n2 - a->wind_lp1);
        a->wind_lp2 += 0.025f * (a->wind_lp1 - a->wind_lp2);
        float wind_s = (a->wind_lp1 - a->wind_lp2) * a->cur_wind * 0.09f;

        // Hearth crackle: subtle high-mid filtered sparks (~1550 Hz)
        float n3 = nexus_audio_noise(&a->rng_state);
        a->hearth_lp1 += 0.22f * (n3 - a->hearth_lp1);
        a->hearth_lp2 += 0.09f * (a->hearth_lp1 - a->hearth_lp2);
        float crackle = (a->hearth_lp1 - a->hearth_lp2);
        float hearth_s = crackle * a->cur_hearth * 0.07f;

        float mix_l = surf_s + wind_s + hearth_s;
        float mix_r = surf_s * 0.96f + wind_s * 1.04f + hearth_s;

        for (int v = 0; v < NEXUS_AUDIO_MAX_VOICES; v++) {
            NexusAudioVoice *vc = &a->voices[v];
            if (!vc->active || !vc->pcm) continue;
            if (vc->pos < vc->len) {
                float s = vc->pcm[vc->pos++];
                mix_l += s * vc->gain_l;
                mix_r += s * vc->gain_r;
            } else {
                if (vc->owns_pcm) free((void *)vc->pcm);
                vc->pcm = NULL;
                vc->owns_pcm = 0;
                vc->active = 0;
            }
        }

        for (int s = 0; s < NEXUS_VOICE_MAX_STREAMS; s++) {
            NexusVoiceStream *vs = &a->voice_streams[s];
            if (!vs->active) continue;
            if (vs->count > 0u) {
                float sample = vs->ring[vs->rpos];
                vs->rpos = (vs->rpos + 1u) % NEXUS_VOICE_RING_CAP;
                vs->count--;
                vs->idle_ticks = 0u;
                mix_l += sample * vs->gain_l;
                mix_r += sample * vs->gain_r;
            } else {
                vs->idle_ticks++;
                if (vs->idle_ticks > 22050u) {
                    vs->active = 0;
                    vs->last_sample = 0.0f;
                }
            }
        }

        if (mix_l > 0.95f) mix_l = 0.95f;
        else if (mix_l < -0.95f) mix_l = -0.95f;
        if (mix_r > 0.95f) mix_r = 0.95f;
        else if (mix_r < -0.95f) mix_r = -0.95f;
        out[i * 2 + 0] = mix_l;
        out[i * 2 + 1] = mix_r;
    }
}

static int nexus_audio_should_mute(int is_hidden, int cli_mute) {
    if (is_hidden || cli_mute) return 1;
    const char *mute_env = getenv("NEXUS_MUTE");
    if (mute_env && atoi(mute_env) != 0) return 1;
    const char *drv = getenv("SDL_AUDIODRIVER");
    if (drv && strcmp(drv, "dummy") == 0) return 1;
    return 0;
}

static void nexus_audio_init(NexusNativeAudio *a, uintptr_t ctx, int is_hidden, int cli_mute,
                             size_t (*synth_step_fn)(uintptr_t, uint32_t, uint32_t),
                             uintptr_t (*buf_ptr_fn)(uintptr_t)) {
    memset(a, 0, sizeof(*a));
    a->rng_state = 0x12345678u;
    a->listener_right[0] = 1.0f;
    a->listener_right[1] = 0.0f;
    a->listener_right[2] = 0.0f;
    a->muted = nexus_audio_should_mute(is_hidden, cli_mute);

    // Pre-synthesize the 5 material-aware footstep buffers via Glorious `nexus_creative::ambient`
    if (synth_step_fn && buf_ptr_fn && ctx) {
        for (uint32_t m = 0; m < NEXUS_FOOTSTEP_MATS; m++) {
            size_t n = synth_step_fn(ctx, m, NEXUS_AUDIO_SR);
            const float *src = (const float *)buf_ptr_fn(ctx);
            if (n > 0 && src) {
                a->footstep_pcm[m] = (float *)malloc(n * sizeof(float));
                if (a->footstep_pcm[m]) {
                    memcpy(a->footstep_pcm[m], src, n * sizeof(float));
                    a->footstep_len[m] = n;
                }
            }
        }
    }

    if (a->muted) {
        // Never open host audio device when hidden, muted, or dummy driver!
        a->enabled = 0;
        a->dev = 0;
        return;
    }

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        a->enabled = 0;
        a->dev = 0;
        return;
    }

    SDL_AudioSpec want, have;
    memset(&want, 0, sizeof(want));
    want.freq = NEXUS_AUDIO_SR;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = nexus_audio_callback;
    want.userdata = a;

    a->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (a->dev == 0) {
        a->enabled = 0;
        return;
    }
    a->enabled = 1;
    SDL_PauseAudioDevice(a->dev, 0);
}

static void nexus_audio_trigger_voice_gains_locked(NexusNativeAudio *a, const float *pcm, size_t len,
                                                   int owns_pcm, float gl, float gr) {
    if (!pcm || len == 0) {
        if (owns_pcm) free((void *)pcm);
        return;
    }
    int slot = -1;
    for (int i = 0; i < NEXUS_AUDIO_MAX_VOICES; i++) {
        if (!a->voices[i].active) { slot = i; break; }
    }
    if (slot < 0) slot = 0;
    if (a->voices[slot].active && a->voices[slot].owns_pcm && a->voices[slot].pcm) {
        free((void *)a->voices[slot].pcm);
    }
    a->voices[slot].active = 1;
    a->voices[slot].pcm = pcm;
    a->voices[slot].len = len;
    a->voices[slot].pos = 0;
    a->voices[slot].owns_pcm = owns_pcm;
    a->voices[slot].gain_l = gl;
    a->voices[slot].gain_r = gr;
}

static void nexus_audio_push_remote_voice_pcm(
    NexusNativeAudio *a,
    float px,
    float py,
    float pz,
    const int16_t *pcm_i16,
    uint32_t sample_count
) {
    if (!a || !pcm_i16 || sample_count == 0u || a->muted || !a->enabled || a->dev == 0) return;

    SDL_LockAudioDevice(a->dev);
    // Match closest existing active voice stream within 4m, or pick a free/oldest stream slot
    int best = -1;
    float best_d2 = 16.0f;
    for (int s = 0; s < NEXUS_VOICE_MAX_STREAMS; s++) {
        NexusVoiceStream *vs = &a->voice_streams[s];
        if (!vs->active) continue;
        float dx = vs->src_pos[0] - px;
        float dy = vs->src_pos[1] - py;
        float dz = vs->src_pos[2] - pz;
        float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < best_d2) {
            best_d2 = d2;
            best = s;
        }
    }
    if (best < 0) {
        for (int s = 0; s < NEXUS_VOICE_MAX_STREAMS; s++) {
            if (!a->voice_streams[s].active) { best = s; break; }
        }
    }
    if (best < 0) best = 0;

    NexusVoiceStream *vs = &a->voice_streams[best];
    if (!vs->active) {
        vs->rpos = 0u;
        vs->wpos = 0u;
        vs->count = 0u;
        vs->last_sample = 0.0f;
        vs->idle_ticks = 0u;
        vs->active = 1;
    }
    vs->src_pos[0] = px;
    vs->src_pos[1] = py;
    vs->src_pos[2] = pz;
    nexus_audio_spatial_gains(a, px, py, pz, 0.92f, &vs->gain_l, &vs->gain_r);

    // Linear-interpolated 16 kHz -> 44.1 kHz resampling directly into the stream ring buffer
    const float ratio = (float)NEXUS_MIC_SR / (float)NEXUS_AUDIO_SR;
    uint32_t out_samples = (uint32_t)(((uint64_t)sample_count * (uint64_t)NEXUS_AUDIO_SR)
                                      / (uint64_t)NEXUS_MIC_SR);
    if (out_samples > NEXUS_VOICE_RING_CAP / 2u) out_samples = NEXUS_VOICE_RING_CAP / 2u;

    for (uint32_t i = 0u; i < out_samples; i++) {
        float src_f = (float)i * ratio;
        uint32_t idx = (uint32_t)src_f;
        float frac = src_f - (float)idx;
        float s0 = (idx == 0u) ? vs->last_sample : ((float)pcm_i16[idx - 1u] / 32768.0f);
        float s1 = (idx < sample_count) ? ((float)pcm_i16[idx] / 32768.0f) : s0;
        float val = s0 + (s1 - s0) * frac;
        if (vs->count >= NEXUS_VOICE_RING_CAP) {
            vs->rpos = (vs->rpos + 1u) % NEXUS_VOICE_RING_CAP;
            vs->count--;
        }
        vs->ring[vs->wpos] = val;
        vs->wpos = (vs->wpos + 1u) % NEXUS_VOICE_RING_CAP;
        vs->count++;
    }
    vs->last_sample = (float)pcm_i16[sample_count - 1u] / 32768.0f;
    vs->idle_ticks = 0u;
    SDL_UnlockAudioDevice(a->dev);
}

static void nexus_audio_update(
    NexusNativeAudio *a,
    uintptr_t ctx,
    float (*amb_fn)(uintptr_t, uint32_t),
    uint32_t (*tone_cnt_fn)(uintptr_t),
    float (*tone_fld_fn)(uintptr_t, uint32_t, uint32_t),
    void (*clear_fn)(uintptr_t),
    size_t (*synth_chime_fn)(uintptr_t, float, uint32_t),
    uintptr_t (*buf_ptr_fn)(uintptr_t)
) {
    if (!a || !ctx) return;
    if (!a->enabled || a->muted || a->dev == 0) {
        clear_fn(ctx);
        return;
    }

    float surf = amb_fn(ctx, 0u);
    float wind = amb_fn(ctx, 1u);
    float hearth = amb_fn(ctx, 2u);
    int step_trig = amb_fn(ctx, 3u) > 0.5f;
    int step_mat = (int)amb_fn(ctx, 4u);
    float step_gain = amb_fn(ctx, 5u);
    float step_x = amb_fn(ctx, 6u);
    float step_y = amb_fn(ctx, 7u);
    float step_z = amb_fn(ctx, 8u);
    uint32_t tcnt = tone_cnt_fn(ctx);
    if (tcnt > 4u) tcnt = 4u;

    SDL_LockAudioDevice(a->dev);
    a->target_surf = surf;
    a->target_wind = wind;
    a->target_hearth = hearth;
    if (step_trig) {
        if (step_mat < 0 || step_mat >= NEXUS_FOOTSTEP_MATS) step_mat = 0;
        if (a->footstep_pcm[step_mat] && a->footstep_len[step_mat] > 0) {
            float v = step_gain * 0.28f;
            if (v > 0.32f) v = 0.32f;
            float gl = 0.0f, gr = 0.0f;
            nexus_audio_spatial_gains(a, step_x, step_y, step_z, v, &gl, &gr);
            nexus_audio_trigger_voice_gains_locked(a, a->footstep_pcm[step_mat],
                                                   a->footstep_len[step_mat], 0, gl, gr);
        }
    }
    SDL_UnlockAudioDevice(a->dev);

    for (uint32_t i = 0; i < tcnt; i++) {
        float freq = tone_fld_fn(ctx, i, 0u);
        float dur = tone_fld_fn(ctx, i, 1u);
        float tx = tone_fld_fn(ctx, i, 4u);
        float ty = tone_fld_fn(ctx, i, 5u);
        float tz = tone_fld_fn(ctx, i, 6u);
        float base_vol = tone_fld_fn(ctx, i, 7u) * 0.38f;
        float gl = 0.0f, gr = 0.0f;
        nexus_audio_spatial_gains(a, tx, ty, tz, base_vol, &gl, &gr);
        if (gl + gr < 0.005f) continue;
        size_t n = synth_chime_fn(ctx, freq, NEXUS_AUDIO_SR);
        const float *src = (const float *)buf_ptr_fn(ctx);
        if (n > 0 && src) {
            size_t max_n = (size_t)(dur * (float)NEXUS_AUDIO_SR);
            if (max_n < 1200) max_n = 1200;
            if (max_n < n) n = max_n;
            float *copy = (float *)malloc(n * sizeof(float));
            if (copy) {
                memcpy(copy, src, n * sizeof(float));
                // Short fade-out tail if truncated so there is zero click
                size_t fade = n > 256 ? 256 : n;
                for (size_t k = 0; k < fade; k++) {
                    copy[n - fade + k] *= (float)(fade - k) / (float)fade;
                }
                SDL_LockAudioDevice(a->dev);
                nexus_audio_trigger_voice_gains_locked(a, copy, n, 1, gl, gr);
                SDL_UnlockAudioDevice(a->dev);
            }
        }
    }
    clear_fn(ctx);
}

// Toggle SDL2 microphone capture for live 16kHz spatial voice + 3D avatar lip-sync.
// Returns: 1 = mic active, 0 = mic off/muted, -1 = capture device unavailable.
// Strictly never opens a capture device when `NEXUS_HIDDEN=1`, `NEXUS_MUTE=1`, `--mute`, or `SDL_AUDIODRIVER=dummy`.
static int nexus_audio_toggle_mic(NexusNativeAudio *a) {
    if (!a) return -1;
    if (a->muted) {
        a->mic_enabled = 0;
        a->mic_rms = 0.0f;
        a->mic_rpos = 0u;
        a->mic_wpos = 0u;
        a->mic_count = 0u;
        return 0;
    }
    if (a->mic_enabled && a->mic_dev != 0) {
        SDL_LockAudioDevice(a->mic_dev);
        a->mic_enabled = 0;
        a->mic_rms = 0.0f;
        a->mic_rpos = 0u;
        a->mic_wpos = 0u;
        a->mic_count = 0u;
        SDL_UnlockAudioDevice(a->mic_dev);
        SDL_CloseAudioDevice(a->mic_dev);
        a->mic_dev = 0;
        return 0;
    }
    if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            return -1;
        }
    }
    SDL_AudioSpec want, have;
    memset(&want, 0, sizeof(want));
    want.freq = NEXUS_MIC_SR;
    want.format = AUDIO_F32SYS;
    want.channels = 1;
    want.samples = 320;
    want.callback = nexus_audio_mic_callback;
    want.userdata = a;

    a->mic_rms = 0.0f;
    a->mic_rpos = 0u;
    a->mic_wpos = 0u;
    a->mic_count = 0u;
    a->mic_dev = SDL_OpenAudioDevice(NULL, 1, &want, &have, 0);
    if (a->mic_dev == 0) {
        a->mic_enabled = 0;
        return -1;
    }
    a->mic_enabled = 1;
    SDL_PauseAudioDevice(a->mic_dev, 0);
    return 1;
}

static float nexus_audio_get_mic_level(NexusNativeAudio *a) {
    if (!a || a->muted || !a->mic_enabled || a->mic_dev == 0) return 0.0f;
    SDL_LockAudioDevice(a->mic_dev);
    float lvl = a->mic_rms;
    SDL_UnlockAudioDevice(a->mic_dev);
    return lvl;
}

static void nexus_audio_shutdown(NexusNativeAudio *a) {
    if (!a) return;
    if (a->mic_dev != 0) {
        SDL_LockAudioDevice(a->mic_dev);
        a->mic_enabled = 0;
        a->mic_rms = 0.0f;
        a->mic_rpos = 0u;
        a->mic_wpos = 0u;
        a->mic_count = 0u;
        SDL_UnlockAudioDevice(a->mic_dev);
        SDL_CloseAudioDevice(a->mic_dev);
        a->mic_dev = 0;
    }
    if (a->dev != 0) {
        SDL_LockAudioDevice(a->dev);
        a->muted = 1;
        a->enabled = 0;
        for (int i = 0; i < NEXUS_AUDIO_MAX_VOICES; i++) {
            if (a->voices[i].active && a->voices[i].owns_pcm && a->voices[i].pcm) {
                free((void *)a->voices[i].pcm);
            }
            a->voices[i].active = 0;
            a->voices[i].pcm = NULL;
        }
        for (int s = 0; s < NEXUS_VOICE_MAX_STREAMS; s++) {
            a->voice_streams[s].active = 0;
            a->voice_streams[s].count = 0u;
        }
        SDL_UnlockAudioDevice(a->dev);
        SDL_CloseAudioDevice(a->dev);
        a->dev = 0;
    }
    for (int m = 0; m < NEXUS_FOOTSTEP_MATS; m++) {
        if (a->footstep_pcm[m]) {
            free(a->footstep_pcm[m]);
            a->footstep_pcm[m] = NULL;
        }
        a->footstep_len[m] = 0;
    }
}

#endif // NEXUS_NATIVE_AUDIO_H
