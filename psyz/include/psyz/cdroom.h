// "Heard in a small room": low-pass, reverb, lower volume and side position for
// the CD music. 44100 Hz s16 stereo. Off, the samples pass unchanged.
#ifndef PSYZ_CDROOM_H
#define PSYZ_CDROOM_H

#include <string.h>

#define CDROOM_ONE 16384   // amount 1.0; one step a frame = 0.37 s fade
#define CDROOM_FULL 256    // the level of the whole effect
#define CDROOM_PAN_MAX 127 // positive: the source is on the right
#define CDROOM_PAN_CUT 200 // /256: the far side at full pan loses this
#define CDROOM_LOWPASS 40  // /256, two poles: about 1.2 kHz
#define CDROOM_DRY 150     // /256
#define CDROOM_WET 100     // /256
#define CDROOM_FEEDBACK 190 // /256
#define CDROOM_DELAYS 2048

typedef struct {
    int amount, pan; // the current values; pan in 1/128 steps
    unsigned n;
    int lp[2][2]; // Q8
    short comb[2][4][CDROOM_DELAYS];
    short allpass[2][CDROOM_DELAYS];
} PsyzCdRoom;

static inline int cdroom_clamp(int v) {
    return v > 32767 ? 32767 : v < -32768 ? -32768 : v;
}

// one frame: level (0 off, CDROOM_FULL all the room) and pan are the targets,
// both are reached in steps. A panned source is heard through one door: the
// stereo input folds to mono as far as it is panned, so the side is the same
// for every instrument.
static inline void cdroom_step(
    PsyzCdRoom* fx, int level, int pan, int* left, int* right) {
    static const unsigned delays[4] = {1116, 1188, 1277, 1356};
    int target;
    if (!level && !fx->amount) {
        return;
    }
    level = level > CDROOM_FULL ? CDROOM_FULL : level;
    if (pan > CDROOM_PAN_MAX) {
        pan = CDROOM_PAN_MAX;
    } else if (pan < -CDROOM_PAN_MAX) {
        pan = -CDROOM_PAN_MAX;
    }
    target = pan * 128;
    if (!fx->amount) {
        fx->pan = target; // the fade in covers the first position
    }
    if (level) { // the side holds while the effect fades out
        fx->pan += (fx->pan < target) - (fx->pan > target);
    }
    const int goal = level * (CDROOM_ONE / CDROOM_FULL);
    fx->amount += (fx->amount < goal) - (fx->amount > goal);
    const int side = fx->pan / 128;
    const int bias = side < 0 ? -side : side;
    const int mid = (*left + *right) / 2;
    int* io[2] = {left, right};
    for (int ch = 0; ch < 2; ch++) {
        const int in = *io[ch];
        const int source = in + (mid - in) * bias / CDROOM_PAN_MAX;
        const unsigned n = fx->n;
        fx->lp[ch][0] +=
            (((source * 256) - fx->lp[ch][0]) / 256) * CDROOM_LOWPASS;
        fx->lp[ch][1] +=
            ((fx->lp[ch][0] - fx->lp[ch][1]) / 256) * CDROOM_LOWPASS;
        const int s = fx->lp[ch][1] / 256;
        int wet = 0;
        for (int c = 0; c < 4; c++) {
            short* buf = fx->comb[ch][c];
            const int d =
                buf[(n - delays[c] - ch * 23) & (CDROOM_DELAYS - 1)];
            buf[n & (CDROOM_DELAYS - 1)] =
                (short)cdroom_clamp(s / 4 + d * CDROOM_FEEDBACK / 256);
            wet += d;
        }
        wet /= 4;
        const int a =
            fx->allpass[ch][(n - 556 - ch * 23) & (CDROOM_DELAYS - 1)];
        fx->allpass[ch][n & (CDROOM_DELAYS - 1)] =
            (short)cdroom_clamp(wet + a / 2);
        int out = (s * CDROOM_DRY + (a - wet / 2) * CDROOM_WET) / 256;
        const int far_side = ch == 0 ? side : -side;
        if (far_side > 0) {
            out = out * (256 - far_side * CDROOM_PAN_CUT / CDROOM_PAN_MAX) /
                  256;
        }
        out = cdroom_clamp(out);
        *io[ch] = in + (out - in) * fx->amount / CDROOM_ONE;
    }
    fx->n++;
    if (!level && !fx->amount) {
        memset(fx, 0, sizeof(*fx)); // no old tail on the next entry
    }
}

// psyz_spu.c. The targets for the CD input of the SPU; Psyz_CdRoomProcess
// applies the same targets to a music stream outside the SPU.
void Psyz_SpuSetCdRoom(int level, int pan);
void Psyz_CdRoomProcess(PsyzCdRoom* fx, short* frames, int count);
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
