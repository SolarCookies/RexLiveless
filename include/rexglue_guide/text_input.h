#pragma once
// A request for typed text, the same for every host: the Guide's own text entry, a recompiled title's
// XamShowKeyboardUI (guide.h) and a decompiled title's ShowKeyboard (native.h).

#include <cstddef>
#include <functional>
#include <optional>
#include <string>

namespace rexglue_guide {

// A request for text: what the Guide asks for (gamertags, passwords, messages), or what a title asks the player to type.
struct TextInput {
  std::string title;
  std::string description;
  std::string text;  // starting text
  bool masked = false;
  size_t max_length = 32;  // characters
};

// Called exactly once, on any thread: the text, or nullopt if cancelled.
using TextInputDone = std::function<void(std::optional<std::string>)>;

}  // namespace rexglue_guide
