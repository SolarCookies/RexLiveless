# Rexglue Guide
#
#   include(thirdparty/rexglue_guide/CMakeLists.txt)
#   rexglue_guide_attach(<target>)   # after rexglue_setup_target(<target>)
#
# The sources compile straight into the game executable rather than a static
# library: the Guide defines XAM import functions, and only object files are
# sure to win over the rexglue runtime DLL's versions at link time.
#
# A project without rexglue (no rexglue_setup_target: a decompiled title, which
# is native code with no XAM imports to replace) gets the parts that need no
# runtime instead, and calls them itself through include/rexglue_guide/native.h.
# The target is compiled with REXGLUE_GUIDE_NATIVE=1 then. It needs ImGui and
# SDL3 on its include path, as the rexglue build has them.

# src/assets.cpp includes "<asset>.inc" for each file in assets/: the bytes as
# a comma-separated list, generated here since #embed needs clang 19.
function(_rexglue_guide_embed_assets target dir)
  set(inc_dir ${CMAKE_BINARY_DIR}/rexglue_guide_assets)
  file(GLOB_RECURSE asset_files CONFIGURE_DEPENDS ${dir}/assets/*)
  foreach(asset ${asset_files})
    file(RELATIVE_PATH rel ${dir}/assets ${asset})
    set(inc ${inc_dir}/${rel}.inc)
    if(NOT EXISTS ${inc} OR ${asset} IS_NEWER_THAN ${inc})
      file(READ ${asset} hex HEX)
      string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
      file(WRITE ${inc} "${hex}\n")
    endif()
  endforeach()
  target_include_directories(${target} PRIVATE ${inc_dir})
endfunction()

# The one source HTTPS has per system (src/http_tls.h).
if(WIN32)
  set(_REXGLUE_GUIDE_TLS_SOURCE http_tls_windows.cpp)
elseif(ANDROID)
  set(_REXGLUE_GUIDE_TLS_SOURCE http_tls_android.cpp)
elseif(NINTENDO_SWITCH)
  set(_REXGLUE_GUIDE_TLS_SOURCE http_tls_switch.cpp)
elseif(APPLE)
  enable_language(OBJCXX)
  set(_REXGLUE_GUIDE_TLS_SOURCE http_tls_apple.mm)
else()
  set(_REXGLUE_GUIDE_TLS_SOURCE http_tls_curl.cpp)
endif()

# Where sign ins are kept, per system (src/credentials.h).
if(WIN32)
  set(_REXGLUE_GUIDE_CREDENTIALS_SOURCE credentials_windows.cpp)
elseif(ANDROID OR NINTENDO_SWITCH)
  set(_REXGLUE_GUIDE_CREDENTIALS_SOURCE credentials_none.cpp)
else()
  set(_REXGLUE_GUIDE_CREDENTIALS_SOURCE credentials_posix.cpp)
endif()

# What the sources need of the system, whichever way they are attached.
function(_rexglue_guide_link_system target dir)
  if(WIN32)
    # The photo picker's Open dialog (src/file_picker.cpp), and the Credential Manager (src/credentials_windows.cpp).
    target_link_libraries(${target} PRIVATE comdlg32 ole32 advapi32)
  elseif(APPLE)
    set_source_files_properties(${dir}/src/http_tls_apple.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(${target} PRIVATE "-framework Foundation")
  elseif(NOT NINTENDO_SWITCH)
    # HTTPS loads the system's libcurl with dlopen (src/http_tls_curl.cpp).
    target_link_libraries(${target} PRIVATE ${CMAKE_DL_LIBS})
  endif()
endfunction()

# Without rexglue: the Guide, the mock and server backends for Live, the
# sockets and XNet core, the stats core, and the native host that runs them
# (src/native_*.cpp).
function(_rexglue_guide_attach_native target)
  set(dir ${CMAKE_CURRENT_FUNCTION_LIST_DIR})
  set(sources
    assets.cpp audio.cpp device_name.cpp discord_listener.cpp file_picker.cpp http.cpp image.cpp key_icons.cpp keyboard.cpp pad_style.cpp photo.cpp theme_background.cpp themes.cpp ui.cpp
    guide.cpp guide_account.cpp guide_delete_account.cpp guide_devices.cpp guide_discord.cpp guide_discord_account.cpp guide_draw.cpp guide_draw_list.cpp guide_friends.cpp guide_game_gamerpics.cpp guide_games.cpp guide_glass.cpp guide_input.cpp guide_menu_rows.cpp guide_menus.cpp guide_messages.cpp guide_pages.cpp guide_popups.cpp guide_preferences.cpp guide_themes.cpp
    live_sessions.cpp live_stats.cpp mock_backend.cpp net.cpp server_backend.cpp sockets.cpp
    native_guide.cpp native_host.cpp native_live.cpp native_message.cpp native_net.cpp native_stats.cpp native_title.cpp
    ${_REXGLUE_GUIDE_CREDENTIALS_SOURCE} ${_REXGLUE_GUIDE_TLS_SOURCE})
  list(TRANSFORM sources PREPEND ${dir}/src/)
  target_sources(${target} PRIVATE ${sources})
  _rexglue_guide_embed_assets(${target} ${dir})
  target_include_directories(${target} PRIVATE ${dir}/include ${dir}/third_party)
  target_compile_definitions(${target} PRIVATE REXGLUE_GUIDE_NATIVE=1)
  if(WIN32)
    set_source_files_properties(${sources} PROPERTIES COMPILE_DEFINITIONS _CRT_SECURE_NO_WARNINGS)
  endif()
  _rexglue_guide_link_system(${target} ${dir})
endfunction()

# The Guide's panels are glass when the game attaches RexGlass too, before or after the Guide.
function(_rexglue_guide_use_glass target)
  get_property(glass TARGET ${target} PROPERTY REXGLASS_ATTACHED)
  if(glass)
    target_compile_definitions(${target} PRIVATE REXGLUE_GUIDE_WITH_GLASS=1)
  endif()
endfunction()

function(rexglue_guide_attach target)
  if(NOT COMMAND rexglue_setup_target)
    _rexglue_guide_attach_native(${target})
    return()
  endif()
  set(dir ${CMAKE_CURRENT_FUNCTION_LIST_DIR})
  set(sources
    ${dir}/src/assets.cpp
    ${dir}/src/audio.cpp
    ${dir}/src/device_name.cpp
    ${dir}/src/discord_listener.cpp
    ${dir}/src/enumerator.cpp
    ${dir}/src/file_picker.cpp
    ${dir}/src/guest.cpp
    ${dir}/src/guide.cpp
    ${dir}/src/guide_account.cpp
    ${dir}/src/guide_config.cpp
    ${dir}/src/guide_delete_account.cpp
    ${dir}/src/guide_devices.cpp
    ${dir}/src/guide_discord.cpp
    ${dir}/src/guide_discord_account.cpp
    ${dir}/src/guide_draw.cpp
    ${dir}/src/guide_draw_list.cpp
    ${dir}/src/guide_friends.cpp
    ${dir}/src/guide_game_gamerpics.cpp
    ${dir}/src/guide_games.cpp
    ${dir}/src/guide_glass.cpp
    ${dir}/src/guide_input.cpp
    ${dir}/src/guide_menus.cpp
    ${dir}/src/guide_menu_rows.cpp
    ${dir}/src/guide_messages.cpp
    ${dir}/src/guide_pages.cpp
    ${dir}/src/guide_popups.cpp
    ${dir}/src/guide_preferences.cpp
    ${dir}/src/guide_rexglue.cpp
    ${dir}/src/guide_themes.cpp
    ${dir}/src/${_REXGLUE_GUIDE_CREDENTIALS_SOURCE}
    ${dir}/src/http.cpp
    ${dir}/src/${_REXGLUE_GUIDE_TLS_SOURCE}
    ${dir}/src/image.cpp
    ${dir}/src/input.cpp
    ${dir}/src/key_icons.cpp
    ${dir}/src/keyboard.cpp
    ${dir}/src/live_sessions.cpp
    ${dir}/src/live_sessions_xam.cpp
    ${dir}/src/live_stats.cpp
    ${dir}/src/live_stats_xam.cpp
    ${dir}/src/live_storage.cpp
    ${dir}/src/mock_backend.cpp
    ${dir}/src/net.cpp
    ${dir}/src/net_xam.cpp
    ${dir}/src/pad_style.cpp
    ${dir}/src/photo.cpp
    ${dir}/src/server_backend.cpp
    ${dir}/src/sockets.cpp
    ${dir}/src/theme_background.cpp
    ${dir}/src/themes.cpp
    ${dir}/src/ui.cpp
    ${dir}/src/xam_keyboard.cpp
    ${dir}/src/xam_live.cpp
  )
  target_sources(${target} PRIVATE ${sources})
  _rexglue_guide_embed_assets(${target} ${dir})
  # The Guide reads its settings with getenv, which MSVC's CRT marks deprecated
  # in favour of _dupenv_s (Windows only).
  if(WIN32)
    set_source_files_properties(${sources} PROPERTIES COMPILE_DEFINITIONS _CRT_SECURE_NO_WARNINGS)
  endif()
  _rexglue_guide_link_system(${target} ${dir})
  target_include_directories(${target} PRIVATE ${dir}/include ${dir}/third_party)
  # Checked once every module is attached; a deferred call reads its arguments when it runs, so the name goes in now.
  cmake_language(EVAL CODE "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL _rexglue_guide_use_glass [[${target}]])")
endfunction()
