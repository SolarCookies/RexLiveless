// Xbox LIVE sessions and invites, backed by RexLiveless: the part both ways in
// share (live_sessions.h). The rexglue runtime's XGI messages are marshaled in
// live_sessions_xam.cpp; a native host calls these through native.h.
//
// A host's XSESSION_INFO (session id, its XNADDR, key) and the contexts and
// properties the title advertises go to the server; searches come back from
// it. Peers then talk directly, the same way as over System Link (net.cpp).

#include "live_sessions.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "http.h"
#include "live.h"
#include "log.h"
#include "net.h"

using json = nlohmann::json;

namespace rexglue_guide::sessions {
namespace {

constexpr uint32_t kSuccess = 0;

// A context or property the title set with XUserSetContext/PropertyEx.
struct Attr {
  bool context = false;
  uint8_t type = 0;           // XUSER_DATA type (property id >> 28)
  uint8_t value[8] = {};      // big-endian union value as the title gave it
  std::vector<uint8_t> data;  // wide string / binary payload
};

struct Session {
  bool host = false;
  SessionInfo info{};  // XSESSION_INFO: XNKID, host XNADDR, XNKEY
  uint32_t flags = 0;
  uint32_t slots_public = 0, slots_private = 0;
  int filled_public = 0, filled_private = 0;
};

std::mutex g_mutex;
std::map<uint32_t, Attr> g_attrs;
std::map<uint32_t, Session> g_sessions;  // by session handle
std::string g_hosted_id;                 // hex XNKID of the session we host
std::map<std::string, std::vector<uint8_t>> g_qos;  // XNetQosListen data by hex XNKID

struct Invite {
  bool pending = false;
  uint64_t inviter = 0;
  SessionInfo info{};
};
Invite g_invite;

uint32_t LoadBE32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

void StoreBE32(uint8_t* p, uint32_t v) {
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
}

void StoreBE64(uint8_t* p, uint64_t v) {
  StoreBE32(p, uint32_t(v >> 32));
  StoreBE32(p + 4, uint32_t(v));
}

std::string Hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789ABCDEF";
  std::string s;
  for (size_t i = 0; i < n; ++i) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}

std::vector<uint8_t> Unhex(const std::string& s) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(uint8_t(std::stoul(s.substr(i, 2), nullptr, 16)));
  return out;
}

std::string TitleId() {
  char t[9];
  std::snprintf(t, sizeof(t), "%08X", live::TitleId());
  return t;
}

// The server's reason for an error answer (its "error" field), or `fallback`.
std::string ServerError(const http::Response& r, const char* fallback) {
  try {
    return json::parse(r.body).value("error", fallback);
  } catch (...) {
    return fallback;
  }
}

http::Response Api(const std::string& method, const std::string& path, const json& body = nullptr) {
  const LiveSnapshot s = live::Snapshot();
  if (!s.signed_in || s.token.empty()) return {};
  http::Endpoint endpoint{s.server_host, s.server_port, s.server_tls};
  return http::Request(endpoint, method, path, body.is_null() ? "" : body.dump(), s.token, "application/json", 5000);
}

json AttrsJson(bool contexts) {
  json list = json::array();
  for (const auto& [id, a] : g_attrs) {
    if (a.context != contexts) continue;
    if (contexts) {
      list.push_back({{"id", id}, {"value", LoadBE32(a.value)}});
    } else {
      list.push_back({{"id", id}, {"type", a.type}, {"value", Hex(a.value, 8)}, {"data", Hex(a.data.data(), a.data.size())}});
    }
  }
  return list;
}

// Registers (or refreshes) the hosted session with the server. Call with
// g_mutex held.
void PublishLocked(const Session& s) {
  json body = {{"id", Hex(s.info.data(), 8)},
               {"run", RunId()},
               {"title_id", TitleId()},
               {"info", Hex(s.info.data(), 60)},
               {"flags", s.flags},
               {"slots_public", s.slots_public},
               {"slots_private", s.slots_private},
               {"filled_public", s.filled_public},
               {"filled_private", s.filled_private},
               {"properties", AttrsJson(false)},
               {"contexts", AttrsJson(true)}};
  const auto r = Api("POST", "/api/sessions", body);
  if (r.status != 200) RG_WARN("RexLiveless: couldn't publish session ({} {})", r.status, r.error);
}

// A session as the server lists it: its slots, the host's properties, then
// the system ones titles expect, then any the search filtered on that the host
// didn't set; its contexts likewise.
Found FoundFromJson(const json& s, const std::vector<Property>& filter_properties, const std::vector<Context>& filter_contexts) {
  Found found;
  const auto info = Unhex(s.value("info", ""));
  std::memcpy(found.info.data(), info.data(), std::min<size_t>(info.size(), found.info.size()));
  const uint32_t pub = s.value("slots_public", 0u), priv = s.value("slots_private", 0u);
  const uint32_t fpub = s.value("filled_public", 0u), fpriv = s.value("filled_private", 0u);
  found.open_public = pub > fpub ? pub - fpub : 0;
  found.open_private = priv > fpriv ? priv - fpriv : 0;
  found.filled_public = fpub;
  found.filled_private = fpriv;

  std::vector<Property>& props = found.properties;
  auto has = [&](uint32_t id) {
    for (auto& p : props) if (p.id == id) return true;
    return false;
  };
  for (const json& p : s.value("properties", json::array())) {
    Property prop{p.value("id", 0u), uint8_t(p.value("type", 0)), {}, Unhex(p.value("data", ""))};
    const auto v = Unhex(p.value("value", ""));
    std::memcpy(prop.value.data(), v.data(), std::min<size_t>(v.size(), 8));
    props.push_back(std::move(prop));
  }
  const json host = s.value("host", json::object());
  if (!has(0x40008109)) {  // GAMER_HOSTNAME
    Property p{0x40008109, 4, {}, {}};
    for (char c : host.value("gamertag", std::string("Player"))) {
      p.data.push_back(0);
      p.data.push_back(uint8_t(c));
    }
    p.data.push_back(0);
    p.data.push_back(0);
    props.push_back(p);
  }
  if (!has(0x20008107)) {  // GAMER_PUID
    Property p{0x20008107, 2, {}, {}};
    StoreBE64(p.value.data(), std::strtoull(host.value("xuid", std::string("0")).c_str(), nullptr, 16));
    props.push_back(p);
  }
  for (size_t f = 0; f < filter_properties.size() && f < 32; ++f) {
    const Property& fp = filter_properties[f];
    if (!fp.id || has(fp.id)) continue;
    props.push_back({fp.id, fp.type, fp.value, {}});
  }
  // Titles read these without checking they exist.
  for (uint32_t id : {0x10000010u, 0x20000002u, 0x10000003u}) {
    if (!has(id)) props.push_back({id, uint8_t(id >> 28), {}, {}});
  }

  for (const json& c : s.value("contexts", json::array())) found.contexts.push_back({c.value("id", 0u), c.value("value", 0u)});
  for (size_t f = 0; f < filter_contexts.size() && f < 32; ++f) {
    const uint32_t id = filter_contexts[f].first;
    bool known = false;
    for (auto& c : found.contexts) known |= c.first == id;
    if (!known) found.contexts.push_back(filter_contexts[f]);
  }
  return found;
}

}  // namespace

// This start of the game, random: the server drops the sessions this account
// published for the title from any other run (listings a game that quit or
// crashed never deleted), which a guest would otherwise join under a session
// id the host no longer has, and those of a run that stopped syncing.
const std::string& RunId() {
  static const std::string run = [] {
    std::random_device rd;
    uint8_t bytes[16];
    for (uint8_t& b : bytes) b = uint8_t(rd());
    return Hex(bytes, sizeof(bytes));
  }();
  return run;
}

// ---------------------------------------------------- the title's sessions --

uint32_t Create(uint32_t handle, uint32_t flags, uint32_t slots_public, uint32_t slots_private, SessionInfo* info, uint64_t* nonce) {
  Session s;
  s.flags = flags;
  s.slots_public = slots_public;
  s.slots_private = slots_private;
  std::random_device rd;
  std::mt19937_64 rng(rd());
  if (flags & 1) {  // XSESSION_CREATE_HOST
    s.host = true;
    const uint64_t kid = rng(), key0 = rng(), key1 = rng();
    std::memcpy(s.info.data(), &kid, 8);
    s.info[0] = uint8_t((s.info[0] & 0x0F) | 0x80);  // online peer session id
    net::LocalXnAddr().Write(s.info.data() + 8);
    std::memcpy(s.info.data() + 0x2C, &key0, 8);
    std::memcpy(s.info.data() + 0x34, &key1, 8);
    if (info) *info = s.info;
    if (nonce) *nonce = rng();
  } else if (info) {
    s.info = *info;
  }
  std::lock_guard lock(g_mutex);
  if (s.host) {
    g_hosted_id = Hex(s.info.data(), 8);
    PublishLocked(s);
  }
  g_sessions[handle] = s;
  RG_INFO("RexLiveless: XSessionCreate {} flags {:08X} session {}", s.host ? "host" : "join", flags, Hex(s.info.data(), 8));
  return kSuccess;
}

uint32_t Modify(uint32_t handle, uint32_t flags, uint32_t slots_public, uint32_t slots_private) {
  std::lock_guard lock(g_mutex);
  auto it = g_sessions.find(handle);
  if (it == g_sessions.end()) return kSuccess;
  it->second.flags = flags;
  it->second.slots_public = slots_public;
  it->second.slots_private = slots_private;
  if (it->second.host) PublishLocked(it->second);
  return kSuccess;
}

uint32_t Members(uint32_t handle, int count, int sign) {
  std::lock_guard lock(g_mutex);
  auto it = g_sessions.find(handle);
  if (it == g_sessions.end()) return kSuccess;
  it->second.filled_public = std::max(0, it->second.filled_public + sign * count);
  if (it->second.host) PublishLocked(it->second);
  return kSuccess;
}

uint32_t Delete(uint32_t handle) {
  std::lock_guard lock(g_mutex);
  auto it = g_sessions.find(handle);
  if (it == g_sessions.end()) return kSuccess;
  if (it->second.host) {
    Api("DELETE", "/api/sessions/" + Hex(it->second.info.data(), 8));
    if (g_hosted_id == Hex(it->second.info.data(), 8)) g_hosted_id.clear();
  }
  g_sessions.erase(it);
  return kSuccess;
}

void SetContext(uint32_t id, uint32_t value) {
  Attr a;
  a.context = true;
  StoreBE32(a.value, value);
  std::lock_guard lock(g_mutex);
  g_attrs[id] = a;
}

void SetProperty(uint32_t id, const uint8_t* value, uint32_t size) {
  Attr a;
  a.type = uint8_t(id >> 28);
  if (value) {
    if (a.type == 4 || a.type == 6) a.data.assign(value, value + std::min<uint32_t>(size, 0x400));
    else std::memcpy(a.value, value, std::min<uint32_t>(size, 8));
  }
  std::lock_guard lock(g_mutex);
  g_attrs[id] = a;
}

uint32_t GetContext(uint32_t id) {
  std::lock_guard lock(g_mutex);
  auto it = g_attrs.find(id);
  return it != g_attrs.end() && it->second.context ? LoadBE32(it->second.value) : 0;
}

std::vector<Found> Search(uint32_t max_results, const std::vector<Property>& filter_properties, const std::vector<Context>& filter_contexts) {
  const auto r = Api("GET", "/api/sessions?title_id=" + TitleId());
  json sessions = json::array();
  if (r.status == 200) {
    try {
      sessions = json::parse(r.body).value("sessions", json::array());
    } catch (...) {
    }
  }
  const uint32_t count = std::min<uint32_t>(uint32_t(sessions.size()), max_results);
  std::vector<Found> found;
  found.reserve(count);
  for (uint32_t i = 0; i < count; ++i) found.push_back(FoundFromJson(sessions[i], filter_properties, filter_contexts));
  RG_INFO("RexLiveless: XSessionSearchEx -> {} session(s)", count);
  return found;
}

std::optional<Found> SearchById(const uint8_t kid[8]) {
  const std::string id = Hex(kid, 8);
  json session;
  const auto r = Api("GET", "/api/sessions/" + id + "?title_id=" + TitleId());
  if (r.status == 200) {
    try {
      session = json::parse(r.body).at("session");
    } catch (...) {
    }
  }
  if (!session.is_object()) {
    RG_INFO("RexLiveless: XSessionSearchByID {} -> not found ({} {})", id, r.status, r.error);
    return std::nullopt;
  }
  RG_INFO("RexLiveless: XSessionSearchByID {} -> found", id);
  return FoundFromJson(session, {}, {});
}

std::string HostedSessionId() {
  std::lock_guard lock(g_mutex);
  return g_hosted_id;
}

// ---------------------------------------------------------------- invites --

bool StoreAcceptedInvite(const std::string& session_id, uint64_t inviter, std::string* error) {
  const auto r = Api("GET", "/api/sessions/" + session_id + "?title_id=" + TitleId());
  if (r.status != 200) {
    if (error) *error = r.status == 404 ? ServerError(r, "That game has ended.") : "Couldn't reach RexLiveless.";
    return false;
  }
  try {
    const auto info = Unhex(json::parse(r.body).at("session").value("info", ""));
    std::lock_guard lock(g_mutex);
    g_invite = {};
    g_invite.pending = true;
    g_invite.inviter = inviter;
    std::memcpy(g_invite.info.data(), info.data(), std::min<size_t>(info.size(), g_invite.info.size()));
  } catch (...) {
    if (error) *error = "The invite was damaged.";
    return false;
  }
  return true;
}

std::optional<AcceptedInvite> PendingInvite() {
  std::lock_guard lock(g_mutex);
  if (!g_invite.pending) return std::nullopt;
  return AcceptedInvite{g_invite.inviter, g_invite.info};
}

bool SendInvite(uint64_t xuid) {
  const std::string session = HostedSessionId();
  if (session.empty()) return false;
  const LiveSnapshot s = live::Snapshot();
  std::string gamertag;
  for (const Friend& f : s.friends) {
    if (f.profile.xuid == xuid) gamertag = f.profile.gamertag;
  }
  if (gamertag.empty()) return false;
  std::thread([gamertag, session] {
    const auto r = Api("POST", "/api/invites", {{"to", gamertag}, {"session_id", session}, {"title_id", TitleId()}});
    if (r.status != 200) RG_WARN("RexLiveless: couldn't invite {} ({} {})", gamertag, r.status, r.error);
  }).detach();
  return true;
}

// -------------------------------------------------------------------- QoS --

void PublishQos(const uint8_t kid[8], std::vector<uint8_t> data) {
  const std::string id = Hex(kid, 8);
  {
    // A copy here, so a joiner in this same process (tests) finds it at once.
    std::lock_guard lock(g_mutex);
    g_qos[id] = data;
    // Members of a session listen too; only the host's data is published.
    if (id != g_hosted_id) return;
  }
  std::thread([id, data = std::move(data)] {
    const auto r = Api("POST", "/api/sessions/" + id + "/qos", {{"data", Hex(data.data(), data.size())}});
    if (r.status != 200) RG_WARN("RexLiveless: couldn't publish QoS data for {} ({} {})", id, r.status, r.error);
  }).detach();
}

bool FetchQos(const uint8_t kid[8], std::vector<uint8_t>* data) {
  const std::string id = Hex(kid, 8);
  {
    std::lock_guard lock(g_mutex);
    if (auto it = g_qos.find(id); it != g_qos.end()) {
      *data = it->second;
      return true;
    }
  }
  const auto r = Api("GET", "/api/sessions/" + id + "?title_id=" + TitleId());
  if (r.status != 200) return false;
  try {
    *data = Unhex(json::parse(r.body).at("session").value("qos", ""));
  } catch (...) {
    return false;
  }
  return !data->empty();
}

// ------------------------------------------------------ friends' sessions --

namespace {

// XSESSION_CREATE flags that decide whether friends join through presence.
constexpr uint32_t kCreateUsesPresence = 0x00000002;
constexpr uint32_t kCreateJoinViaPresenceDisabled = 0x00000200;
constexpr auto kJoinableRefresh = std::chrono::seconds(5);

std::mutex g_joinable_mutex;
std::map<uint64_t, std::array<uint8_t, 8>> g_joinable;  // host XUID -> XNKID
std::map<uint64_t, std::string> g_host_gamertags;       // host XUID -> gamertag
std::chrono::steady_clock::time_point g_joinable_at;
bool g_joinable_listing = false;

void RefreshJoinable() {
  std::map<uint64_t, std::array<uint8_t, 8>> joinable;
  std::map<uint64_t, std::string> gamertags;
  const auto r = Api("GET", "/api/sessions?title_id=" + TitleId());
  if (r.status == 200) {
    try {
      for (const json& s : json::parse(r.body).value("sessions", json::array())) {
        const json host = s.value("host", json::object());
        const uint64_t xuid = std::strtoull(host.value("xuid", std::string("0")).c_str(), nullptr, 16);
        if (xuid && host.contains("gamertag")) gamertags[xuid] = host.value("gamertag", std::string());
        // A server that leaves the flags out: every listed session counts.
        const uint32_t flags = s.value("flags", kCreateUsesPresence);
        if (!(flags & kCreateUsesPresence) || (flags & kCreateJoinViaPresenceDisabled)) continue;
        const auto info = Unhex(s.value("info", ""));
        if (!xuid || info.size() < 8) continue;
        std::array<uint8_t, 8> kid{};
        std::memcpy(kid.data(), info.data(), kid.size());
        joinable[xuid] = kid;
      }
    } catch (...) {
    }
  }
  std::lock_guard lock(g_joinable_mutex);
  g_joinable = std::move(joinable);
  g_host_gamertags = std::move(gamertags);
  g_joinable_at = std::chrono::steady_clock::now();
  g_joinable_listing = false;
}

// With g_joinable_mutex held.
void RefreshJoinableIfStaleLocked() {
  if (!g_joinable_listing && std::chrono::steady_clock::now() - g_joinable_at >= kJoinableRefresh) {
    g_joinable_listing = true;
    std::thread(RefreshJoinable).detach();
  }
}

}  // namespace

void RefreshFriendSessions() {
  std::lock_guard lock(g_joinable_mutex);
  RefreshJoinableIfStaleLocked();
}

std::string HostGamertag(uint64_t xuid) {
  std::lock_guard lock(g_joinable_mutex);
  RefreshJoinableIfStaleLocked();
  auto it = g_host_gamertags.find(xuid);
  return it == g_host_gamertags.end() ? std::string() : it->second;
}

bool FriendJoinableSession(uint64_t xuid, uint8_t kid[8]) {
  std::lock_guard lock(g_joinable_mutex);
  RefreshJoinableIfStaleLocked();
  auto it = g_joinable.find(xuid);
  if (it == g_joinable.end()) return false;
  std::memcpy(kid, it->second.data(), it->second.size());
  return true;
}

}  // namespace rexglue_guide::sessions
