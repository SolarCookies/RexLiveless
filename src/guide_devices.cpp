// Settings > Account Management > Signed In Devices: where the account is signed in, and signing any of it out.

#include <algorithm>
#include <ctime>
#include <string>
#include <vector>

#include "device_name.h"
#include "guide_dialog.h"

namespace rexglue_guide {

namespace {

constexpr float kRefresh = 15.0f;
// The server notes that a device is in use once an hour.
constexpr int64_t kLastUsedStep = 61 * 60;

// One signed in by a version that didn't say gave no name.
std::string NameOf(const SignedInDevice& device) {
  if (!device.name.empty()) return device.name;
  const std::string platform(PlatformName(device.platform));
  return platform.empty() ? "Unnamed device" : platform + " device";
}

std::string LastUsed(const SignedInDevice& device) {
  const bool lately = int64_t(std::time(nullptr)) - device.last_used <= kLastUsedStep;
  return lately ? "Used in the last hour" : "Last used " + TimeAgo(device.last_used);
}

}  // namespace

// The account's devices, asked for again every so often while a page shows them.
const GuideDialog::Fetched<std::vector<SignedInDevice>>& GuideDialog::Devices() {
  const std::string gamertag = backend_->me().gamertag;
  auto& devices = devices_[gamertag];
  if (!devices.loading && time_ - devices.at >= kRefresh) {
    devices.loading = true;
    backend_->Devices([this, gamertag](const Result& r, std::vector<SignedInDevice> found) {
      auto& answered = devices_[gamertag];
      answered.loading = false;
      answered.at = time_;
      answered.error = r.error;
      if (r.ok) answered.value = std::move(found);
    });
  }
  return devices;
}

void GuideDialog::DevicesRows(std::vector<Row>& rows, Page&) {
  const auto& devices = Devices();
  if (devices.value.empty()) {
    const bool loading = devices.error.empty();
    rows.push_back({.label = loading ? "Loading..." : "Couldn't load your devices", .sub = devices.error, .disabled = true});
    return;
  }
  for (const SignedInDevice& device : devices.value) {
    const std::string platform(PlatformName(device.platform));
    Row row{.label = NameOf(device), .sub = (platform.empty() || device.name.empty() ? "" : platform + ". ") + LastUsed(device)};
    if (device.current) {
      row.sub = platform;
      row.detail = "This device";
      row.activate = [this] { ConfirmSignOut(); };
      rows.insert(rows.begin(), std::move(row));
    } else {
      row.activate = [this, device] { EndDevice(device); };
      rows.push_back(std::move(row));
    }
  }
  if (devices.value.size() > 1) {
    rows.push_back({.label = "Sign Out Everywhere Else", .icon = textures_.Icon(assets::Icon::kTurnOff), .activate = [this] { EndOtherDevices(); }});
  }
}

void GuideDialog::EndDevice(const SignedInDevice& device) {
  const std::string name = NameOf(device);
  ShowMessage({"Sign Out Device", "Sign out on " + name + "?\n\n" + LastUsed(device) + ". Signed in " + TimeAgo(device.created) + ".",
               {"Sign Out", "Cancel"}, 0, [this, name, id = device.id](int button) {
                 if (button != 0) return;
                 Busy("Signing out...");
                 backend_->EndDevice(id, DeviceEnded(name, [id](const SignedInDevice& d) { return d.id == id; }));
               }});
}

void GuideDialog::EndOtherDevices() {
  ShowMessage({"Sign Out Everywhere Else", "Every device but this one will have to sign in again.",
               {"Sign Out", "Cancel"}, 0, [this](int button) {
                 if (button != 0) return;
                 Busy("Signing out...");
                 backend_->EndOtherDevices(DeviceEnded("everywhere else", [](const SignedInDevice& d) { return !d.current; }));
               }});
}

// What follows signing out of `where`: the devices that `ended` leave the list.
Callback GuideDialog::DeviceEnded(const std::string& where, std::function<bool(const SignedInDevice&)> ended) {
  return [this, where, ended = std::move(ended), gamertag = backend_->me().gamertag](const Result& r) {
    busy_.reset();
    devices_[gamertag].at = time_ - kRefresh;  // asked again either way: a failure may mean it was gone already
    if (!r.ok) return ShowMessage({"Sign Out Device", r.error, {"OK"}});
    std::erase_if(devices_[gamertag].value, ended);
    ShowToast({.glyph = ui::Glyph::kCheck, .line1 = "Signed out", .line2 = where});
  };
}

}  // namespace rexglue_guide
