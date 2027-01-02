#pragma once
// A message box for a native host (native_host.cpp): a title, a body and a column of buttons, drawn as the Guide's
// message box is (guide_popups.cpp DrawMessage). The Guide's own screens need the rexglue runtime; a native host shows
// this one instead where the Guide would ask the player something, such as a game invite. Pad: up and down move, A
// presses, B backs out; the keyboard's Enter and Escape do the same; the mouse presses a button it clicks.

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "imgui.h"

namespace rexglue_guide {

struct MessageRequest {
  std::string title;
  std::string body;
  std::vector<std::string> buttons;
  // Once, on the host's drawing thread: the button pressed (its index), or -1 when the player backed out.
  std::function<void(int)> done;
};

// One frame of what the message box reads: menu presses (this frame only) and the mouse.
struct MessageInput {
  bool up = false, down = false, accept = false, back = false;
  bool mouse_valid = false, mouse_clicked = false;
  ImVec2 mouse_pos;
};

class MessageDialog {
 public:
  void Open(MessageRequest request);
  bool active() const { return request_.has_value(); }
  // Closes it as backed out of (the host is going away).
  void Cancel();
  // Once a frame while active, before Draw.
  void Update(const MessageInput& in);
  void Draw(ImDrawList* dl, ImVec2 display);

 private:
  void Finish(int pressed);
  // The player's answer: Finish, with its sound.
  void Choose(int pressed);

  std::optional<MessageRequest> request_;
  int selected_ = 0;
  std::vector<std::pair<ImVec2, ImVec2>> buttons_;  // where Draw put each button, for the mouse
};

}  // namespace rexglue_guide
