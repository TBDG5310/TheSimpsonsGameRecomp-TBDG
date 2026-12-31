// Exercise the actual recompiled camera handlers and their rotation helpers.
// The test supplies controller axes and raw mouse counts, then checks the
// resulting camera pose and metadata through the production input hooks.
#include "simpsons_init.h"
#include "camera_input.h"
#include "cutscene_skip.h"
#include "game_thread.h"
#include "game_ui.h"
#include "guest_memory.h"
#include "guest_memory_fixture.h"

#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <thread>

#include <rex/cvar.h>
#include <rex/input/input_system.h>
#include <rex/ppc.h>
#include <rex/ui/overlay_input.h>

namespace {
constexpr uint32_t kCamera = 0x20000;
constexpr uint32_t kActor = 0x10000;
constexpr uint32_t kSecondCamera = 0x22000;
constexpr uint32_t kSecondActor = 0x12000;
constexpr uint32_t kVtable = 0x4000;
constexpr uint32_t kStack = 0x800000;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr double kPi = 3.14159265358979323846;
constexpr double kDegreesPerCount = 0.15;
constexpr uint32_t kMenuPaused = 0x82D572DC;
constexpr uint32_t kMetadata = 0xA1B2C3D4;
constexpr uint32_t kAbsentMetadata = 0xDEADBEEF;

float axis_x, axis_y;
uint32_t port_value;
uint32_t second_port_value;
int32_t test_mnk_user_index;
bool throw_input;

int64_t raw_dx, raw_dy;
bool menu_pointer_active;
bool fake_freecam, fake_cutscene, fake_overlay, fake_game_ui_open;
double test_sensitivity;
bool test_mnk_mode;
bool test_direct_mouse_camera;
bool test_camera_autofollow;
bool test_invert_y;
bool test_dc38_mutate;

void Require(bool value, const char* message) {
  if (!value)
    throw std::runtime_error(message);
}
bool Near(double value, double expected, double tolerance = 1e-6) {
  return std::isfinite(value) && std::fabs(value - expected) <= tolerance;
}
double Radians(double counts) {
  return counts * kDegreesPerCount * kPi / 180.0;
}
double WrapYaw(double yaw) {
  yaw = std::fmod(yaw, 2.0 * kPi);
  if (yaw < 0.0)
    yaw += 2.0 * kPi;
  return yaw;
}
RawMouseLookDelta ModeLook(int64_t dx, int64_t dy, bool alternate) {
  RawMouseLookDelta look = RawMouseLookAngles(dx, dy);
  if (alternate) {
    look.pitch = -look.pitch;
    look.yaw = -look.yaw;
  }
  return look;
}
}  // namespace

namespace rex::runtime {
PPCFunc* ResolveIndirectFunction(uint32_t) {
  throw std::runtime_error("Unexpected indirect call in camera input");
}
}  // namespace rex::runtime

namespace rex::input {
bool InputSystem::TakeRawMouseDelta(int64_t* dx, int64_t* dy) {
  const bool any = raw_dx != 0 || raw_dy != 0;
  if (dx)
    *dx = raw_dx;
  if (dy)
    *dy = raw_dy;
  raw_dx = raw_dy = 0;
  return any;
}
bool InputSystem::HasRawMouseDelta() {
  return raw_dx != 0 || raw_dy != 0;
}
bool InputSystem::IsMenuPointerActive() const {
  return menu_pointer_active;
}
bool InputSystem::CanRawLook() const {
  return test_mnk_mode && test_direct_mouse_camera;
}
}  // namespace rex::input

namespace rex::cvar {
template <>
double Query<double>(std::string_view name) {
  if (name == "mnk_sensitivity")
    return test_sensitivity;
  Require(false, "Unexpected double cvar");
  return 0.0;
}
template <>
bool Query<bool>(std::string_view name) {
  if (name == "mnk_invert_y")
    return test_invert_y;
  if (name == "mnk_mode")
    return test_mnk_mode;
  if (name == "mnk_direct_mouse_camera")
    return test_direct_mouse_camera;
  if (name == "mnk_camera_autofollow")
    return test_camera_autofollow;
  Require(false, "Unexpected bool cvar");
  return false;
}
template <>
int32_t Query<int32_t>(std::string_view name) {
  if (name == "mnk_user_index")
    return test_mnk_user_index;
  Require(false, "Unexpected int32 cvar");
  return 0;
}
}  // namespace rex::cvar

namespace rex::ui {
bool IsOverlayInputActive() {
  return fake_overlay;
}
}  // namespace rex::ui

namespace game_ui {
bool IsOpen() {
  return fake_game_ui_open;
}
}  // namespace game_ui

bool FreecamActive() {
  return fake_freecam;
}
bool CutscenePlaying() {
  return fake_cutscene;
}

void Port(PPCContext& ctx, uint8_t*) {
  ctx.r3.u64 = ctx.r3.u32 == kSecondActor + 2032 ? second_port_value : port_value;
}

extern "C" void __imp__sub_8295B510(PPCContext& ctx, uint8_t* base) {
  const uint32_t camera = ctx.r3.u32;
  if ((simpsons::LoadGuestU32(base, camera + 376) & 0x40u) == 0) {
    // The original adds angular follow-through from the frame's angle change.
    const float yaw = simpsons::LoadGuestFloat(base, camera + 296);
    simpsons::StoreGuestFloat(base, camera + 296, yaw + 0.125f);
  }
}
extern "C" void __imp__sub_8295DC38(PPCContext& ctx, uint8_t* base) {
  if (!test_dc38_mutate)
    return;
  const uint32_t camera = ctx.r3.u32;
  const float pitch = simpsons::LoadGuestFloat(base, camera + 292);
  simpsons::StoreGuestFloat(base, camera + 292, pitch - 0.5f);
}
extern "C" void __imp__sub_8295C108(PPCContext&, uint8_t*) {}

void CallB510At(uint8_t* base, uint32_t camera) {
  PPCContext ctx{};
  ctx.r3.u32 = camera;
  sub_8295B510(ctx, base);
}
void CallB510(uint8_t* base) {
  CallB510At(base, kCamera);
}
void CallDC38At(uint8_t* base, uint32_t camera) {
  PPCContext ctx{};
  ctx.r3.u32 = camera;
  sub_8295DC38(ctx, base);
}

bool CallGuest(PPCContext&, uint8_t* base, uint32_t address,
               std::initializer_list<uint32_t> args, uint32_t* result, double*) {
  PPCFunc* function = nullptr;
  if (address >= uint32_t(REX_CODE_BASE) &&
      address < uint32_t(REX_CODE_BASE + REX_CODE_SIZE + REX_THUNK_RESERVE_SIZE)) {
    function = REX_LOOKUP_FUNC(base, address);
  }
  if (!function)
    return false;
  PPCContext call{};
  if (args.size())
    call.r3.u64 = *args.begin();
  function(call, base);
  if (result)
    *result = call.r3.u32;
  return true;
}

int32_t& FLAGS_camera_deadzone_storage_() {
  static int32_t value = -1;
  return value;
}

REX_FUNC(__imp__sub_826BBCF8) {
  Require((ctx.r4.u32 == port_value || ctx.r4.u32 == second_port_value) && ctx.r5.u32 == 1,
          "Wrong controller or stick");
  if (throw_input)
    throw std::runtime_error("Controller read interrupted");
  simpsons::StoreGuestFloat(base, ctx.r6.u32, axis_x);
  simpsons::StoreGuestFloat(base, ctx.r7.u32, axis_y);
}
REX_FUNC(sub_82A1AA38) {
  ctx.r3.u64 = 0;
}
REX_FUNC(sub_82A1AAA8) {
  ctx.r3.u64 = 0;
}

namespace {

struct CameraConfig {
  float factor = 1.0f;
  float x_scale = 0.06f;
  float y_scale = 0.03f;
  float lower = -1.0f;
  float upper = 1.0f;
  float pitch = 0.0f;
  float yaw = 0.0f;
  bool actor = true;
};

struct CameraState {
  uint32_t pitch, yaw, flags;
  bool operator==(const CameraState&) const = default;
};

uint32_t RotationOffset(bool alternate, uint32_t camera = kCamera) {
  return camera + (alternate ? 120 : 288);
}

CameraState ReadState(uint8_t* base, bool alternate, uint32_t camera = kCamera) {
  const uint32_t rot = RotationOffset(alternate, camera);
  return {
      std::bit_cast<uint32_t>(simpsons::LoadGuestFloat(base, rot + 4)),
      std::bit_cast<uint32_t>(simpsons::LoadGuestFloat(base, rot + 8)),
      simpsons::LoadGuestU32(base, camera + 376),
  };
}

float CameraPitch(uint8_t* base, bool alternate, uint32_t camera = kCamera) {
  return simpsons::LoadGuestFloat(base, RotationOffset(alternate, camera) + 4);
}
float CameraYaw(uint8_t* base, bool alternate, uint32_t camera = kCamera) {
  return simpsons::LoadGuestFloat(base, RotationOffset(alternate, camera) + 8);
}

void PrepareFixture(uint8_t* base) {
  simpsons::StoreGuestFloat(base, 0x821DD0D8, 0.0f);
  simpsons::StoreGuestFloat(base, 0x821DD110, -1.0f);
  simpsons::StoreGuestFloat(base, 0x821DD1C8, kTwoPi);
  simpsons::StoreGuestFloat(base, 0x82061920, 2.0f);
  simpsons::StoreGuestFloat(base, 0x82CF8ED0, 1.0f);
  simpsons::StoreGuestFloat(base, 0x82CF8EDC, 0.02f);
  simpsons::StoreGuestFloat(base, 0x82CF8F80, 0.02f);
  simpsons::StoreGuestU32(base, 0x82D08DAC, kActor);
  simpsons::StoreGuestU32(base, 0x82D08C98, 9);
  simpsons::StoreGuestU32(base, kMenuPaused, 0);
  simpsons::StoreGuestU32(base, 0x82D572BC, kMetadata);
  simpsons::StoreGuestU32(base, kActor + 2032, kVtable);
  simpsons::StoreGuestU32(base, kSecondActor + 2032, kVtable);
  simpsons::StoreGuestU32(base, kVtable + 8, uint32_t(REX_CODE_BASE));
  REX_LOOKUP_FUNC(base, REX_CODE_BASE) = Port;
}

void ResetControlState(uint8_t* base, uint32_t port = 0) {
  axis_x = axis_y = 0;
  raw_dx = raw_dy = 0;
  menu_pointer_active = false;
  fake_freecam = fake_cutscene = fake_overlay = fake_game_ui_open = false;
  test_sensitivity = 1.0;
  test_mnk_mode = true;
  test_direct_mouse_camera = true;
  test_camera_autofollow = true;
  test_invert_y = false;
  test_dc38_mutate = false;
  test_mnk_user_index = 0;
  FLAGS_camera_deadzone_storage_() = -1;
  throw_input = false;
  port_value = port;
  second_port_value = 1;
  InitCameraInput(reinterpret_cast<rex::input::InputSystem*>(uintptr_t{1}));
  simpsons::StoreGuestU32(base, 0x82D08C98, 9);
  simpsons::StoreGuestU32(base, kMenuPaused, 0);
  simpsons::StoreGuestU32(base, 0x82D572BC, kMetadata);
  simpsons::StoreGuestU32(base, 0x82CF8EE0, 2000);
}

void SetupCameraAt(uint8_t* base, uint32_t camera, uint32_t actor, bool alternate,
                   const CameraConfig& config = {}) {
  std::memset(base + camera, 0, 512);
  simpsons::StoreGuestFloat(base, camera + 72, config.factor);
  if (!alternate) {
    simpsons::StoreGuestU32(base, camera + 268, config.actor ? actor : 0);
    simpsons::StoreGuestFloat(base, camera + 120, config.x_scale);
    simpsons::StoreGuestFloat(base, camera + 124, config.y_scale);
    simpsons::StoreGuestFloat(base, camera + 112, config.upper);
    simpsons::StoreGuestFloat(base, camera + 116, config.lower);
    simpsons::StoreGuestFloat(base, camera + 288 + 4, config.pitch);
    simpsons::StoreGuestFloat(base, camera + 288 + 8, config.yaw);
  } else {
    simpsons::StoreGuestU32(base, camera + 112, config.actor ? actor : 0);
    simpsons::StoreGuestFloat(base, camera + 100, config.x_scale);
    simpsons::StoreGuestFloat(base, camera + 96, config.y_scale);
    simpsons::StoreGuestFloat(base, camera + 92, config.lower);
    simpsons::StoreGuestFloat(base, camera + 88, 2.0f - config.upper);
    simpsons::StoreGuestFloat(base, camera + 120 + 4, config.pitch);
    simpsons::StoreGuestFloat(base, camera + 120 + 8, config.yaw);
  }
  simpsons::StoreGuestU32(base, camera + 324, 0);
  simpsons::StoreGuestU32(base, camera + 328, kAbsentMetadata);
  simpsons::StoreGuestU32(base, camera + 376, 0);
}

void SetupCamera(uint8_t* base, bool alternate, const CameraConfig& config = {}) {
  SetupCameraAt(base, kCamera, kActor, alternate, config);
}

void CallHandlerAt(uint8_t* base, uint32_t camera, bool alternate, bool hooked) {
  PPCContext ctx{};
  ctx.r1.u32 = kStack;
  ctx.r3.u32 = camera;
  ctx.r29.u64 = 0x1234567890abcdefull;
  PPCFunc* function = hooked ? (alternate ? sub_82960870 : sub_8295C9C0)
                             : (alternate ? __imp__sub_82960870 : __imp__sub_8295C9C0);
  function(ctx, base);
  Require(ctx.r1.u32 == kStack && ctx.r29.u64 == 0x1234567890abcdefull,
          "Camera handler did not restore its registers");
}

void CallHandler(uint8_t* base, bool alternate, bool hooked) {
  CallHandlerAt(base, kCamera, alternate, hooked);
}

void CheckCutoffs(uint8_t* base) {
  Require(simpsons::LoadGuestU32(base, 0x82CF8EDC) == std::bit_cast<uint32_t>(0.02f),
          "First camera cutoff leaked");
  Require(simpsons::LoadGuestU32(base, 0x82CF8F80) == std::bit_cast<uint32_t>(0.02f),
          "Second camera cutoff leaked");
}

CameraState RunOnce(uint8_t* base, bool alternate, bool hooked, float factor, float ax, float ay) {
  CameraConfig config;
  config.factor = factor;
  SetupCamera(base, alternate, config);
  axis_x = ax;
  axis_y = ay;
  raw_dx = raw_dy = 0;
  CallHandler(base, alternate, hooked);
  CheckCutoffs(base);
  return ReadState(base, alternate);
}

void CheckCutoffFix(uint8_t* base, unsigned& checks) {
  for (bool alternate : {false, true}) {
    for (uint32_t port : {0u, 1u}) {
      for (float factor : {1.0f, 2.0f, 4.0f}) {
        for (float axis : {-.8f, -.5f, 0.0f, .5f, .8f, 1.0f}) {
          ResetControlState(base, port);
          const auto before = RunOnce(base, alternate, false, factor, axis, axis);
          ResetControlState(base, port);
          const auto after = RunOnce(base, alternate, true, factor, axis, axis);
          Require(before == after, "Input changed at 60 FPS or below");
          ++checks;
        }
      }
      // At these short frame factors the shipped code rejects a fully held
      // vertical stick. Keep the requested rotation proportional to time.
      for (float fps : {90.0f, 120.0f, 144.0f, 165.0f, 180.0f, 240.0f, 1000.0f}) {
        const float factor = 60.0f / fps;
        for (float axis : {-.8f, .8f, -1.0f, 1.0f}) {
          ResetControlState(base, port);
          const float expected = axis * .03f * factor;
          const auto after = RunOnce(base, alternate, true, factor, 0, axis);
          Require(after.yaw == 0, "Vertical input leaked into yaw");
          Require(Near(std::fabs(std::bit_cast<float>(after.pitch)), std::fabs(expected), 1e-7),
                  "Camera input changed the requested turn speed");
          ++checks;
        }
      }
      ResetControlState(base, port);
      const auto before = RunOnce(base, alternate, false, .25f, 0, 1);
      Require(std::bit_cast<float>(before.pitch) == 0.0f && std::bit_cast<float>(before.yaw) == 0.0f,
              "The original high-FPS failure was not reproduced");
      ResetControlState(base, port);
      const auto fixed = RunOnce(base, alternate, true, .25f, 0, 1);
      Require(std::fabs(std::bit_cast<float>(fixed.pitch)) > 0,
              "Vertical camera input disappeared on a short frame");
      ResetControlState(base, port);
      const auto drift = RunOnce(base, alternate, true, .25f, .1f, .1f);
      Require(std::bit_cast<float>(drift.pitch) == 0.0f &&
                  std::bit_cast<float>(drift.yaw) == 0.0f,
              "Small stick drift should remain filtered");
      checks += 3;

      auto& deadzone = FLAGS_camera_deadzone_storage_();
      deadzone = 15;
      for (float factor : {.25f, 1.f, 2.f}) {
        for (float sign : {-1.f, 1.f}) {
          ResetControlState(base, port);
          deadzone = 15;
          const auto inside = RunOnce(base, alternate, true, factor, sign * .15f, sign * .15f);
          Require(std::bit_cast<float>(inside.pitch) == 0.0f &&
                      std::bit_cast<float>(inside.yaw) == 0.0f,
                  "Camera moved inside custom deadzone");
          const auto x = RunOnce(base, alternate, true, factor, sign * .16f, sign * .14f);
          const auto y = RunOnce(base, alternate, true, factor, sign * .14f, sign * .16f);
          const double deadzone_yaw =
              std::remainder(std::bit_cast<float>(x.yaw), 2.0 * kPi);
          Require(std::bit_cast<float>(x.pitch) == 0.0f &&
                      std::abs(std::abs(deadzone_yaw) - .16 * .06 * factor) < 1e-5,
                  "Horizontal deadzone or turn speed incorrect");
          Require(std::bit_cast<float>(y.yaw) == 0.0f &&
                      std::abs(std::abs(std::bit_cast<float>(y.pitch)) - .16f * .03f * factor) < 1e-7f,
                  "Vertical deadzone or turn speed incorrect");
          checks += 3;
        }
      }
      ResetControlState(base, port);
      deadzone = 0;
      PPCContext read{};
      read.r4.u32 = port;
      read.r5.u32 = 1;
      read.r6.u32 = 0x6000;
      read.r7.u32 = 0x6004;
      axis_x = axis_y = .02f;
      sub_826BBCF8(read, base);
      Require(simpsons::LoadGuestFloat(base, 0x6000) == .02f &&
              simpsons::LoadGuestFloat(base, 0x6004) == .02f, "Non-camera read changed");
      const auto zero = RunOnce(base, alternate, true, .25f, 0.f, 0.f);
      Require(std::bit_cast<float>(zero.pitch) == 0.0f &&
                  std::bit_cast<float>(zero.yaw) == 0.0f,
              "Zero input moved");
      const auto tiny = RunOnce(base, alternate, true, .25f, .01f, .01f);
      Require(std::bit_cast<float>(tiny.pitch) != 0.0f || std::bit_cast<float>(tiny.yaw) != 0.0f,
              "Zero cutoff ignored");
      checks += 3;
      deadzone = -1;

      ResetControlState(base, port);
      throw_input = true;
      bool interrupted = false;
      try {
        RunOnce(base, alternate, true, .25f, 0, 1);
      } catch (const std::runtime_error& error) {
        if (std::string_view(error.what()) != "Controller read interrupted")
          throw;
        interrupted = true;
      }
      throw_input = false;
      Require(interrupted, "Interrupted controller read did not propagate");
      CheckCutoffs(base);
      ++checks;
    }
  }
}

void CheckRawLook(uint8_t* base, unsigned& checks) {
  ResetControlState(base);
  auto angles = RawMouseLookAngles(100, 100);
  Require(Near(angles.yaw, Radians(100)) && Near(angles.pitch, -Radians(100)),
          "Raw mouse signs or default sensitivity changed");
  angles = RawMouseLookAngles(-50, 25);
  Require(Near(angles.yaw, -Radians(50)) && Near(angles.pitch, -Radians(25)),
          "Raw mouse negative inputs changed");
  test_invert_y = true;
  angles = RawMouseLookAngles(10, 20);
  Require(Near(angles.pitch, Radians(20)) && Near(angles.yaw, Radians(10)),
          "mnk_invert_y did not invert vertical look");
  test_invert_y = false;
  test_sensitivity = 2.5;
  angles = RawMouseLookAngles(8, 4);
  Require(Near(angles.pitch, -Radians(4) * 2.5) && Near(angles.yaw, Radians(8) * 2.5),
          "mnk_sensitivity was not applied");
  test_sensitivity = 0.0;
  angles = RawMouseLookAngles(10, 20);
  Require(Near(angles.pitch, -Radians(20)) && Near(angles.yaw, Radians(10)),
          "Zero sensitivity did not default to 1");
  ++checks;

  for (bool alternate : {false, true}) {
    ResetControlState(base);
    SetupCamera(base, alternate);
    raw_dx = 40;
    raw_dy = 20;
    CallHandler(base, alternate, true);
    CheckCutoffs(base);
    auto state = ReadState(base, alternate);
    auto expected = ModeLook(40, 20, alternate);
    Require(Near(std::bit_cast<float>(state.pitch), expected.pitch, 1e-5) &&
                Near(std::bit_cast<float>(state.yaw), WrapYaw(expected.yaw), 1e-5),
            "Raw mouse delta did not rotate the camera directly");
    Require(raw_dx == 0 && raw_dy == 0, "Raw mouse delta was not consumed");
    ++checks;

    ResetControlState(base);
    SetupCamera(base, alternate);
    raw_dx = 1;
    raw_dy = 1;
    CallHandler(base, alternate, true);
    state = ReadState(base, alternate);
    expected = ModeLook(1, 1, alternate);
    Require(Near(std::bit_cast<float>(state.pitch), expected.pitch, 1e-5) &&
                Near(std::bit_cast<float>(state.yaw), WrapYaw(expected.yaw), 1e-5),
            "Tiny raw mouse movement was filtered");
    ++checks;
  }
}

void CheckRawClampAndWrap(uint8_t* base, unsigned& checks) {
  for (bool alternate : {false, true}) {
    for (float pitch : {.95f, -.95f}) {
      ResetControlState(base);
      CameraConfig config;
      config.pitch = pitch;
      SetupCamera(base, alternate, config);
      raw_dy = pitch > 0 ? (alternate ? 1000 : -1000) : (alternate ? -1000 : 1000);
      CallHandler(base, alternate, true);
      const auto state = ReadState(base, alternate);
      Require(std::bit_cast<float>(state.pitch) == (pitch > 0 ? 1.0f : -1.0f) &&
                  Near(std::bit_cast<float>(state.yaw), 0.0),
              "Pitch clamp was not applied to raw look");
      ++checks;
    }

    ResetControlState(base);
    CameraConfig wrap;
    wrap.yaw = kTwoPi - .001f;
    SetupCamera(base, alternate, wrap);
    raw_dx = alternate ? -10 : 10;
    CallHandler(base, alternate, true);
    auto state = ReadState(base, alternate);
    Require(Near(std::bit_cast<float>(state.yaw), WrapYaw(kTwoPi - .001 + Radians(10)), 1e-5),
            "Yaw did not wrap past 2pi");
    ResetControlState(base);
    wrap.yaw = .001f;
    SetupCamera(base, alternate, wrap);
    raw_dx = alternate ? 10 : -10;
    CallHandler(base, alternate, true);
    state = ReadState(base, alternate);
    Require(Near(std::bit_cast<float>(state.yaw), WrapYaw(.001 - Radians(10)), 1e-5),
            "Yaw did not wrap below zero");
    ++checks;
  }
}

void CheckRawGating(uint8_t* base, unsigned& checks) {
  for (bool alternate : {false, true}) {
    auto check_discarded = [&](auto&& configure, const char* message) {
      ResetControlState(base);
      SetupCamera(base, alternate);
      raw_dx = 30;
      raw_dy = 15;
      configure();
      CallHandler(base, alternate, true);
      const auto state = ReadState(base, alternate);
      Require(std::bit_cast<float>(state.pitch) == 0.0f &&
                  std::bit_cast<float>(state.yaw) == 0.0f,
              message);
      Require(raw_dx == 0 && raw_dy == 0, "Gated raw delta was not discarded");
      ++checks;
    };

    check_discarded([&] { simpsons::StoreGuestU32(base, 0x82D08C98, 0); },
                    "Raw look applied outside a running level");
    check_discarded([&] { simpsons::StoreGuestU32(base, kMenuPaused, 1); },
                    "Raw look applied while a level menu was up");
    check_discarded([&] { menu_pointer_active = true; },
                    "Raw look applied while a menu pointer was active");
    check_discarded([&] { fake_overlay = true; },
                    "Raw look applied while an overlay had input");
    check_discarded([&] { fake_cutscene = true; },
                    "Raw look applied during a cutscene");
    check_discarded([&] { fake_game_ui_open = true; },
                    "Raw look applied while a game screen was open");

    ResetControlState(base);
    SetupCamera(base, alternate);
    raw_dx = 30;
    raw_dy = 15;
    fake_freecam = true;
    CallHandler(base, alternate, true);
    auto state = ReadState(base, alternate);
    Require(std::bit_cast<float>(state.pitch) == 0.0f &&
                std::bit_cast<float>(state.yaw) == 0.0f && raw_dx == 30 && raw_dy == 15,
            "Gameplay raw look consumed the free camera's mouse delta");
    fake_freecam = false;
    CallHandler(base, alternate, true);
    state = ReadState(base, alternate);
    const auto expected = ModeLook(30, 15, alternate);
    Require(Near(std::bit_cast<float>(state.pitch), expected.pitch, 1e-5) &&
                Near(std::bit_cast<float>(state.yaw), WrapYaw(expected.yaw), 1e-5),
            "Leftover raw delta was not applied after freecam ended");
    ++checks;

    ResetControlState(base);
    CameraConfig no_actor;
    no_actor.actor = false;
    SetupCamera(base, alternate, no_actor);
    raw_dx = 12;
    raw_dy = 6;
    CallHandler(base, alternate, true);
    state = ReadState(base, alternate);
    Require(std::bit_cast<float>(state.pitch) == 0.0f &&
                std::bit_cast<float>(state.yaw) == 0.0f && raw_dx == 12 && raw_dy == 6,
            "Empty actor guard consumed raw mouse delta");
    ++checks;

    ResetControlState(base);
    port_value = 6;
    SetupCamera(base, alternate);
    raw_dx = 12;
    raw_dy = 6;
    CallHandler(base, alternate, true);
    state = ReadState(base, alternate);
    Require(std::bit_cast<float>(state.pitch) == 0.0f &&
                std::bit_cast<float>(state.yaw) == 0.0f && raw_dx == 12 && raw_dy == 6,
            "Virtual port rejection consumed raw mouse delta");
    ++checks;
  }
}

void CheckControllerCoexistence(uint8_t* base, unsigned& checks) {
  for (bool alternate : {false, true}) {
    ResetControlState(base);
    SetupCamera(base, alternate);
    axis_x = 1.0f;
    axis_y = 1.0f;
    raw_dx = 10;
    raw_dy = 20;
    CallHandler(base, alternate, true);
    const auto state = ReadState(base, alternate);
    const auto look = ModeLook(10, 20, alternate);
    const double stick_pitch = alternate ? -.03 : .03;
    const double stick_yaw = .06;
    Require(Near(std::bit_cast<float>(state.pitch), stick_pitch + look.pitch, 1e-5) &&
                Near(std::bit_cast<float>(state.yaw), WrapYaw(stick_yaw + look.yaw), 1e-5),
            "Stick and raw mouse input did not combine");
    ++checks;
  }
}

void CheckRawLookHold(uint8_t* base, unsigned& checks) {
  ResetControlState(base);
  test_camera_autofollow = true;
  SetupCamera(base, false);
  raw_dx = 10;
  raw_dy = 20;
  CallHandler(base, false, true);
  auto state = ReadState(base, false);
  Require((state.flags & 0x20) != 0 && raw_dx == 0 && raw_dy == 0,
          "Raw look did not mark the frame as manual look");
  const float pitch = CameraPitch(base, false);
  const float yaw = CameraYaw(base, false);

  simpsons::StoreGuestU32(base, kCamera + 376, 0);
  raw_dx = raw_dy = 0;
  CallHandler(base, false, true);
  state = ReadState(base, false);
  Require((state.flags & 0x20) != 0, "Manual look flag dropped on a report gap");
  Require(CameraPitch(base, false) == pitch && CameraYaw(base, false) == yaw,
          "Report gap changed the camera rotation");
  ++checks;

  CallB510(base);
  state = ReadState(base, false);
  Require(CameraYaw(base, false) == yaw, "B510 follow-through changed raw look angles");
  Require((state.flags & 0x40u) == 0 && (state.flags & 0x20u) != 0,
          "B510 skip flag leaked after the update");
  ++checks;

  simpsons::StoreGuestU32(base, kCamera + 376, 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  CallHandler(base, false, true);
  state = ReadState(base, false);
  Require((state.flags & 0x20) == 0,
          "Manual look hold did not expire after mouse movement stopped");
  Require(CameraPitch(base, false) == pitch && CameraYaw(base, false) == yaw,
          "Expired hold changed the camera rotation");
  CallB510(base);
  Require(Near(CameraYaw(base, false), WrapYaw(yaw + 0.125f), 1e-6),
          "B510 follow-through did not resume after the hold");
  ++checks;

  raw_dx = 10;
  CallHandler(base, false, true);
  simpsons::StoreGuestU32(base, kCamera + 376, 0);
  raw_dx = raw_dy = 0;
  fake_overlay = true;
  CallHandler(base, false, true);
  fake_overlay = false;
  simpsons::StoreGuestU32(base, kCamera + 376, 0);
  CallHandler(base, false, true);
  state = ReadState(base, false);
  Require((state.flags & 0x20) == 0, "Gated frame did not clear the look hold");
  ++checks;
}

void CheckAutofollowSetting(uint8_t* base, unsigned& checks) {
  ResetControlState(base);
  test_camera_autofollow = true;
  SetupCamera(base, false);
  CallHandler(base, false, true);
  auto state = ReadState(base, false);
  Require((state.flags & 0x20) == 0,
          "Enabled auto-follow suppressed manual look before mouse movement");
  CallB510(base);
  Require(Near(CameraYaw(base, false), WrapYaw(0.125f), 1e-6),
          "Enabled auto-follow suppressed B510 before mouse movement");
  ++checks;

  ResetControlState(base);
  test_camera_autofollow = false;
  SetupCamera(base, false);
  CallHandler(base, false, true);
  state = ReadState(base, false);
  Require((state.flags & 0x20) != 0,
          "Disabled auto-follow did not suppress before any mouse movement");
  CallB510(base);
  Require(Near(CameraYaw(base, false), 0.0, 1e-6),
          "Disabled auto-follow let B510 follow-through move the camera");
  ++checks;

  ResetControlState(base);
  test_camera_autofollow = false;
  SetupCamera(base, false);
  raw_dx = 10;
  raw_dy = 20;
  CallHandler(base, false, true);
  const float held_pitch = CameraPitch(base, false);
  const float held_yaw = CameraYaw(base, false);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  simpsons::StoreGuestU32(base, kCamera + 376, 0);
  CallHandler(base, false, true);
  state = ReadState(base, false);
  Require((state.flags & 0x20) != 0,
          "Disabled auto-follow did not persist across a report gap");
  Require(CameraPitch(base, false) == held_pitch && CameraYaw(base, false) == held_yaw,
          "Disabled auto-follow report gap changed the camera rotation");
  CallB510(base);
  Require(Near(CameraYaw(base, false), WrapYaw(held_yaw), 1e-6),
          "Disabled auto-follow B510 follow-through moved the camera");
  ++checks;

  ResetControlState(base);
  test_mnk_mode = false;
  test_camera_autofollow = false;
  SetupCamera(base, false);
  raw_dx = 10;
  raw_dy = 20;
  CallHandler(base, false, true);
  state = ReadState(base, false);
  Require(std::bit_cast<float>(state.pitch) == 0.0f &&
              std::bit_cast<float>(state.yaw) == 0.0f && raw_dx == 0 && raw_dy == 0 &&
              (state.flags & 0x20) == 0,
          "Controller mode was affected by the MnK raw camera path");
  CallB510(base);
  Require(Near(CameraYaw(base, false), WrapYaw(0.125f), 1e-6),
          "Controller mode had B510 follow-through suppressed");
  ++checks;

  ResetControlState(base);
  test_camera_autofollow = false;
  SetupCamera(base, false);
  CallHandler(base, false, true);
  Require((ReadState(base, false).flags & 0x20) != 0,
          "Disabled auto-follow did not suppress before gate");
  simpsons::StoreGuestU32(base, kCamera + 376, 0);
  raw_dx = raw_dy = 0;
  fake_overlay = true;
  CallHandler(base, false, true);
  state = ReadState(base, false);
  Require((state.flags & 0x20) == 0,
          "Gated frame did not clear disabled auto-follow hold");
  CallB510(base);
  Require(Near(CameraYaw(base, false), WrapYaw(0.125f), 1e-6),
          "B510 stayed suppressed while gameplay raw look was gated");
  fake_overlay = false;
  simpsons::StoreGuestU32(base, kCamera + 376, 0);
  CallHandler(base, false, true);
  state = ReadState(base, false);
  Require((state.flags & 0x20) != 0,
          "Disabled auto-follow did not reassert after gate");
  ++checks;
}

void CheckDirectMouseCameraGating(uint8_t* base, unsigned& checks) {
  for (bool alternate : {false, true}) {
    // Direct mouse camera off keeps the stick path and discards raw mouse
    // movement, even when auto-follow is disabled.
    ResetControlState(base);
    test_direct_mouse_camera = false;
    test_camera_autofollow = false;
    SetupCamera(base, alternate);
    axis_x = 1.0f;
    axis_y = 1.0f;
    raw_dx = 30;
    raw_dy = 15;
    CallHandler(base, alternate, true);
    auto state = ReadState(base, alternate);
    const double stick_pitch = alternate ? -.03 : .03;
    const double stick_yaw = .06;
    Require(Near(std::bit_cast<float>(state.pitch), stick_pitch, 1e-5) &&
                Near(std::bit_cast<float>(state.yaw), WrapYaw(stick_yaw), 1e-5),
            "Direct mouse camera off changed the stick camera path");
    Require(raw_dx == 0 && raw_dy == 0,
            "Direct mouse camera off did not discard raw mouse input");
    ++checks;

    // With no stick input, disabling Direct mouse camera also keeps the
    // manual-look flag clear when auto-follow is off, so native follow-through
    // still runs.
    ResetControlState(base);
    test_direct_mouse_camera = false;
    test_camera_autofollow = false;
    SetupCamera(base, alternate);
    raw_dx = 30;
    raw_dy = 15;
    CallHandler(base, alternate, true);
    state = ReadState(base, alternate);
    Require(std::bit_cast<float>(state.pitch) == 0.0f &&
                std::bit_cast<float>(state.yaw) == 0.0f && raw_dx == 0 && raw_dy == 0 &&
                (state.flags & 0x20) == 0,
            "Direct mouse camera off still suppressed auto-follow");
    if (!alternate) {
      CallB510(base);
      Require(Near(CameraYaw(base, false), WrapYaw(0.125f), 1e-6),
              "Direct mouse camera off suppressed B510 follow-through");
    }
    ++checks;

    ResetControlState(base);
    test_direct_mouse_camera = false;
    test_camera_autofollow = true;
    SetupCamera(base, alternate);
    raw_dx = 30;
    raw_dy = 15;
    CallHandler(base, alternate, true);
    state = ReadState(base, alternate);
    Require(std::bit_cast<float>(state.pitch) == 0.0f &&
                std::bit_cast<float>(state.yaw) == 0.0f && raw_dx == 0 && raw_dy == 0 &&
                (state.flags & 0x20) == 0,
            "Auto-follow enabled raw mouse look without Direct mouse camera");
    ++checks;

    // With both settings enabled, raw look rotates the camera and records
    // the manual-look flag used by the auto-follow setting.
    ResetControlState(base);
    test_direct_mouse_camera = true;
    test_camera_autofollow = false;
    SetupCamera(base, alternate);
    raw_dx = 10;
    raw_dy = 20;
    CallHandler(base, alternate, true);
    state = ReadState(base, alternate);
    const auto expected = ModeLook(10, 20, alternate);
    Require(Near(std::bit_cast<float>(state.pitch), expected.pitch, 1e-5) &&
                Near(std::bit_cast<float>(state.yaw), WrapYaw(expected.yaw), 1e-5),
            "Direct mouse camera did not apply raw mouse look");
    if (!alternate) {
      Require((state.flags & 0x20) != 0,
              "Direct mouse camera with auto-follow off did not mark manual look");
    }
    ++checks;
  }
}

void CheckSplitScreenIsolation(uint8_t* base, unsigned& checks) {
  auto setup_pair = [&] {
    SetupCameraAt(base, kCamera, kActor, false);
    SetupCameraAt(base, kSecondCamera, kSecondActor, false);
  };

  // MnK owns port 0; the second camera on port 1 is controller-only. The raw
  // delta must only rotate/flag the MnK camera regardless of handler order.
  for (bool second_first : {true, false}) {
    ResetControlState(base, 0);
    test_camera_autofollow = true;
    setup_pair();
    raw_dx = 40;
    raw_dy = 20;
    if (second_first) {
      CallHandlerAt(base, kSecondCamera, false, true);
      Require(raw_dx == 40 && raw_dy == 20 && ReadState(base, false, kSecondCamera).pitch == 0 &&
                  ReadState(base, false, kSecondCamera).yaw == 0,
              "Controller-only camera consumed or rotated with MnK raw delta");
      CallHandlerAt(base, kCamera, false, true);
    } else {
      CallHandlerAt(base, kCamera, false, true);
      CallHandlerAt(base, kSecondCamera, false, true);
    }
    const auto mnk = ReadState(base, false, kCamera);
    const auto other = ReadState(base, false, kSecondCamera);
    const auto expected = ModeLook(40, 20, false);
    Require(Near(std::bit_cast<float>(mnk.pitch), expected.pitch, 1e-5) &&
                Near(std::bit_cast<float>(mnk.yaw), WrapYaw(expected.yaw), 1e-5) &&
                (mnk.flags & 0x20u) != 0 && raw_dx == 0 && raw_dy == 0,
            "MnK camera did not consume and apply raw look");
    Require(std::bit_cast<float>(other.pitch) == 0.0f &&
                std::bit_cast<float>(other.yaw) == 0.0f && (other.flags & 0x20u) == 0,
            "Controller-only camera received MnK raw look state");
    const float other_yaw = CameraYaw(base, false, kSecondCamera);
    CallB510At(base, kSecondCamera);
    Require(Near(CameraYaw(base, false, kSecondCamera), WrapYaw(other_yaw + 0.125f), 1e-6),
            "Controller-only camera B510 follow-through was suppressed");
    const float mnk_yaw = CameraYaw(base, false, kCamera);
    CallB510At(base, kCamera);
    Require(Near(CameraYaw(base, false, kCamera), mnk_yaw, 1e-6),
            "MnK camera B510 follow-through was not suppressed");
    ++checks;
  }

  // Turning auto-follow off suppresses only the MnK-owned camera before any
  // movement and never sets the manual-look flag on the controller camera.
  ResetControlState(base, 0);
  test_camera_autofollow = false;
  setup_pair();
  CallHandlerAt(base, kSecondCamera, false, true);
  auto other = ReadState(base, false, kSecondCamera);
  Require((other.flags & 0x20u) == 0 && std::bit_cast<float>(other.pitch) == 0 &&
              std::bit_cast<float>(other.yaw) == 0,
          "Auto-follow off affected the controller-only camera");
  CallB510At(base, kSecondCamera);
  Require(Near(CameraYaw(base, false, kSecondCamera), WrapYaw(0.125f), 1e-6),
          "Auto-follow off suppressed controller-only B510");
  CallHandlerAt(base, kCamera, false, true);
  Require((ReadState(base, false, kCamera).flags & 0x20u) != 0,
          "Auto-follow off did not suppress the MnK camera");
  const float mnk_yaw = CameraYaw(base, false, kCamera);
  CallB510At(base, kCamera);
  Require(Near(CameraYaw(base, false, kCamera), mnk_yaw, 1e-6),
          "Auto-follow off let MnK B510 follow-through move the camera");
  // A controller-only camera update must not clear the MnK camera's state.
  simpsons::StoreGuestU32(base, kCamera + 376, 0);
  CallHandlerAt(base, kSecondCamera, false, true);
  CallHandlerAt(base, kCamera, false, true);
  Require((ReadState(base, false, kCamera).flags & 0x20u) != 0,
          "Controller-only camera cleared MnK manual-look state");
  ++checks;

  // With auto-follow on, the 100ms report-gap hold is per camera: the other
  // camera keeps its native follow-through and does not inherit the hold.
  ResetControlState(base, 0);
  test_camera_autofollow = true;
  setup_pair();
  raw_dx = 40;
  raw_dy = 20;
  CallHandlerAt(base, kSecondCamera, false, true);
  CallHandlerAt(base, kCamera, false, true);
  simpsons::StoreGuestU32(base, kCamera + 376, 0);
  simpsons::StoreGuestU32(base, kSecondCamera + 376, 0);
  CallHandlerAt(base, kSecondCamera, false, true);
  other = ReadState(base, false, kSecondCamera);
  Require((other.flags & 0x20u) == 0, "Controller-only camera inherited raw-look hold");
  CallHandlerAt(base, kCamera, false, true);
  Require((ReadState(base, false, kCamera).flags & 0x20u) != 0,
          "MnK camera manual-look hold dropped during report gap");
  const float other_yaw = CameraYaw(base, false, kSecondCamera);
  CallB510At(base, kSecondCamera);
  Require(Near(CameraYaw(base, false, kSecondCamera), WrapYaw(other_yaw + 0.125f), 1e-6),
          "Controller-only B510 was suppressed during MnK look hold");
  const float held_mnk_yaw = CameraYaw(base, false, kCamera);
  CallB510At(base, kCamera);
  Require(Near(CameraYaw(base, false, kCamera), held_mnk_yaw, 1e-6),
          "MnK B510 was not suppressed during its own look hold");
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  simpsons::StoreGuestU32(base, kCamera + 376, 0);
  CallHandlerAt(base, kCamera, false, true);
  Require((ReadState(base, false, kCamera).flags & 0x20u) == 0,
          "MnK camera manual-look hold did not expire");
  CallB510At(base, kCamera);
  Require(Near(CameraYaw(base, false, kCamera), WrapYaw(held_mnk_yaw + 0.125f), 1e-6),
          "MnK B510 did not resume after look hold expired");
  ++checks;

  // Reassigning the MnK player slot moves direct mouse look to the other
  // camera without touching slot assignment or cross-talking.
  ResetControlState(base, 0);
  test_mnk_user_index = 1;
  test_camera_autofollow = true;
  setup_pair();
  raw_dx = 40;
  raw_dy = 20;
  CallHandlerAt(base, kCamera, false, true);
  Require(raw_dx == 40 && raw_dy == 20 &&
              std::bit_cast<float>(ReadState(base, false, kCamera).pitch) == 0.0f,
          "Non-MnK camera consumed raw delta after mnk_user_index change");
  CallHandlerAt(base, kSecondCamera, false, true);
  const auto mnk = ReadState(base, false, kSecondCamera);
  const auto expected = ModeLook(40, 20, false);
  Require(Near(std::bit_cast<float>(mnk.pitch), expected.pitch, 1e-5) &&
              Near(std::bit_cast<float>(mnk.yaw), WrapYaw(expected.yaw), 1e-5) &&
              (mnk.flags & 0x20u) != 0 && raw_dx == 0 && raw_dy == 0,
          "MnK camera on slot 1 did not receive raw look");
  Require((ReadState(base, false, kCamera).flags & 0x20u) == 0,
          "Slot 0 camera was flagged after MnK moved to slot 1");
  const float slot0_yaw = CameraYaw(base, false, kCamera);
  CallB510At(base, kCamera);
  Require(Near(CameraYaw(base, false, kCamera), WrapYaw(slot0_yaw + 0.125f), 1e-6),
          "Slot 0 B510 was suppressed after MnK moved to slot 1");
  const float slot1_yaw = CameraYaw(base, false, kSecondCamera);
  CallB510At(base, kSecondCamera);
  Require(Near(CameraYaw(base, false, kSecondCamera), slot1_yaw, 1e-6),
          "Slot 1 MnK B510 was not suppressed");
  ++checks;

  // The alternate camera handler uses the actor at +112 and the same port rule.
  ResetControlState(base, 0);
  SetupCameraAt(base, kCamera, kActor, true);
  SetupCameraAt(base, kSecondCamera, kSecondActor, true);
  raw_dx = 12;
  raw_dy = 6;
  CallHandlerAt(base, kSecondCamera, true, true);
  Require(raw_dx == 12 && raw_dy == 6 &&
              std::bit_cast<float>(ReadState(base, true, kSecondCamera).pitch) == 0.0f,
          "Controller-only alternate camera consumed raw delta");
  CallHandlerAt(base, kCamera, true, true);
  const auto alt = ReadState(base, true, kCamera);
  const auto alt_expected = ModeLook(12, 6, true);
  Require(Near(std::bit_cast<float>(alt.pitch), alt_expected.pitch, 1e-5) &&
              Near(std::bit_cast<float>(alt.yaw), WrapYaw(alt_expected.yaw), 1e-5) &&
              raw_dx == 0 && raw_dy == 0,
          "MnK alternate camera did not receive raw look");
  Require(std::bit_cast<float>(ReadState(base, true, kSecondCamera).pitch) == 0.0f &&
              std::bit_cast<float>(ReadState(base, true, kSecondCamera).yaw) == 0.0f,
          "Controller-only alternate camera rotated");
  ++checks;

  // DC38 pitch suppression is scoped by camera ownership too: auto-follow off
  // suppresses only the MnK camera; a controller-only camera keeps its pitch.
  ResetControlState(base, 0);
  test_dc38_mutate = true;
  test_camera_autofollow = false;
  CameraConfig pitch_config;
  pitch_config.pitch = 0.2f;
  SetupCameraAt(base, kCamera, kActor, false, pitch_config);
  SetupCameraAt(base, kSecondCamera, kSecondActor, false, pitch_config);
  CallDC38At(base, kSecondCamera);
  Require(Near(CameraPitch(base, false, kSecondCamera), -0.3, 1e-5),
          "Controller-only DC38 pitch was suppressed");
  CallDC38At(base, kCamera);
  Require(Near(CameraPitch(base, false, kCamera), 0.2, 1e-5),
          "MnK DC38 pitch was not restored");
  ++checks;

  // With auto-follow on, only the MnK camera's own hold or recent manual-look
  // timestamp suppresses its pitch spring.
  ResetControlState(base, 0);
  test_dc38_mutate = true;
  test_camera_autofollow = true;
  SetupCameraAt(base, kCamera, kActor, false, pitch_config);
  SetupCameraAt(base, kSecondCamera, kSecondActor, false, pitch_config);
  raw_dx = 10;
  CallHandlerAt(base, kCamera, false, true);
  const float held_pitch = CameraPitch(base, false, kCamera);
  CallDC38At(base, kCamera);
  Require(CameraPitch(base, false, kCamera) == held_pitch,
          "MnK DC38 pitch was not suppressed during raw-look hold");
  CallDC38At(base, kSecondCamera);
  Require(Near(CameraPitch(base, false, kSecondCamera), -0.3, 1e-5),
          "Controller-only DC38 pitch was suppressed during MnK hold");
  ++checks;

  ResetControlState(base, 0);
  test_dc38_mutate = true;
  test_camera_autofollow = true;
  const uint32_t recent = kMetadata - 100;
  SetupCameraAt(base, kCamera, kActor, false, pitch_config);
  SetupCameraAt(base, kSecondCamera, kSecondActor, false, pitch_config);
  simpsons::StoreGuestU32(base, kCamera + 324, recent);
  simpsons::StoreGuestU32(base, kSecondCamera + 324, recent);
  CallDC38At(base, kCamera);
  Require(Near(CameraPitch(base, false, kCamera), 0.2, 1e-5),
          "MnK recent manual-look DC38 pitch was not suppressed");
  CallDC38At(base, kSecondCamera);
  Require(Near(CameraPitch(base, false, kSecondCamera), -0.3, 1e-5),
          "Controller-only recent manual-look DC38 pitch was suppressed");
  ++checks;
}

int Check() {
  GuestMemoryFixture fixture(0x1000000);
  fixture.Commit(0x82000000, 0x1000000);
  uint8_t* base = fixture.data();
  PrepareFixture(base);
  InitCameraInput(reinterpret_cast<rex::input::InputSystem*>(uintptr_t{1}));

  unsigned checks = 0;
  CheckCutoffFix(base, checks);
  CheckRawLook(base, checks);
  CheckRawClampAndWrap(base, checks);
  CheckRawGating(base, checks);
  CheckControllerCoexistence(base, checks);
  CheckRawLookHold(base, checks);
  CheckAutofollowSetting(base, checks);
  CheckDirectMouseCameraGating(base, checks);
  CheckSplitScreenIsolation(base, checks);
  std::cout << "Camera input: " << checks << " checks passed\n";
  return 0;
}

}  // namespace

int main() {
  try {
    return Check();
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
