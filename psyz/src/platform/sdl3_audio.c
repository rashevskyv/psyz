#include <psyz.h>
#include <psyz/log.h>
#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdio.h>

#define N_CHANNELS 2
#define SAMPLE_SIZE sizeof(short)

int Psyz_AudioSwapLR;  // sotn.ini audio_swap_lr
int Psyz_AudioBalance; // sotn.ini audio_balance
static SDL_AudioStream* sdl_stream;
static SDL_Mutex* mutex;
static Uint64 cb_slowest_ns; // the longest callback, the lock wait included
static Uint64 cb_window_ns;  // the same for Psyz_AudioPerf
static int cb_core = -1;     // Switch: the core of the last callback
#ifdef __SWITCH__
unsigned svcGetCurrentProcessorNumber(void); // libnx switch/kernel/svc.h
#endif
static PsyzAudioTest audio_test; // under the mutex

void Psyz_AudioTest(int channel, int signal, int level_db, int duration_ms) {
    Psyz_AudioLock();
    Psyz_AudioTestStart(&audio_test, channel, signal, level_db, duration_ms,
                        PSYZ_SPU_SAMPLE_RATE);
    Psyz_AudioUnlock();
}

int Psyz_AudioTestPlaying(void) { return Psyz_AudioTestActive(&audio_test); }

// the longest audio callback since the last call, in microseconds
unsigned Psyz_AudioSlowestCallbackUs(void) {
    unsigned us = (unsigned)(cb_slowest_ns / 1000);
    cb_slowest_ns = 0;
    return us;
}

// For perf.log, apart from the maximum above that the CD code reads and clears
void Psyz_AudioPerf(unsigned* slowest_us, int* core) {
    *slowest_us = (unsigned)(cb_window_ns / 1000);
    cb_window_ns = 0;
    *core = cb_core;
}

// Audio callback: SDL pulls audio from the SPU via this callback.
// The audio driver synchronizes the SPU based on the pulled samples.
static void SDLCALL audio_callback(void* userdata, SDL_AudioStream* stream,
                                   int additional_amount, int total_amount) {
    (void)userdata;
    (void)total_amount;
    if (additional_amount <= 0)
        return;

    int num_frames = additional_amount / (N_CHANNELS * SAMPLE_SIZE);
    short buf[4096] = {0};
    Uint64 t0 = SDL_GetTicksNS();
    SDL_LockMutex(mutex);
    while (num_frames > 0) {
        int batch = num_frames;
        if (batch > 2048)
            batch = 2048;
        Psyz_SpuPullSamples(buf, batch);
        if (Psyz_AudioTestActive(&audio_test)) {
            // the hardware test replaces the mix: no swap, balance or volume
            Psyz_AudioTestRender(&audio_test, buf, batch);
        } else {
            if (Psyz_AudioSwapLR) {
                Psyz_AudioSwapLRS16(buf, batch);
            }
            Psyz_AudioBalanceS16(buf, batch, Psyz_AudioBalance);
        }
        SDL_PutAudioStreamData(stream, buf, batch * N_CHANNELS * SAMPLE_SIZE);
        num_frames -= batch;
    }
    t0 = SDL_GetTicksNS() - t0;
    cb_slowest_ns = t0 > cb_slowest_ns ? t0 : cb_slowest_ns;
    cb_window_ns = t0 > cb_window_ns ? t0 : cb_window_ns;
#ifdef __SWITCH__
    cb_core = (int)svcGetCurrentProcessorNumber();
#endif
    SDL_UnlockMutex(mutex);
}

static bool is_audio_init = false;
int Psyz_AudioInit(void) {
    if (is_audio_init) {
        return 0;
    }
    Psyz_SpuInit();
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            ERRORF("failed to init SDL audio: %s", SDL_GetError());
            return -1;
        }
    }

    if (!mutex) {
        mutex = SDL_CreateMutex();
    }
    if (!mutex) {
        ERRORF("failed to create audio mutex: %s", SDL_GetError());
        return -1;
    }

    SDL_AudioSpec spec = {
        .format = SDL_AUDIO_S16,
        .channels = N_CHANNELS,
        .freq = PSYZ_SPU_SAMPLE_RATE,
    };
    sdl_stream = SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_callback, NULL);
    if (!sdl_stream) {
        ERRORF("failed to open audio device: %s", SDL_GetError());
        return -1;
    }

    if (!SDL_ResumeAudioStreamDevice(sdl_stream)) {
        WARNF("failed to resume audio device: %s", SDL_GetError());
    }

    is_audio_init = true;
    {
        SDL_AudioDeviceID dev = SDL_GetAudioStreamDevice(sdl_stream);
        SDL_AudioSpec out = {0};
        int frames = 0;
        const char* name = SDL_GetAudioDeviceName(dev);
        SDL_GetAudioDeviceFormat(dev, &out, &frames);
        INFOF("audio: driver %s, device '%s', %d Hz %d ch, %d frames",
              SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?",
              name ? name : "?", out.freq, out.channels, frames);
    }
    return 0;
}

void Psyz_AudioDestroy(void) {
    if (sdl_stream) {
        SDL_DestroyAudioStream(sdl_stream);
        sdl_stream = NULL;
    }
    // the mutex stays: a music decode thread may hold it while the Switch
    // credits reopen the device (Destroy, then Init)
    is_audio_init = false;
}

void Psyz_AudioLock() {
    if (mutex) {
        SDL_LockMutex(mutex);
    }
}

void Psyz_AudioUnlock() {
    if (mutex) {
        SDL_UnlockMutex(mutex);
    }
}

void Psyz_AudioPause(void) {
    if (sdl_stream) {
        SDL_PauseAudioStreamDevice(sdl_stream);
    }
}

void Psyz_AudioUnpause(void) {
    if (sdl_stream) {
        SDL_ResumeAudioStreamDevice(sdl_stream);
    }
}

int Psyz_AudioIsPaused(void) {
    return !sdl_stream || SDL_AudioStreamDevicePaused(sdl_stream);
}
