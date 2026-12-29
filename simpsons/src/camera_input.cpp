// Keep the camera's input cutoff independent of frame rate.
//
// Both camera input handlers multiply the stick by their 60 Hz frame factor
// (+72) and turn speed before comparing it with a fixed 0.02 cutoff. The
// usual vertical speed is 0.03: at 90 FPS it lands on the cutoff, and above
// that even a fully held stick is discarded. Scale the cutoff on short
// frames, leaving the game's turn speeds, limits and 30/60 FPS input intact.
//
// In MnK mode the mouse also drives direct camera rotation with its raw delta
// instead of a virtual right stick. The handlers still run for controllers,
// buttons and keyboard stick binds; the raw delta is injected afterwards
// through the game's own pitch clamp and yaw wrap helpers.

#include "camera_input.h"
#include "cutscene_skip.h"
#include "game_thread.h"
#include "game_ui.h"
#include "guest_memory.h"

#include <chrono>
#include <cmath>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/input/input_system.h>
#include <rex/ppc.h>
#include <rex/ui/overlay_input.h>

REXCVAR_DECLARE(int32_t, camera_deadzone);
REX_EXTERN(__imp__sub_826BBCF8);
REX_EXTERN(sub_826BBCF8);

REX_EXTERN(__imp__sub_8295B510);
REX_EXTERN(__imp__sub_8295C9C0);
REX_EXTERN(sub_8295B510);
REX_EXTERN(sub_8295C9C0);
REX_EXTERN(__imp__sub_82960870);
REX_EXTERN(sub_82960870);
REX_EXTERN(sub_82A2A480);
REX_EXTERN(sub_82960328);

bool FreecamActive();

namespace {

constexpr uint32_t kFrontEndState = 0x82D08C98;
constexpr uint32_t kMenuPaused = 0x82D572DC;
constexpr uint32_t kRotationMetadata = 0x82D572BC;
constexpr double kDegreesPerCount = 0.15;
constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kActorPort = 2032;
// Manual mouse look is a continuous gesture even though mouse reports and
// game frames do not line up. Keep the game's manual-look flag set across
// frames without a report so auto-follow does not toggle on between reports.
// With mnk_camera_autofollow on, a short hold bridges report gaps and hands
// back to the game's auto-follow delay; with it off, native auto-follow stays
// suppressed whenever MnK raw look is active in gameplay.
constexpr auto kRawLookHold = std::chrono::milliseconds(100);

rex::input::InputSystem* g_input = nullptr;
bool g_raw_look_held = false;
std::chrono::steady_clock::time_point g_last_raw_look{};

bool MnkCameraLookActive() {
  return REXCVAR_QUERY(bool, mnk_mode);
}

class FrameInputCutoff {
 public:
  FrameInputCutoff(uint8_t* base, uint32_t camera, uint32_t address)
      : base_(base), address_(address), saved_(simpsons::LoadGuestU32(base, address)) {
    const float factor = simpsons::LoadGuestFloat(base, camera + 72);
    const float cutoff = simpsons::LoadGuestFloat(base, address);
    if (REXCVAR_GET(camera_deadzone) >= 0) {
      // The custom cutoff is applied before the unequal turn speeds below.
      simpsons::StoreGuestFloat(base, address, 0.0f);
    } else if (factor > 0.0f && factor < 1.0f && std::isfinite(cutoff) && cutoff > 0.0f) {
      simpsons::StoreGuestFloat(base, address, cutoff * factor);
    }
  }

  ~FrameInputCutoff() { simpsons::StoreGuestU32(base_, address_, saved_); }

 private:
  uint8_t* base_;
  uint32_t address_, saved_;
};

bool GameplayRawLookAllowed(const uint8_t* base) {
  if (!base || !game_ui::LevelRunning(simpsons::LoadGuestU32(base, kFrontEndState))) {
    return false;
  }
  if (simpsons::LoadGuestU32(base, kMenuPaused) == 1 ||
      g_input->IsMenuPointerActive() || rex::ui::IsOverlayInputActive() ||
      CutscenePlaying() || game_ui::IsOpen()) {
    return false;
  }
  return true;
}

bool RawLookSuppressed(const uint8_t* base) {
  if (!g_input || !MnkCameraLookActive() || !g_input->CanRawLook()) {
    return false;
  }
  if (!REXCVAR_QUERY(bool, mnk_camera_autofollow)) {
    return !FreecamActive() && GameplayRawLookAllowed(base);
  }
  return g_raw_look_held &&
         std::chrono::steady_clock::now() - g_last_raw_look < kRawLookHold;
}

// Both camera handlers ask the actor's input port for its controller slot and
// skip the update when the virtual call fails or returns 6. Keep the pending
// mouse delta for another handler/frame when the same guard rejects it.
bool InputPortReady(PPCContext& ctx, uint8_t* base, uint32_t actor) {
  if (!actor) {
    return false;
  }
  const uint32_t object = actor + kActorPort;
  const uint32_t vtable = simpsons::LoadGuestU32(base, object);
  if (!vtable) {
    return false;
  }
  const uint32_t function = simpsons::LoadGuestU32(base, vtable + 8);
  if (!function) {
    return false;
  }
  uint32_t port = 0;
  return CallGuest(ctx, base, function, {object}, &port) && port != 6;
}

// Keep the first handler's manual-look flag across report gaps while a mouse
// gesture is ongoing; the camera's begin-frame pass clears it each frame.
void KeepManualLookActive(PPCContext& ctx, uint8_t* base, uint32_t camera) {
  if (!RawLookSuppressed(base)) {
    g_raw_look_held = false;
    return;
  }
  if (simpsons::LoadGuestU8(base, camera + 162) != 0)
    return;
  const uint32_t actor = simpsons::LoadGuestU32(base, camera + 268);
  if (!InputPortReady(ctx, base, actor))
    return;
  const uint32_t flags = simpsons::LoadGuestU32(base, camera + 376);
  simpsons::StoreGuestU32(base, camera + 376, flags | 0x20);
}

void InjectRawLook(PPCContext& ctx, uint8_t* base, uint32_t camera, bool alternate) {
  if (!g_input) {
    g_raw_look_held = false;
    return;
  }
  if (FreecamActive()) {
    // The free camera consumes the raw channel while it is active.
    g_raw_look_held = false;
    return;
  }
  if (!MnkCameraLookActive()) {
    // Controller mode is untouched by the raw camera path.
    g_input->TakeRawMouseDelta(nullptr, nullptr);
    g_raw_look_held = false;
    return;
  }
  if (!GameplayRawLookAllowed(base)) {
    g_input->TakeRawMouseDelta(nullptr, nullptr);
    g_raw_look_held = false;
    return;
  }
  if (!g_input->HasRawMouseDelta()) {
    if (!alternate)
      KeepManualLookActive(ctx, base, camera);
    return;
  }
  uint32_t actor = 0;
  if (!alternate) {
    if (simpsons::LoadGuestU8(base, camera + 162) != 0) {
      return;
    }
    actor = simpsons::LoadGuestU32(base, camera + 268);
  } else {
    actor = simpsons::LoadGuestU32(base, camera + 112);
  }
  if (!InputPortReady(ctx, base, actor)) {
    return;
  }

  int64_t dx = 0, dy = 0;
  if (!g_input->TakeRawMouseDelta(&dx, &dy)) {
    return;
  }
  const RawMouseLookDelta angles = RawMouseLookAngles(dx, dy);
  if (angles.pitch == 0.0f && angles.yaw == 0.0f) {
    return;
  }
  if (!alternate) {
    g_raw_look_held = true;
    g_last_raw_look = std::chrono::steady_clock::now();
    // The first handler rotates camera+288 with limits at +116/+112 and
    // records its update metadata after the helper returns.
    const uint32_t pitch_address = ctx.r1.u32 - 16;
    const uint32_t yaw_address = ctx.r1.u32 - 12;
    simpsons::StoreGuestFloat(base, pitch_address, angles.pitch);
    simpsons::StoreGuestFloat(base, yaw_address, angles.yaw);
    PPCContext call{};
    call.r1.u64 = ctx.r1.u64;
    call.r3.u64 = camera + 288;
    call.r4.u64 = pitch_address;
    call.r5.u64 = yaw_address;
    call.r6.u64 = camera + 116;
    call.r7.u64 = camera + 112;
    sub_82A2A480(call, base);

    const uint32_t metadata = simpsons::LoadGuestU32(base, kRotationMetadata);
    simpsons::StoreGuestU32(base, camera + 324, metadata);
    uint32_t flags = simpsons::LoadGuestU32(base, camera + 376);
    if ((call.r3.u32 & 0xFF) || !REXCVAR_QUERY(bool, mnk_camera_autofollow)) {
      flags |= 0x20;
    } else {
      flags &= ~0x20u;
    }
    simpsons::StoreGuestU32(base, camera + 376, flags);
    if (std::fabs(angles.pitch) > 0.0f) {
      simpsons::StoreGuestU32(base, camera + 328, metadata);
    }
  } else {
    // The second handler rotates the pose at camera+120. Its D3DX pitch/yaw
    // angles have the opposite signs from the orbit camera's.
    PPCContext call{};
    call.r1.u64 = ctx.r1.u64;
    call.r3.u64 = camera;
    call.r4.u64 = camera + 120;
    call.f1.f64 = -angles.pitch;
    call.f2.f64 = -angles.yaw;
    sub_82960328(call, base);
  }
}

}  // namespace

// Only these two camera calls use the new setting. Leave movement, aiming,
// menus and other reads of the same stick alone. Keep the guest response
// curve and compare each returned axis before turn speed and frame scaling.
REX_FUNC(sub_826BBCF8) {
  const bool camera = ctx.lr == 0x8295CA5C || ctx.lr == 0x82960904;
  const auto x = ctx.r6.u32, y = ctx.r7.u32;
  __imp__sub_826BBCF8(ctx, base);
  if (!camera)
    return;
  const int percent = REXCVAR_GET(camera_deadzone);
  if (percent < 0)
    return;
  const float cutoff = float(percent) / 100.f;
  for (const auto axis : {x, y}) {
    const float value = simpsons::LoadGuestFloat(base, axis);
    if (!std::isfinite(value) || std::abs(value) <= cutoff)
      simpsons::StoreGuestFloat(base, axis, 0.f);
  }
}

void InitCameraInput(rex::input::InputSystem* input) {
  g_input = input;
  g_raw_look_held = false;
}

RawMouseLookDelta RawMouseLookAngles(int64_t dx, int64_t dy) {
  double sensitivity = REXCVAR_QUERY(double, mnk_sensitivity);
  if (!std::isfinite(sensitivity) || sensitivity == 0.0) {
    sensitivity = 1.0;
  }
  const double radians_per_count = kDegreesPerCount * (kPi / 180.0) * sensitivity;
  const double invert = REXCVAR_QUERY(bool, mnk_invert_y) ? -1.0 : 1.0;
  return {
      static_cast<float>(-static_cast<double>(dy) * radians_per_count * invert),
      static_cast<float>(static_cast<double>(dx) * radians_per_count),
  };
}

// The input handlers run on the simulation thread. Restore the shared tuning
// word before returning so the next camera keeps its own frame factor.
REX_FUNC(sub_8295C9C0) {
  const uint32_t camera = ctx.r3.u32;
  const FrameInputCutoff cutoff(base, camera, 0x82CF8EDC);
  __imp__sub_8295C9C0(ctx, base);
  InjectRawLook(ctx, base, camera, false);
}

REX_FUNC(sub_82960870) {
  const uint32_t camera = ctx.r3.u32;
  const FrameInputCutoff cutoff(base, camera, 0x82CF8F80);
  __imp__sub_82960870(ctx, base);
  InjectRawLook(ctx, base, camera, true);
}

// B510 turns the frame's angle change into an angular-velocity follow-through
// that keeps moving the camera for a while after manual input. Raw mouse
// rotation is applied directly and must stay exactly 1:1, so while a raw-look
// gesture is held take B510's obstruction early-return path (which also clears
// the stored velocities) and restore the bit afterwards for the rest of the
// frame's camera update.
REX_FUNC(sub_8295B510) {
  const uint32_t camera = ctx.r3.u32;
  if (RawLookSuppressed(base)) {
    const uint32_t flags = simpsons::LoadGuestU32(base, camera + 376);
    if ((flags & 0x40u) == 0) {
      simpsons::StoreGuestU32(base, camera + 376, flags | 0x40u);
      __imp__sub_8295B510(ctx, base);
      const uint32_t after = simpsons::LoadGuestU32(base, camera + 376);
      simpsons::StoreGuestU32(base, camera + 376, after & ~0x40u);
      return;
    }
  }
  __imp__sub_8295B510(ctx, base);
}
