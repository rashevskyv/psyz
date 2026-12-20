#ifndef PSYZ_AUDIO_H
#define PSYZ_AUDIO_H

/**
 * @file audio.h
 * @brief Host audio subsystem backend endpoints.
 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the audio subsystem
 *
 * Opens the host audio device and the SPU mixer. Idempotent.
 *
 * @return 0 on success, -1 on failure
 */
int Psyz_AudioInit(void);

/**
 * @brief Shut down the audio subsystem and release its resources
 *
 * Typically used to undo the audio subsystem init for audio offline rendering.
 */
void Psyz_AudioDestroy(void);

/**
 * @brief Pause the host audio device so it stops pulling samples from the SPU
 *
 * Psyz_AudioUnpause must be called to resume.
 */
void Psyz_AudioPause(void);

/**
 * @brief Resume audio playback after Psyz_AudioPause
 */
void Psyz_AudioUnpause(void);

/**
 * @brief Acquire the audio mutex
 *
 * Intended for tests and offline rendering that need to suspend the SDL audio
 * callback while pulling samples directly. Must be paired with
 * Psyz_AudioUnlock.
 */
void Psyz_AudioLock(void);

/**
 * @brief Release the audio mutex acquired with Psyz_AudioLock
 */
void Psyz_AudioUnlock(void);

/**
 * @brief Output frames the SPU has mixed so far: the audio clock
 *
 * It stops while the audio device is paused. For start-latency logs.
 */
unsigned Psyz_SpuTicks(void);

/**
 * @brief Diagnostic: nonzero swaps left and right in the final output
 *
 * Read on every audio callback, so it can change at any time.
 */
extern int Psyz_AudioSwapLR;

/**
 * @brief Swap the left and right sample of each frame of an interleaved
 * stereo S16 buffer
 */
static inline void Psyz_AudioSwapLRS16(short* buf, int frames) {
    for (int i = 0; i < frames; i++) {
        short l = buf[2 * i];
        buf[2 * i] = buf[2 * i + 1];
        buf[2 * i + 1] = l;
    }
}

/** Same for an interleaved stereo float buffer. */
static inline void Psyz_AudioSwapLRF32(float* buf, int frames) {
    for (int i = 0; i < frames; i++) {
        float l = buf[2 * i];
        buf[2 * i] = buf[2 * i + 1];
        buf[2 * i + 1] = l;
    }
}

/**
 * @brief sotn.ini sfx_volume, 0..100 percent: the gain of the SPU voices and
 * their SPU reverb, before the CD input is mixed (psyz_spu.c)
 *
 * Read on every SPU frame, so it can change at any time.
 */
extern int Psyz_AudioSfxVolume;

/**
 * @brief sotn.ini audio_balance, -50..50: positive favours the right output
 * channel, negative the left. Applied after the swap of Psyz_AudioSwapLR, so
 * it acts on the physical output channel.
 */
extern int Psyz_AudioBalance;

/** v scaled by percent, which is clamped to 0..100 */
static inline int Psyz_AudioPercent(int v, int percent) {
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    return v * percent / 100;
}

/**
 * @brief The output gains of audio_balance b in Q12 (4096 is 0 dB)
 *
 * The favoured channel gets +6 * |b| / 50 dB, in 0.6 dB steps of 5; the other
 * channel stays at 0 dB.
 */
static inline void Psyz_AudioBalanceGains(int b, int* left, int* right) {
    // round(4096 * 10^(0.03 * k)): 0.6 dB * k
    static const int boost[11] = {4096, 4389, 4703, 5039, 5400, 5786,
                                  6200, 6643, 7118, 7627, 8173};
    int k = (b < 0 ? -b : b) / 5;
    k = k > 10 ? 10 : k;
    *left = b < 0 ? boost[k] : 4096;
    *right = b > 0 ? boost[k] : 4096;
}

/** Apply audio_balance b to an interleaved stereo S16 buffer, clamped. */
static inline void Psyz_AudioBalanceS16(short* buf, int frames, int b) {
    int gain[2];
    Psyz_AudioBalanceGains(b, &gain[0], &gain[1]);
    const int ch = b > 0; // only the favoured channel changes
    if (gain[ch] == 4096) {
        return;
    }
    for (int i = 0; i < frames; i++) {
        int v = buf[2 * i + ch] * gain[ch] / 4096;
        buf[2 * i + ch] = (short)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

/** Same for an interleaved stereo float buffer, clamped to -1..1. */
static inline void Psyz_AudioBalanceF32(float* buf, int frames, int b) {
    int gain[2];
    Psyz_AudioBalanceGains(b, &gain[0], &gain[1]);
    const int ch = b > 0;
    if (gain[ch] == 4096) {
        return;
    }
    const float g = gain[ch] / 4096.0f;
    for (int i = 0; i < frames; i++) {
        float v = buf[2 * i + ch] * g;
        buf[2 * i + ch] = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v;
    }
}

#ifdef __cplusplus
}
#endif

#endif
