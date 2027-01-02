// Xbox LIVE sessions and invites for a recompiled title: the XGI messages
// (app 0xFB) it sends with XMsgStartIORequest, marshaled from guest memory
// onto the sessions core (live_sessions.cpp), and the search results laid out
// in its buffer. Built only for a recompiled title.

#include "live_sessions.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "guest.h"
#include "live.h"
#include "live_stats.h"
#include "log.h"

using namespace rexglue_guide::guest;

namespace rexglue_guide::sessions {
namespace {

constexpr uint32_t kSuccess = 0;
constexpr uint32_t kIoPending = 997;

void Complete(PPCContext& ctx, uint32_t overlapped, uint32_t result) {
  if (overlapped) {
    CompleteOverlapped(overlapped, result);
    return Return(ctx, kIoPending);
  }
  Return(ctx, result);
}

// ----------------------------------------------------------- XGI handlers --

uint32_t SessionCreate(const uint8_t* buf) {
  const uint32_t flags = Load32(buf + 4);
  uint8_t* info = At(Load32(buf + 0x14));
  uint8_t* nonce = At(Load32(buf + 0x18));
  SessionInfo session{};
  if (info) std::memcpy(session.data(), info, session.size());
  uint64_t made_nonce = 0;
  const uint32_t result = Create(Load32(buf + 0), flags, Load32(buf + 8), Load32(buf + 0xC), info ? &session : nullptr, &made_nonce);
  if (flags & 1) {  // XSESSION_CREATE_HOST: the info and nonce the host made
    if (info) std::memcpy(info, session.data(), session.size());
    if (nonce) Store64(nonce, made_nonce);
  }
  return result;
}

uint32_t SessionModify(const uint8_t* buf) {
  return Modify(Load32(buf), Load32(buf + 4), Load32(buf + 8), Load32(buf + 0xC) & 0xFFFF);
}

uint32_t SessionMembers(const uint8_t* buf, int sign) {
  return Members(Load32(buf), int(Load32(buf + 4)), sign);
}

uint32_t SessionDelete(const uint8_t* buf) {
  return Delete(Load32(buf));
}

void CaptureContext(const uint8_t* buf) {
  SetContext(Load32(buf + 16), Load32(buf + 20));
}

void CaptureProperty(const uint8_t* buf) {
  SetProperty(Load32(buf + 16), At(Load32(buf + 24)), Load32(buf + 20));
}

// XUserGetContext: this title passes XUSER_CONTEXT* at +0x14.
uint32_t GetContext(const uint8_t* buf) {
  uint8_t* context = At(Load32(buf + 0x14));
  if (!context) return kSuccess;
  Store32(context + 4, sessions::GetContext(Load32(context)));
  return kSuccess;
}

// Guest memory for search results' properties, contexts and strings: after
// the results in the title's buffer while it lasts, then the system heap.
struct ResultSpace {
  uint32_t next, end;
  uint32_t Alloc(uint32_t size) {
    size = (size + 7) & ~7u;
    if (next + size <= end) {
      const uint32_t p = next;
      next += size;
      return p;
    }
    return SystemHeapAlloc(size);
  }
};

// One XSESSION_SEARCHRESULT (0x5C) laid out from a session the server listed,
// with its properties and contexts.
void WriteSearchResult(const Found& found, uint32_t res_ptr, ResultSpace& space) {
  uint8_t* res = At(res_ptr);
  std::memset(res, 0, 0x5C);
  std::memcpy(res, found.info.data(), found.info.size());
  Store32(res + 0x3C, found.open_public);
  Store32(res + 0x40, found.open_private);
  Store32(res + 0x44, found.filled_public);
  Store32(res + 0x48, found.filled_private);

  const uint32_t props_ptr = space.Alloc(uint32_t(found.properties.size()) * 0x18);
  for (size_t p = 0; p < found.properties.size(); ++p) {
    const Property& prop = found.properties[p];
    uint8_t* dst = At(props_ptr + uint32_t(p) * 0x18);
    std::memset(dst, 0, 0x18);
    Store32(dst, prop.id);
    dst[8] = prop.type;
    if (prop.type == 4 || prop.type == 6) {
      const uint32_t data_ptr = space.Alloc(std::max<uint32_t>(2, uint32_t(prop.data.size())));
      std::memcpy(At(data_ptr), prop.data.data(), prop.data.size());
      Store32(dst + 0x10, uint32_t(prop.data.size()));
      Store32(dst + 0x14, data_ptr);
    } else {
      std::memcpy(dst + 0x10, prop.value.data(), 8);
    }
  }
  Store32(res + 0x4C, uint32_t(found.properties.size()));
  Store32(res + 0x54, props_ptr);

  const uint32_t ctx_ptr = space.Alloc(uint32_t(found.contexts.size()) * 8);
  for (size_t c = 0; c < found.contexts.size(); ++c) {
    Store32(At(ctx_ptr + uint32_t(c) * 8), found.contexts[c].first);
    Store32(At(ctx_ptr + uint32_t(c) * 8 + 4), found.contexts[c].second);
  }
  Store32(res + 0x50, uint32_t(found.contexts.size()));
  Store32(res + 0x58, ctx_ptr);
}

// The search's filter properties (XUSER_PROPERTY, 0x18 each) and contexts
// (XUSER_CONTEXT, 8 each), as the core takes them.
std::vector<Property> FilterProperties(const uint8_t* filter, uint32_t count) {
  std::vector<Property> props;
  for (uint32_t f = 0; filter && f < count && f < 32; ++f) {
    const uint8_t* fp = filter + f * 0x18;
    Property p{Load32(fp), fp[8], {}, {}};
    std::memcpy(p.value.data(), fp + 0x10, 8);
    props.push_back(p);
  }
  return props;
}

std::vector<Context> FilterContexts(const uint8_t* filter, uint32_t count) {
  std::vector<Context> contexts;
  for (uint32_t f = 0; filter && f < count && f < 32; ++f) contexts.push_back({Load32(filter + f * 8), Load32(filter + f * 8 + 4)});
  return contexts;
}

// Lays results out in the title's buffer: header {count, results}, the
// XSESSION_SEARCHRESULTs (0x5C each), then their properties and contexts.
uint32_t SessionSearch(const uint8_t* buf) {
  const uint32_t max_results = Load32(buf + 8);
  const uint32_t num_props = Load16(buf + 12), num_ctx = Load16(buf + 14);
  const uint8_t* filter_props = At(Load32(buf + 16));
  const uint8_t* filter_ctx = At(Load32(buf + 20));
  const uint32_t out_ptr = Load32(buf + 28);
  const uint32_t out_size = Load32(buf + 24);
  uint8_t* out = At(out_ptr);
  if (!out) return kSuccess;
  Store32(out, 0);
  Store32(out + 4, 0);

  const std::vector<Found> found = Search(max_results, FilterProperties(filter_props, num_props), FilterContexts(filter_ctx, num_ctx));
  const uint32_t count = uint32_t(found.size());
  const uint32_t results_ptr = out_ptr + 8;
  ResultSpace space{results_ptr + count * 0x5C, out_ptr + out_size};
  for (uint32_t i = 0; i < count; ++i) WriteSearchResult(found[i], results_ptr + i * 0x5C, space);
  Store32(out, count);
  Store32(out + 4, count ? results_ptr : 0);
  return kSuccess;
}

// XSessionSearchByID: {user, XNKID (8, unaligned at +4), results buffer size,
// XSESSION_SEARCHRESULT_HEADER*}. Joining a friend's game (Nuts & Bolts finds
// the session its presence named this way): the session from the server, or
// no results when it has ended.
uint32_t SessionSearchById(const uint8_t* buf) {
  const uint32_t out_size = Load32(buf + 12);
  const uint32_t out_ptr = Load32(buf + 16);
  uint8_t* out = At(out_ptr);
  if (!out) return kSuccess;
  Store32(out, 0);
  Store32(out + 4, 0);
  const std::optional<Found> found = SearchById(buf + 4);
  if (!found) return kSuccess;
  const uint32_t results_ptr = out_ptr + 8;
  ResultSpace space{results_ptr + 0x5C, out_ptr + out_size};
  WriteSearchResult(*found, results_ptr, space);
  Store32(out, 1);
  Store32(out + 4, results_ptr);
  return kSuccess;
}

}  // namespace

bool AcceptInvite(const std::string& session_id, uint64_t inviter, std::string* error) {
  if (!StoreAcceptedInvite(session_id, inviter, error)) return false;
  // XN_LIVE_INVITE_ACCEPTED for user 0; the title then asks for the details.
  Broadcast(0x02000002, 0);
  return true;
}

// XInviteGetAcceptedInfo: arg list entry 1 points at the title's XINVITE_INFO.
bool FillAcceptedInvite(uint32_t args_ptr) {
  const uint8_t* args = At(args_ptr);
  if (!args) return false;
  uint8_t* out = At(uint32_t(Load64(args + 16 + 8)));
  const std::optional<AcceptedInvite> invite = PendingInvite();
  if (!out || !invite) return false;
  std::memset(out, 0, 0x54);
  Store64(out + 0x00, live::Snapshot().me.xuid);
  Store64(out + 0x08, invite->inviter);
  Store32(out + 0x10, RunningTitleId());
  std::memcpy(out + 0x14, invite->info.data(), invite->info.size());
  Store32(out + 0x50, 1);  // fFromGameInvite
  return true;
}

}  // namespace rexglue_guide::sessions

using namespace rexglue_guide::sessions;

// XMsgStartIORequest(app, message, overlapped, buffer, length)
extern "C" REX_FUNC(__imp__XMsgStartIORequest) {
  const uint32_t app = ctx.r3.u32, message = ctx.r4.u32, overlapped = ctx.r5.u32;
  const uint8_t* buf = At(ctx.r6.u32);
  const bool signed_in = rexglue_guide::live::Snapshot().signed_in;
  if (app == 0xFB && buf) {
    switch (message) {
      case 0x000B0006:  // XUserSetContextEx: remember for advertising
        CaptureContext(buf);
        break;
      case 0x000B0007:  // XUserSetPropertyEx
        CaptureProperty(buf);
        break;
      case 0x000B0041:  // XUserGetContext
        return Complete(ctx, overlapped, GetContext(buf));
      case 0x000B0010:
        if (signed_in) return Complete(ctx, overlapped, SessionCreate(buf));
        break;
      case 0x000B0011:
        if (signed_in) return Complete(ctx, overlapped, SessionDelete(buf));
        break;
      case 0x000B0012:
        if (signed_in) return Complete(ctx, overlapped, SessionMembers(buf, 1));
        break;
      case 0x000B0013:
        if (signed_in) return Complete(ctx, overlapped, SessionMembers(buf, -1));
        break;
      case 0x000B0018:
        if (signed_in) return Complete(ctx, overlapped, SessionModify(buf));
        break;
      case 0x000B0014:  // start
      case 0x000B0015:  // end
      case 0x000B001E:  // migrate host
        if (signed_in) return Complete(ctx, overlapped, 0);
        break;
      case 0x000B001C:
        if (signed_in) return Complete(ctx, overlapped, SessionSearch(buf));
        break;
      case 0x000B001B:  // XSessionSearchByID
        if (signed_in) return Complete(ctx, overlapped, SessionSearchById(buf));
        break;
      case 0x000B0021:  // XUserReadStats
        if (signed_in) return Complete(ctx, overlapped, rexglue_guide::stats::ReadStats(buf));
        break;
      case 0x000B0025:  // XSessionWriteStats
        if (signed_in) return Complete(ctx, overlapped, rexglue_guide::stats::WriteStats(buf));
        break;
      default:
        break;
    }
  }
  if (app == 0xFC && message == 0x00050002 && signed_in) {
    // XInviteSend from the title. The marshaled arguments aren't decoded yet;
    // invites go out from the Guide instead.
    RG_INFO("RexLiveless: XInviteSend buffer {:08X} length {}", ctx.r6.u32, ctx.r7.u32);
    return Complete(ctx, overlapped, 0);
  }
  CallOriginal("__imp__XMsgStartIORequest", ctx, base);
}
