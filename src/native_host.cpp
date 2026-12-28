// The native host (rexglue_guide/native.h): the on-screen keyboard over a decompiled title, driven by the input the app
// gives each frame rather than by the rexglue runtime's XAM imports and UI system (guide.cpp, xam_keyboard.cpp). The
// player's Live, on the same frame clock, is native_live.cpp's.

#include "rexglue_guide/native.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include <SDL3/SDL_gamepad.h>

#include "audio.h"
#include "input.h"
#include "keyboard.h"
#include "log.h"
#include "native_live.h"
#include "ui.h"

namespace rexglue_guide::native {

namespace {

// A held editing key repeats as a text box's does: once at the press, then after a pause, then quickly.
struct KeyRepeat {
  float held = -1.0f;
  float next = 0.0f;

  bool Tick(bool down, float dt) {
    if (!down) {
      held = -1.0f;
      return false;
    }
    if (held < 0.0f) {
      held = 0.0f;
      next = 0.4f;
      return true;
    }
    held += dt;
    next -= dt;
    if (next > 0.0f) {
      return false;
    }
    next += 0.05f;
    return true;
  }
};

struct State {
  Host host;
  std::unique_ptr<ui::Textures> textures;
  Keyboard keyboard;
  MessageDialog message;

  // Requests from ShowKeyboard and live::ShowMessage, opened one at a time by Frame (a keyboard before a message).
  std::mutex mutex;
  std::deque<KeyboardRequest> waiting;
  std::deque<MessageRequest> messages;

  // After the keyboard closes the input stays held until everything pressed is let go, so the press that closed it
  // (A on Done, Start, Enter) never reaches the game as a press of its own.
  bool draining = false;
  std::atomic<bool> open{false};

  // The frame before's input, for presses and the mouse's movement, and the device last used, for the button icons.
  FrameInput before;
  bool pad_used = false;
  KeyRepeat backspace, del, left, right;
};

std::atomic<bool> gInstalled{false};

// The app's log (Host::log), for any thread.
std::mutex gLogMutex;
std::function<void(int level, const std::string& text)> gLog;

State& Get() {
  static State state;
  return state;
}

// The controller as the keyboard reads it: buttons by SDL_GamepadButton, the stick with y down.
PadState PadOf(const FrameInput& input) {
  struct Bit {
    uint16_t xinput;
    SDL_GamepadButton sdl;
  };
  static constexpr Bit kBits[] = {
      {pad_button::kA, SDL_GAMEPAD_BUTTON_SOUTH},
      {pad_button::kB, SDL_GAMEPAD_BUTTON_EAST},
      {pad_button::kX, SDL_GAMEPAD_BUTTON_WEST},
      {pad_button::kY, SDL_GAMEPAD_BUTTON_NORTH},
      {pad_button::kBack, SDL_GAMEPAD_BUTTON_BACK},
      {pad_button::kStart, SDL_GAMEPAD_BUTTON_START},
      {pad_button::kLeftThumb, SDL_GAMEPAD_BUTTON_LEFT_STICK},
      {pad_button::kRightThumb, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
      {pad_button::kLeftShoulder, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
      {pad_button::kRightShoulder, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
      {pad_button::kDpadUp, SDL_GAMEPAD_BUTTON_DPAD_UP},
      {pad_button::kDpadDown, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
      {pad_button::kDpadLeft, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
      {pad_button::kDpadRight, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
  };
  PadState pad;
  for (const Bit& bit : kBits) {
    pad.buttons[bit.sdl] = (input.buttons & bit.xinput) != 0;
  }
  pad.lx = input.lx;
  pad.ly = -input.ly;
  pad.lt = input.lt;
  pad.rt = input.rt;
  return pad;
}

bool PadTouched(const FrameInput& now, const FrameInput& before) {
  constexpr float kMoved = 0.25f;
  const auto crossed = [](float a, float b) { return std::fabs(a) > kMoved && std::fabs(b) <= kMoved; };
  return (now.buttons & ~before.buttons) != 0 || crossed(now.lx, before.lx) || crossed(now.ly, before.ly) || crossed(now.lt, before.lt) || crossed(now.rt, before.rt);
}

bool KeysTouched(const FrameInput& now, const FrameInput& before) {
  const bool moved = now.mouse_valid && before.mouse_valid && std::fabs(now.mouse_x - before.mouse_x) + std::fabs(now.mouse_y - before.mouse_y) > 2.0f;
  return !now.typed.empty() || now.backspace || now.del || now.left || now.right || now.enter || now.escape || (now.mouse_down && !before.mouse_down) || moved;
}

bool AnyHeld(const FrameInput& input) {
  constexpr float kHeld = 0.25f;
  return input.buttons != 0 || std::fabs(input.lx) > kHeld || std::fabs(input.ly) > kHeld || input.lt > kHeld || input.rt > kHeld || input.enter || input.escape || input.mouse_down;
}

// The keyboard's KeyInput from the app's input: presses from this frame and the one before, held keys repeating.
KeyInput KeysOf(State& state, const FrameInput& now, float dt) {
  const FrameInput& before = state.before;
  KeyInput keys;
  keys.typed = now.typed;
  keys.backspace = state.backspace.Tick(now.backspace, dt);
  keys.del = state.del.Tick(now.del, dt);
  keys.left = state.left.Tick(now.left, dt);
  keys.right = state.right.Tick(now.right, dt);
  keys.tab = now.tab && !before.tab;
  keys.caps_lock = now.caps_lock && !before.caps_lock;
  keys.enter = now.enter && !before.enter;
  keys.escape = now.escape && !before.escape;
  keys.shift = now.shift;
  keys.mouse_valid = now.mouse_valid;
  keys.mouse_pos = ImVec2(now.mouse_x, now.mouse_y);
  if (now.mouse_valid && before.mouse_valid) {
    keys.mouse_delta = ImVec2(now.mouse_x - before.mouse_x, now.mouse_y - before.mouse_y);
  }
  keys.mouse_down = now.mouse_down;
  keys.mouse_clicked = now.mouse_down && !before.mouse_down;
  keys.mouse_released = !now.mouse_down && before.mouse_down;
  return keys;
}

// The next waiting request, opened when no keyboard or message box is up: a keyboard first, then a message.
void OpenNext(State& state) {
  if (state.keyboard.active() || state.message.active()) {
    return;
  }
  std::optional<KeyboardRequest> keyboard;
  std::optional<MessageRequest> message;
  {
    std::lock_guard lock(state.mutex);
    if (!state.waiting.empty()) {
      keyboard = std::move(state.waiting.front());
      state.waiting.pop_front();
    } else if (!state.messages.empty()) {
      message = std::move(state.messages.front());
      state.messages.pop_front();
    }
  }
  if (keyboard && state.host.show_keyboard) {
    const TextInput request{keyboard->title, keyboard->description, keyboard->text, keyboard->masked, keyboard->max_length};
    state.host.show_keyboard(request, std::move(keyboard->done));
    state.draining = true;
  } else if (keyboard) {
    state.keyboard.Open(std::move(*keyboard));
    state.draining = false;
  } else if (message) {
    state.message.Open(std::move(*message));
    state.draining = false;
  }
}

void UpdateOpen(State& state) {
  std::lock_guard lock(state.mutex);
  state.open = state.keyboard.active() || state.message.active() || state.draining || !state.waiting.empty() || !state.messages.empty();
}

// A message box's presses this frame: the pad's d-pad or left stick up and down, A and B, the keyboard's Enter and
// Escape, and the mouse.
MessageInput MessageInputOf(const FrameInput& now, const FrameInput& before) {
  constexpr float kStick = 0.5f;
  const auto pressed = [&](uint16_t bit) { return (now.buttons & bit) != 0 && (before.buttons & bit) == 0; };
  MessageInput in;
  in.up = pressed(pad_button::kDpadUp) || (now.ly > kStick && before.ly <= kStick);
  in.down = pressed(pad_button::kDpadDown) || (now.ly < -kStick && before.ly >= -kStick);
  in.accept = pressed(pad_button::kA) || (now.enter && !before.enter);
  in.back = pressed(pad_button::kB) || (now.escape && !before.escape);
  in.mouse_valid = now.mouse_valid;
  in.mouse_pos = ImVec2(now.mouse_x, now.mouse_y);
  in.mouse_clicked = now.mouse_down && !before.mouse_down;
  return in;
}

}  // namespace

namespace live {

bool HostInstalled() {
  return gInstalled;
}

bool ShowMessage(MessageRequest request) {
  if (!gInstalled) {
    return false;
  }
  State& state = Get();
  std::lock_guard lock(state.mutex);
  state.messages.push_back(std::move(request));
  state.open = true;
  return true;
}

}  // namespace live

void ConfigureFonts(ImFontAtlas* atlas) {
  ui::ConfigureFonts(atlas);
}

void Install(Host host) {
  State& state = Get();
  state.host = std::move(host);
  state.textures = std::make_unique<ui::Textures>(state.host.create_texture, state.host.destroy_texture);
  audio::SetEnabled(state.host.sounds);
  {
    std::lock_guard lock(gLogMutex);
    gLog = state.host.log;
  }
  gInstalled = true;
}

void Shutdown() {
  if (!gInstalled.exchange(false)) {
    return;
  }
  State& state = Get();
  state.keyboard.Cancel();
  state.message.Cancel();
  std::deque<KeyboardRequest> waiting;
  std::deque<MessageRequest> messages;
  {
    std::lock_guard lock(state.mutex);
    waiting.swap(state.waiting);
    messages.swap(state.messages);
  }
  for (KeyboardRequest& request : waiting) {
    if (request.done) {
      request.done(std::nullopt);
    }
  }
  for (MessageRequest& request : messages) {
    if (request.done) {
      request.done(-1);
    }
  }
  live::Stop();
  state.textures.reset();
  audio::Shutdown();
  state.draining = false;
  state.open = false;
}

void Frame(const FrameInput& input, float dt) {
  if (!gInstalled) {
    return;
  }
  State& state = Get();
  dt = std::clamp(dt, 0.0f, 0.1f);
  if (PadTouched(input, state.before)) {
    state.pad_used = true;
  } else if (KeysTouched(input, state.before)) {
    state.pad_used = false;
  }

  OpenNext(state);
  if (state.message.active()) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ui::SetScale(std::clamp(std::min(display.y / 1080.0f, display.x / 1920.0f), 0.5f, 4.0f));
    ImDrawList* const list = state.host.draw_list ? state.host.draw_list() : ImGui::GetForegroundDrawList();
    state.message.Update(MessageInputOf(input, state.before));
    state.message.Draw(list, display);
    if (!state.message.active()) {
      state.draining = true;
    }
  } else if (state.keyboard.active()) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ui::SetScale(std::clamp(std::min(display.y / 1080.0f, display.x / 1920.0f), 0.5f, 4.0f));
    NavInput nav;
    nav.pad = PadOf(input);
    nav.pad_style = PadStyleForType(input.pad_type);
    nav.pad_used = state.pad_used;
    ImDrawList* const list = state.host.draw_list ? state.host.draw_list() : ImGui::GetForegroundDrawList();
    list->AddRectFilled(ImVec2(0.0f, 0.0f), display, ui::color::kBackdrop);
    state.keyboard.Update(nav, KeysOf(state, input, dt), display, dt);
    state.keyboard.Draw(list, *state.textures, display, false);
    if (!state.keyboard.active()) {
      state.draining = true;
    }
  } else if (state.draining && !AnyHeld(input)) {
    state.draining = false;
  }
  state.textures->EndFrame();
  state.before = input;
  UpdateOpen(state);
  live::Update(dt);
}

bool IsOpen() {
  return gInstalled && Get().open;
}

bool ShowMessage(std::string title, std::string body, std::vector<std::string> buttons, std::function<void(int pressed)> done) {
  return live::ShowMessage({.title = std::move(title), .body = std::move(body), .buttons = std::move(buttons), .done = std::move(done)});
}

bool ShowKeyboard(TextInput request, TextInputDone done) {
  if (!gInstalled) {
    return false;
  }
  KeyboardRequest keyboard;
  keyboard.title = std::move(request.title);
  keyboard.description = std::move(request.description);
  keyboard.text = std::move(request.text);
  keyboard.masked = request.masked;
  keyboard.max_length = request.max_length;
  keyboard.done = std::move(done);
  State& state = Get();
  std::lock_guard lock(state.mutex);
  state.waiting.push_back(std::move(keyboard));
  state.open = true;
  return true;
}

}  // namespace rexglue_guide::native

namespace rexglue_guide::native_log {

void Write(Level level, const std::string& text) {
  std::lock_guard lock(native::gLogMutex);
  if (native::gLog) {
    native::gLog(static_cast<int>(level), text);
  }
}

}  // namespace rexglue_guide::native_log
