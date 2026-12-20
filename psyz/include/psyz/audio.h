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

#ifdef __cplusplus
}
#endif

#endif
