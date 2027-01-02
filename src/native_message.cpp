// A message box for a native host: see native_message.h.

#include "native_message.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <utility>

#include "audio.h"
#include "ui.h"

namespace rexglue_guide {

using namespace ui;
using assets::Sound;

void MessageDialog::Open(MessageRequest request) {
  request_ = std::move(request);
  selected_ = 0;
  buttons_.clear();
  audio::Play(Sound::kMessage);
}

void MessageDialog::Cancel() {
  if (request_) {
    Finish(-1);
  }
}

void MessageDialog::Finish(int pressed) {
  std::function<void(int)> done = std::move(request_->done);
  request_.reset();
  buttons_.clear();
  if (done) {
    done(pressed);
  }
}

void MessageDialog::Choose(int pressed) {
  audio::Play(pressed >= 0 ? Sound::kSelect : Sound::kBack);
  Finish(pressed);
}

void MessageDialog::Update(const MessageInput& in) {
  if (!request_) {
    return;
  }
  const int count = static_cast<int>(request_->buttons.size());
  if (in.back) {
    Choose(-1);
    return;
  }
  if (count == 0) {
    if (in.accept) {
      Choose(-1);
    }
    return;
  }
  if (in.up) {
    selected_ = (selected_ + count - 1) % count;
  }
  if (in.down) {
    selected_ = (selected_ + 1) % count;
  }
  if (in.up || in.down) {
    audio::Play(Sound::kMove);
  }
  if (in.mouse_valid) {
    for (size_t i = 0; i < buttons_.size(); ++i) {
      const auto& [b0, b1] = buttons_[i];
      if (in.mouse_pos.x >= b0.x && in.mouse_pos.x < b1.x && in.mouse_pos.y >= b0.y && in.mouse_pos.y < b1.y) {
        selected_ = static_cast<int>(i);
        if (in.mouse_clicked) {
          Choose(selected_);
          return;
        }
      }
    }
  }
  if (in.accept) {
    Choose(selected_);
  }
}

// As the Guide's DrawMessage: the screen dimmed, a rounded blade in the middle, the title, the body wrapped, and the
// buttons in a column, the selected one green.
void MessageDialog::Draw(ImDrawList* dl, ImVec2 display) {
  if (!request_) {
    return;
  }
  const MessageRequest& box = *request_;
  dl->AddRectFilled(ImVec2(0, 0), display, IM_COL32(0, 0, 0, 110));
  const float w = Px(640);
  const float wrap = w - Px(64);
  const ImVec2 body = Regular()->CalcTextSizeA(Px(22), FLT_MAX, wrap, box.body.c_str());
  const float h = Px(84) + body.y + Px(24) + Px(56) * static_cast<float>(box.buttons.size()) + Px(20);
  const ImVec2 p0(std::floor((display.x - w) * 0.5f), std::floor((display.y - h) * 0.5f));
  const ImVec2 p1(p0.x + w, p0.y + h);
  Shadow(dl, p0, p1, Px(12), Px(32), 1.0f);
  dl->AddRectFilled(p0, p1, color::kBlade, Px(12));
  Text(dl, Semibold(), Px(30), ImVec2(p0.x + Px(32), p0.y + Px(24)), color::kText, box.title);
  dl->AddText(Regular(), Px(22), ImVec2(p0.x + Px(32), p0.y + Px(76)), color::kTextDim, box.body.c_str(), nullptr, wrap);
  buttons_.clear();
  float y = p0.y + Px(84) + body.y + Px(20);
  for (size_t i = 0; i < box.buttons.size(); ++i) {
    const ImVec2 b0(p0.x + Px(24), y);
    const ImVec2 b1(p1.x - Px(24), y + Px(52));
    if (static_cast<int>(i) == selected_) {
      dl->AddRectFilled(b0, b1, color::kGreen, Px(6));
    }
    Text(dl, Regular(), Px(26), ImVec2(b0.x + Px(18), b0.y + Px(10)), color::kText, box.buttons[i]);
    buttons_.emplace_back(b0, b1);
    y += Px(56);
  }
}

}  // namespace rexglue_guide
