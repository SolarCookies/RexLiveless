// PadStyleForType (input.h): a pad's button icons by its SDL type, for the Guide's own SDL pad (input.cpp) and the
// pad a native host describes (native_host.cpp).

#include <SDL3/SDL_gamepad.h>

#include "input.h"

namespace rexglue_guide {

PadStyle PadStyleForType(int sdl_type) {
  const SDL_GamepadType type = SDL_GamepadType(sdl_type);
  PadStyle style;
  style.type = sdl_type;
  switch (type) {
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5: style.family = PadFamily::kPlayStation; break;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: style.family = PadFamily::kSwitch; break;
    default: style.family = PadFamily::kXbox; break;
  }
  const SDL_GamepadButton faces[4] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH};
  for (int i = 0; i < 4; ++i) style.face_labels[i] = int(SDL_GetGamepadButtonLabelForType(type, faces[i]));
  return style;
}

}  // namespace rexglue_guide
