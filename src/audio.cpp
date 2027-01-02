#include "audio.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

namespace rexglue_guide::audio {
namespace {

struct Clip {
  Uint8* data = nullptr;
  Uint32 size = 0;
};

// Sounds that cut each other off.
struct Channel {
  SDL_AudioStream* stream = nullptr;
  std::vector<int16_t> samples;  // what it was last given
};

struct State {
  bool tried = false;
  bool ready = false;
  bool owns_subsystem = false;
  bool allowed = true;  // SetAllowed
  bool enabled = true;  // SetEnabled
  Channel ui;
  Channel notify;
  std::array<Clip, size_t(assets::Sound::kCount)> clips{};
};

State g_state;

bool EnsureReady() {
  if (g_state.tried) return g_state.ready;
  g_state.tried = true;
  // Built without sounds (assets.h): nothing to play, so no audio device.
  bool any = false;
  for (size_t i = 0; i < g_state.clips.size(); ++i) any = any || !assets::SoundWav(assets::Sound(i)).empty();
  if (!any) return false;
  // A reference of our own even when audio is already up: on Linux the runtime
  // shares this SDL, and its audio driver quits the subsystem when the title
  // shuts XAudio down (after the logo movie, for one). Without ours, that quit
  // would be the last one and SDL would destroy these streams with it.
  if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return false;
  g_state.owns_subsystem = true;
  SDL_AudioSpec spec{};
  for (size_t i = 0; i < g_state.clips.size(); ++i) {
    const auto wav = assets::SoundWav(assets::Sound(i));
    if (wav.empty()) continue;  // this one plays nothing
    SDL_IOStream* io = SDL_IOFromConstMem(wav.data(), wav.size());
    SDL_LoadWAV_IO(io, true, &spec, &g_state.clips[i].data, &g_state.clips[i].size);
  }
  // Every clip is 48 kHz s16 stereo (assets.cpp).
  for (Channel* channel : {&g_state.ui, &g_state.notify}) {
    channel->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!channel->stream) continue;
    SDL_SetAudioStreamGain(channel->stream, 0.7f);
    SDL_ResumeAudioStreamDevice(channel->stream);
  }
  g_state.ready = g_state.ui.stream != nullptr;
  return g_state.ready;
}

// Plays the clip in place of what the channel is playing, which fades out under its start: cut off at once, it would be
// heard as a pop.
void Replace(Channel& channel, const Clip& clip) {
  constexpr size_t kFade = 480 * 2;  // samples, 10 ms of both sides
  const auto* data = reinterpret_cast<const int16_t*>(clip.data);
  std::vector<int16_t> next(data, data + clip.size / sizeof(int16_t));
  SDL_LockAudioStream(channel.stream);  // so that none of it is played meanwhile
  const size_t queued = size_t(std::max(SDL_GetAudioStreamQueued(channel.stream), 0)) / sizeof(int16_t);
  const std::span<const int16_t> left = std::span(channel.samples).last(std::min(queued, channel.samples.size()));
  const size_t fade = std::min({kFade, left.size(), next.size()});
  for (size_t i = 0; i < fade; ++i) {
    const float volume = 1.0f - float(i / 2) / float(kFade / 2);
    next[i] = int16_t(std::clamp(int(next[i]) + int(float(left[i]) * volume), -32768, 32767));
  }
  SDL_ClearAudioStream(channel.stream);
  SDL_PutAudioStreamData(channel.stream, next.data(), int(next.size() * sizeof(int16_t)));
  SDL_UnlockAudioStream(channel.stream);
  channel.samples = std::move(next);
}

}  // namespace

void Play(assets::Sound sound) {
  if (!g_state.allowed || !g_state.enabled || !EnsureReady()) return;
  const Clip& clip = g_state.clips[size_t(sound)];
  if (!clip.data) return;
  const bool tells = sound == assets::Sound::kNotify || sound == assets::Sound::kMessage;
  Replace(tells && g_state.notify.stream ? g_state.notify : g_state.ui, clip);
}

void SetEnabled(bool enabled) {
  g_state.enabled = enabled;
}

void SetAllowed(bool allowed) {
  g_state.allowed = allowed;
}

void Shutdown() {
  for (const Channel* channel : {&g_state.ui, &g_state.notify}) {
    if (channel->stream) SDL_DestroyAudioStream(channel->stream);
  }
  for (Clip& clip : g_state.clips) SDL_free(clip.data);
  if (g_state.owns_subsystem) SDL_QuitSubSystem(SDL_INIT_AUDIO);
  g_state = {};
}

}  // namespace rexglue_guide::audio
