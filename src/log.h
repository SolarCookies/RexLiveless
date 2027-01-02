#pragma once
// The Guide's log category; Configure adds it to the logger.
//
// Without rexglue (REXGLUE_GUIDE_NATIVE) there is no rexglue logger: the lines go to the app's log through the native
// host (native.h Host::log), formatted with std::format.

#if REXGLUE_GUIDE_NATIVE

#include <format>
#include <string>

namespace rexglue_guide::native_log {
enum class Level { kInfo, kWarning, kError };
// To the app's log; any thread. Defined in native_host.cpp.
void Write(Level level, const std::string& text);
}  // namespace rexglue_guide::native_log

#define RG_INFO(...) ::rexglue_guide::native_log::Write(::rexglue_guide::native_log::Level::kInfo, std::format(__VA_ARGS__))
#define RG_WARN(...) ::rexglue_guide::native_log::Write(::rexglue_guide::native_log::Level::kWarning, std::format(__VA_ARGS__))
#define RG_ERROR(...) ::rexglue_guide::native_log::Write(::rexglue_guide::native_log::Level::kError, std::format(__VA_ARGS__))

#else

#include <rex/logging/log_category.h>

REXLOG_CATEGORY(guide, "Rexglue Guide and RexLiveless")
REXLOG_TABLE(kGuideLog, guide)

#define RG_INFO(...) REXLOG_CAT_INFO(::rex::log::guide, __VA_ARGS__)
#define RG_WARN(...) REXLOG_CAT_WARN(::rex::log::guide, __VA_ARGS__)
#define RG_ERROR(...) REXLOG_CAT_ERROR(::rex::log::guide, __VA_ARGS__)

#endif
