#pragma once

#include <cstdint>

namespace rex::input {
class InputSystem;
}

// Direct mouse look for gameplay and the free camera.
void InitCameraInput(rex::input::InputSystem* input);

// Mouse movement in counts since the last read, converted to camera rotation
// in radians for the orbit camera: positive horizontal motion turns right
// (adds yaw) and vertical motion looks up (adds pitch for upward movement).
// mnk_invert_y flips the vertical sign. Pose cameras using the game's D3DX
// yaw/pitch convention (the alternate camera and free camera) negate both.
struct RawMouseLookDelta {
  float pitch = 0.0f;
  float yaw = 0.0f;
};
RawMouseLookDelta RawMouseLookAngles(int64_t dx, int64_t dy);
