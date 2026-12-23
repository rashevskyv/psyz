#ifndef PSYZ_OVERLAY_H
#define PSYZ_OVERLAY_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Generic overlay callbacks - platform-independent
// These work with any PSY-Z graphics backend.

// Called before the end of each frame, after the game has rendered.
// Use this to prepare overlay content (e.g., ImGui::NewFrame, ImGui::Render)
typedef void (*PsyzOverlayFrameCB)(void);

// Called when the graphics subsystem is shutting down.
// Use this to clean up overlay resources.
typedef void (*PsyzOverlayDestroyCB)(void);

// Register the frame start callback.
// Returns the previous callback, or NULL if none was set.
PsyzOverlayFrameCB Psyz_OverlayFrameCB(PsyzOverlayFrameCB cb);

// Called after the game picture is on the window and before the late screen
// (Psyz_VideoSetLateScreen): what it draws covers the game and lies under the
// late primitives. The window framebuffer is bound; the callback must leave
// the graphics state as it was. OpenGL backend only.
typedef void (*PsyzUnderlayCB)(int win_w, int win_h);
void Psyz_UnderlayCB(PsyzUnderlayCB cb);

// Asked before the game picture is drawn: true says that the underlay callback
// of this present paints the whole window opaque, so the picture below is left
// out. OpenGL backend only.
typedef bool (*PsyzUnderlayCoversCB)(int win_w, int win_h);
void Psyz_UnderlayCoversCB(PsyzUnderlayCoversCB cb);

// Register the destroy callback.
// Returns the previous callback, or NULL if none was set.
PsyzOverlayDestroyCB Psyz_OverlayDestroyCB(PsyzOverlayDestroyCB cb);

#ifdef __cplusplus
}
#endif

#endif // PSYZ_OVERLAY_H
