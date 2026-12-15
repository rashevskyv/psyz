// The sound of a room: the music stage (volume, muffle, door side) of the CD
// music, and a reverb that adds its wet part to all that is heard there.
// 44100 Hz s16 stereo. All targets at rest, the samples pass unchanged.
#ifndef PSYZ_CDROOM_H
#define PSYZ_CDROOM_H

#include <string.h>

#define CDROOM_ONE 16384   // 1.0; one step a frame = 0.37 s for a whole fade
#define CDROOM_FULL 256    // 1.0 of a target
#define CDROOM_PAN_MAX 127 // positive: the source is on the right
#define CDROOM_PAN_CUT 200 // /256: the far side at full pan loses this
#define CDROOM_LOWPASS 40  // /256, two poles: about 1.2 kHz
#define CDROOM_FEEDBACK 190 // /256
#define CDROOM_DELAYS 2048
// The tail of the comb net is about -13 dB at full level; the wet gain makes
// the full level about as loud as the dry sound, so each step is heard
#define CDROOM_WET 4

// zeroed: full volume, clear, in the middle
typedef struct {
    int cut;      // volume taken away, CDROOM_ONE: silent
    int muffle;   // CDROOM_ONE: all low-passed
    int pan;      // 1/128 steps
    int lp[2][2]; // Q8
} PsyzCdMusic;

// zeroed: off
typedef struct {
    int amount; // wet gain, CDROOM_ONE: 1.0
    unsigned n;
    short comb[2][4][CDROOM_DELAYS];
    short allpass[2][CDROOM_DELAYS];
} PsyzRoomReverb;

// a music stream outside the SPU
typedef struct {
    PsyzCdMusic music;
    PsyzRoomReverb reverb;
} PsyzCdRoom;

static inline int cdroom_clamp(int v) {
    return v > 32767 ? 32767 : v < -32768 ? -32768 : v;
}

// a target of 0..CDROOM_FULL as 0..CDROOM_ONE
static inline int cdroom_goal(int v) {
    v = v < 0 ? 0 : v > CDROOM_FULL ? CDROOM_FULL : v;
    return v * (CDROOM_ONE / CDROOM_FULL);
}

static inline void cdroom_ramp(int* v, int goal) {
    *v += (*v < goal) - (*v > goal);
}

// one frame of the music. volume and muffle: 0..CDROOM_FULL, pan:
// +-CDROOM_PAN_MAX; all are reached in steps. A panned source is heard through
// one door: the stereo input folds to mono as far as it is panned, so the side
// is the same for every instrument.
static inline void cdroom_music(
    PsyzCdMusic* fx, int volume, int muffle, int pan, int* left, int* right) {
    pan = pan > CDROOM_PAN_MAX    ? CDROOM_PAN_MAX
          : pan < -CDROOM_PAN_MAX ? -CDROOM_PAN_MAX
                                  : pan;
    cdroom_ramp(&fx->cut, CDROOM_ONE - cdroom_goal(volume));
    cdroom_ramp(&fx->muffle, cdroom_goal(muffle));
    cdroom_ramp(&fx->pan, pan * 128);
    const int side = fx->pan / 128;
    const int bias = side < 0 ? -side : side;
    const int mid = (*left + *right) / 2;
    int* io[2] = {left, right};
    for (int ch = 0; ch < 2; ch++) {
        const int source = *io[ch] + (mid - *io[ch]) * bias / CDROOM_PAN_MAX;
        // the filter always runs: no jump when the muffle comes in
        fx->lp[ch][0] +=
            (((source * 256) - fx->lp[ch][0]) / 256) * CDROOM_LOWPASS;
        fx->lp[ch][1] +=
            ((fx->lp[ch][0] - fx->lp[ch][1]) / 256) * CDROOM_LOWPASS;
        int out =
            source + (fx->lp[ch][1] / 256 - source) * fx->muffle / CDROOM_ONE;
        out = out * (CDROOM_ONE - fx->cut) / CDROOM_ONE;
        const int far_side = ch == 0 ? side : -side;
        if (far_side > 0) {
            out = out * (256 - far_side * CDROOM_PAN_CUT / CDROOM_PAN_MAX) /
                  256;
        }
        *io[ch] = cdroom_clamp(out);
    }
}

// one frame of the room reverb: adds the wet part of in to *left and *right.
// level 0..CDROOM_FULL is the wet gain, reached in steps. mono: the same wet
// part on both sides.
static inline void cdroom_reverb(PsyzRoomReverb* rv, int level, int mono,
                                 int in_left, int in_right, int* left,
                                 int* right) {
    static const unsigned delays[4] = {1116, 1188, 1277, 1356};
    const int goal = cdroom_goal(level);
    if (!goal && !rv->amount) {
        return;
    }
    cdroom_ramp(&rv->amount, goal);
    const int in[2] = {cdroom_clamp(in_left), cdroom_clamp(in_right)};
    int out[2];
    const unsigned n = rv->n;
    for (int ch = 0; ch < 2; ch++) {
        int wet = 0;
        for (int c = 0; c < 4; c++) {
            short* buf = rv->comb[ch][c];
            const int d = buf[(n - delays[c] - ch * 23) & (CDROOM_DELAYS - 1)];
            buf[n & (CDROOM_DELAYS - 1)] =
                (short)cdroom_clamp(in[ch] / 4 + d * CDROOM_FEEDBACK / 256);
            wet += d;
        }
        wet /= 4;
        const int a =
            rv->allpass[ch][(n - 556 - ch * 23) & (CDROOM_DELAYS - 1)];
        rv->allpass[ch][n & (CDROOM_DELAYS - 1)] =
            (short)cdroom_clamp(wet + a / 2);
        out[ch] = (int)((long long)(a - wet / 2) * rv->amount * CDROOM_WET /
                        CDROOM_ONE);
    }
    if (mono) {
        out[0] = out[1] = (out[0] + out[1]) / 2;
    }
    *left += out[0];
    *right += out[1];
    rv->n++;
    if (!goal && !rv->amount) {
        memset(rv, 0, sizeof(*rv)); // no old tail on the next entry
    }
}

// psyz_spu.c. The targets of this frame: the music stage of the CD input and
// the wet gain of the room reverb over all the SPU output. The two functions
// below apply the same targets to sound outside the SPU.
void Psyz_SpuSetCdRoom(
    int volume, int muffle, int pan, int reverb, int mono);
void Psyz_CdRoomProcess(PsyzCdRoom* fx, short* frames, int count); // music
// sound effects, interleaved float: the room reverb only
void Psyz_RoomReverbF32(
    PsyzRoomReverb* rv, float* samples, int frames, int channels);
// hold the SPU voices and reverb: they fade out and stand still until the
// release, which fades them in; the CD input goes on
void Psyz_SpuSetHold(int hold);
// hold the CD input the same way: no sample is taken while it is held
void Psyz_SpuSetCdHold(int hold);

#define CDROOM_HOLD_RAMP 64 // samples of a hold fade, 1.5 ms: no click

// one frame of a hold fade; the gain of the held input, 64 to 0 (stand still)
static inline int cdroom_hold_gain(int hold, int* ramp) {
    *ramp += hold ? *ramp < CDROOM_HOLD_RAMP : -(*ramp > 0);
    return CDROOM_HOLD_RAMP - *ramp;
}

#endif
