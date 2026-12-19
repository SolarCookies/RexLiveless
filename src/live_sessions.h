#pragma once
// Xbox LIVE sessions and invites, backed by RexLiveless (live_sessions.cpp).
// The rexglue runtime's XGI messages marshal onto these from guest memory
// (live_sessions_xam.cpp); a native host calls them through native.h.
//
// Values keep the console's byte order: an XUSER_DATA value is its 8 bytes as
// a console lays the union out (big-endian), a string or blob property its
// bytes (UTF-16BE for a string). The server keeps them as they are, so every
// copy of a title reads them back the same way.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rexglue_guide::sessions {

// XSESSION_INFO: the session id (XNKID), its host's XNADDR and its key.
using SessionInfo = std::array<uint8_t, 60>;

// A property a session advertises (XUSER_PROPERTY): its id, its XUSER_DATA
// type (the id's top four bits), the value's 8 bytes (big-endian) and, for a
// string or a blob, its bytes.
struct Property {
  uint32_t id = 0;
  uint8_t type = 0;
  std::array<uint8_t, 8> value{};
  std::vector<uint8_t> data;
};

// A context (XUSER_CONTEXT): its id and value.
using Context = std::pair<uint32_t, uint32_t>;

// ---------------------------------------------------- the title's sessions --

// XSessionCreate, for the title's handle of the session. The host (flags bit
// 0, XSESSION_CREATE_HOST) makes its info (a new id, this copy's XNADDR, a
// key) and a nonce and publishes the session; a joiner gives the info it
// found. *info and *nonce (when given) take the host's.
uint32_t Create(uint32_t handle, uint32_t flags, uint32_t slots_public, uint32_t slots_private, SessionInfo* info, uint64_t* nonce);
// XSessionModify: its flags and slots.
uint32_t Modify(uint32_t handle, uint32_t flags, uint32_t slots_public, uint32_t slots_private);
// XSessionJoin* (sign 1) and XSessionLeave* (sign -1): `count` players filled
// or freed.
uint32_t Members(uint32_t handle, int count, int sign);
// XSessionDelete: the session forgotten, and taken off the server when hosted.
uint32_t Delete(uint32_t handle);

// XUserSetContext and XUserSetProperty: what the title's sessions advertise.
// `value` is the property's bytes as the title gives them (see above).
void SetContext(uint32_t id, uint32_t value);
void SetProperty(uint32_t id, const uint8_t* value, uint32_t size);
// XUserGetContext: the value set for a context, 0 when none was.
uint32_t GetContext(uint32_t id);

// A session the server lists: its info, its open and filled slots, its
// properties (the host's, those every title expects, then any the search
// filtered on that the host didn't set) and its contexts (likewise).
struct Found {
  SessionInfo info{};
  uint32_t open_public = 0, open_private = 0;
  uint32_t filled_public = 0, filled_private = 0;
  std::vector<Property> properties;
  std::vector<Context> contexts;
};

// XSessionSearch: up to max_results of the title's sessions others host, the
// filters' properties and contexts filled in where a host left them out.
std::vector<Found> Search(uint32_t max_results, const std::vector<Property>& filter_properties, const std::vector<Context>& filter_contexts);
// XSessionSearchByID: the session with that id, or none once it has ended.
std::optional<Found> SearchById(const uint8_t kid[8]);

// Hex session id of the LIVE session this title hosts, or empty.
std::string HostedSessionId();

// This start of the game (random hex). Sessions are published under it, and the
// presence heartbeat carries it: the server keeps a run's sessions while that
// run keeps syncing, and drops those of a run that stopped (a game killed or
// crashed never deletes its own).
const std::string& RunId();

// ---------------------------------------------------------------- invites --

// An invite the player accepted: who sent it and the session's info.
struct AcceptedInvite {
  uint64_t inviter = 0;
  SessionInfo info{};
};

// Fetches the invited session and keeps it as the accepted invite (the
// rexglue Guide then tells the title, XN_LIVE_INVITE_ACCEPTED); false with
// *error set when it can't be joined.
bool StoreAcceptedInvite(const std::string& session_id, uint64_t inviter, std::string* error);
// The invite the player accepted last, if any.
std::optional<AcceptedInvite> PendingInvite();

// Invites a friend (by XUID) to the session this title hosts, in the
// background. False when nothing is hosted or the XUID is no friend.
bool SendInvite(uint64_t xuid);

// rexglue only (live_sessions_xam.cpp): AcceptInvite, then tells the title.
bool AcceptInvite(const std::string& session_id, uint64_t inviter, std::string* error);

// XInviteGetAcceptedInfo (XLiveBase 0x58023) with its marshaled arguments.
// rexglue only (live_sessions_xam.cpp).
bool FillAcceptedInvite(uint32_t args_ptr);

// -------------------------------------------------------------------- QoS --

// QoS data a host answers probes for its session with (XNetQosListen), keyed
// by XNKID. Joiners read it with XNetQosLookup; some titles need it to join
// from an invite. Publish runs in the background; Fetch blocks briefly.
void PublishQos(const uint8_t kid[8], std::vector<uint8_t> data);
bool FetchQos(const uint8_t kid[8], std::vector<uint8_t>* data);

// ------------------------------------------------------ friends' sessions --

// The session a friend (by XUID) hosts in this title that friends may join
// through presence, for the friends list's join state: its XNKID, or false.
// Answers from a list refreshed in the background, so it never waits.
bool FriendJoinableSession(uint64_t xuid, uint8_t kid[8]);
// Refreshes that list in the background when it is stale, so it is ready
// before a title first lists friends.
void RefreshFriendSessions();

// The gamertag of a player hosting a session of this title, from the same
// list; empty when not known.
std::string HostGamertag(uint64_t xuid);

}  // namespace rexglue_guide::sessions
