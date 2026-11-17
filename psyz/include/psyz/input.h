#ifndef PSYZ_INPUT_H
#define PSYZ_INPUT_H

/**
 * @file input.h
 * @brief Controller and gamepad input endpoints.
 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Controller identifiers to emulate multiple PS1 controller kinds
 *
 * https://problemkaputt.de/psxspx-controllers-communication-sequence.htm
 */
typedef enum {
    PSYZ_CTRL_ERROR = 0x00,         /**< Failed to set controller param */
    PSYZ_CTRL_QUERY_KIND = 0x00,    /**< Query current kind without changing it */
    PSYZ_CTRL_MOUSE = 0x12,         /**< TODO document buffer format */
    PSYZ_CTRL_DIGITAL_PAD = 0x41,   /**< TODO document buffer format */
    PSYZ_CTRL_ANALOG_STICK = 0x53,  /**< TODO document buffer format */
    PSYZ_CTRL_ANALOG_PAD = 0x73,    /**< TODO document buffer format */
    PSYZ_CTRL_KEYBOARD = 0x96,      /**< TODO document buffer format */
    PSYZ_CTRL_DISCONNECTED = 0xFF,  /**< TODO */
} PsyzControllerKind;

/**
 * @brief Select which controller kind a port emulates
 *
 * Sets the controller kind reported on @p port and @p channel.
 * Defaults to PSYZ_CTRL_DIGITAL_PAD for better compatibility with early games.
 * When the reserved PSYZ_CTRL_QUERY_KIND value is passed, fetch the current
 * controller kind for the specified @p port and @p channel as returned value.
 *
 * @param port Controller port (0 or 1)
 * @param channel Multitap channel (0-3). Currently reserved and unused.
 * @param kind Controller kind to emulate, or PSYZ_CTRL_QUERY_KIND
 * @return Previously selected kind, or PSYZ_CTRL_ERROR on invalid arguments
 */
PsyzControllerKind Psyz_PadsSetKind(
    int port, int channel, PsyzControllerKind kind);

/**
 * Size of the controller receive buffer the BIOS fills on real hardware:
 * byte 0 = status, byte 1 = controller kind, then the per-kind payload.
 * https://problemkaputt.de/psxspx-controllers-and-memory-cards.htm
 */
#define PSYZ_PAD_BUF_LEN 34

/**
 * @brief Retrieve the internal 34-byte controller frame for a port
 *
 * Copies the latest hardware-faithful SIO frame for @p port into @p dst.
 * Direct low-level entrypoint for libetc/libapi. Depending on the backend
 * implementation, triggers an OS poll of gamepad or mapped keyboard.
 *
 * @param port Controller port (0 or 1)
 * @param dst Buffer to write into
 * @param len Buffer length in bytes (at most PSYZ_PAD_BUF_LEN is copied)
 */
void Psyz_PadsGet(int port, char* dst, int len);

/**
 * @brief Set the internal 34-byte controller frame.
 *
 * Called by the platform input backend to store the same frame retrieved with
 * Psyz_PadsGet. It can be used to emulate input as part of automated tests.
 *
 * @param port Controller port (0 or 1)
 * @param src Buffer to write from
 * @param len Buffer length in bytes
 */
void Psyz_PadsSet(int port, const char* src, int len);

/** PS buttons of a pad word: bit b of the libetc pad data (0 L2, 1 R2,
 * 2 L1, 3 R1, 4 Triangle, 5 Circle, 6 Cross, 7 Square, 8 Select, 9 L3,
 * 10 R3, 11 Start, 12 Up, 13 Right, 14 Down, 15 Left). */
#define PSYZ_PAD_BUTTONS 16

/** The host side of a remap: keyboard keys (SDL scancodes) of player 1, or
 * the gamepad buttons and triggers of every gamepad. */
typedef enum {
    PSYZ_INPUT_KEY,
    PSYZ_INPUT_GAMEPAD,
} PsyzInputDevice;

#define PSYZ_INPUT_NONE (-1)    /**< no host input */
#define PSYZ_INPUT_QUERY (-2)   /**< Psyz_PadsMap: read, do not change */
#define PSYZ_INPUT_UNKNOWN (-3) /**< an invalid argument or name */

/**
 * @brief Map a host input to a PS button
 *
 * @param dev Keyboard or gamepad
 * @param bit PS button, 0 .. PSYZ_PAD_BUTTONS - 1
 * @param code Host input code, PSYZ_INPUT_NONE, or PSYZ_INPUT_QUERY
 * @return The previous code, or PSYZ_INPUT_UNKNOWN on invalid arguments
 */
int Psyz_PadsMap(PsyzInputDevice dev, int bit, int code);

/** @brief The default map: keyboard and gamepad buttons by position. */
void Psyz_PadsMapReset(void);

/**
 * @brief A host input held now, for a remap page
 * @return The lowest code held on @p dev (any gamepad), or PSYZ_INPUT_NONE
 */
int Psyz_PadsHeld(PsyzInputDevice dev);

/**
 * @brief The name of a host input code
 *
 * Keys: the SDL scancode name ("X", "Return", "Left Shift"). Gamepad: the
 * SDL button name by position ("a" bottom, "b" right, "x" left, "y" top,
 * "leftshoulder", "lefttrigger", "dpup", ...). "none" for PSYZ_INPUT_NONE,
 * "#<code>" for a code without a name.
 */
const char* Psyz_PadsInputName(PsyzInputDevice dev, int code);

/** @brief The code of a Psyz_PadsInputName name, or PSYZ_INPUT_UNKNOWN */
int Psyz_PadsInputFromName(PsyzInputDevice dev, const char* name);

/** The maker family of a gamepad, for the button marks a game shows. */
typedef enum {
    PSYZ_PAD_FAMILY_NONE, /**< no gamepad seen yet */
    PSYZ_PAD_FAMILY_PLAYSTATION,
    PSYZ_PAD_FAMILY_XBOX, /**< also generic and unknown gamepads */
    PSYZ_PAD_FAMILY_NINTENDO,
} PsyzPadFamily;

/**
 * @brief The family of the gamepad in use
 *
 * The gamepad that gave the last input; a gamepad counts from its
 * connection. Keyboard input keeps the last family.
 */
PsyzPadFamily Psyz_PadsFamily(void);

#ifdef __cplusplus
}
#endif

#endif
