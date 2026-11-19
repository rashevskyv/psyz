#ifndef PSYZ_CD_H
#define PSYZ_CD_H

/**
 * @file cd.h
 * @brief CD-ROM drive emulation endpoints.
 */

#include <psyz/types.h>

#ifdef __cplusplus
extern "C" {
#endif

struct PsyzCdRead {
    unsigned int sector;  /**< disk sector, can be used as a unique file id */
    unsigned int size;    /**< byte count required to be read */
    void* buffer;         /**< buffer to read into, max index is buffer[size-1] */
};

/**
 * @brief Callback invoked when a disk read is triggered
 *
 * @param read Read request describing sector, size and destination buffer
 * @return Bytes read; -1 if not found, unsuccessful or not implemented
 */
typedef int (*PsyzCdReadCB)(struct PsyzCdRead* read);

/**
 * @brief Set path to CUE file, simulating a CD loaded
 *
 * Passing a NULL will unset a previously set disk path.
 *
 * @param diskPath Path to the CUE file, or NULL to unset
 * @return 0 on success, otherwise CUE parsing failed
 */
int Psyz_CdSetDiskPath(const char* diskPath);

/**
 * @brief Simulate CD-ROM drive shell (lid) opening or closing
 *
 * @param is_open Non-zero to open the shell, zero to close it
 */
void Psyz_CdShellOpen(int isOpen);

/**
 * @brief Pull PCM audio samples from the CD as interleaved stereo frames
 *
 * In XA mode, ADPCM sectors are decoded before being returned. CdMix
 * attenuation has already been applied to the output. Called internally from
 * libcd, and typically not used by the user.
 *
 * @param out Output buffer
 * @param num_frames Number of stereo frames requested
 * @return Number of frames read
 */
size_t Psyz_CdPullSamples(short* out, size_t numFrames);

/**
 * @brief Set callback invoked when a disk read is triggered
 *
 * If cb is NULL or returns a negative value, PSY-Z falls back to CD emulation.
 *
 * @param cb Disk read callback, or NULL to clear
 */
void Psyz_CdSetReadCB(PsyzCdReadCB cb);

/**
 * @brief Play a raw PCM file at the next XA read in place of the disk
 *
 * The next CdlReadN or CdlReadS in CdlModeRT streams this file instead of the
 * sectors at CD_pos: signed 16-bit little-endian, mono, 37800 Hz, no header.
 * At its end the stream gives silence, as an XA channel does. One-shot: a
 * new call or NULL drops a file that no read has taken.
 *
 * @param path PCM file, or NULL to clear
 * @return File size in bytes, or -1 if path is NULL or cannot be read
 */
long Psyz_CdSetPcmOverride(const char* path);

/**
 * @brief Play decoded music at the next XA read in place of the disk
 *
 * The next CdlReadN or CdlReadS in CdlModeRT plays pcm instead of the
 * sectors at CD_pos: `frames` s16 stereo frames at PSYZ_SPU_SAMPLE_RATE, no
 * resampling. *ready frames are decoded; a decoder may grow it under
 * Psyz_AudioLock while the music plays. Playback starts at pos. When
 * loop_b > loop_a it jumps from loop_b back to loop_a, with a linear
 * crossfade over the xfade frames before loop_b; else it ends at `frames`
 * and gives silence, as an XA channel does. Pause, volume and mute act as on
 * XA. The caller keeps pcm alive while Psyz_CdMusicUses(pcm) is 1.
 */
void Psyz_CdSetMusic(const short* pcm, const size_t* ready, size_t frames,
                     size_t pos, size_t loop_a, size_t loop_b, size_t xfade);

/** @brief The next XA read keeps the playing music at its position */
void Psyz_CdKeepMusic(void);

/** @brief Play position of pcm in frames, or -1 when it does not play */
long Psyz_CdMusicPos(const short* pcm);

/** @brief 1 while pcm is armed or playing (psyz may read it) */
int Psyz_CdMusicUses(const short* pcm);

#ifdef __cplusplus
}
#endif

#endif
