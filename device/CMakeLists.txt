# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# The Fathom player for the H2, cross-compiled by Buildroot (package fathom-player):
# one static binary that runs from the SD card. LVGL is fetched at the same
# pinned version as the simulator.
cmake_minimum_required(VERSION 3.20)
project(fathom_device C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(FATHOM_ROOT ${ROOT})
include(${ROOT}/cmake/fathom_sources.cmake)       # (the app's files, listed once: the Mac's build reads it too)

include(FetchContent)
set(LV_CONF_PATH ${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h CACHE FILEPATH "LVGL config" FORCE)
set(LV_CONF_BUILD_DISABLE_EXAMPLES ON CACHE BOOL "" FORCE)
set(LV_CONF_BUILD_DISABLE_DEMOS ON CACHE BOOL "" FORCE)
set(LV_CONF_BUILD_DISABLE_THORVG_INTERNAL ON CACHE BOOL "" FORCE)
FetchContent_Declare(lvgl
  GIT_REPOSITORY https://github.com/lvgl/lvgl.git
  GIT_TAG        v9.2.2
  GIT_SHALLOW    TRUE
  # our fixes (patches/lvgl)
  PATCH_COMMAND sh ${ROOT}/patches/lvgl/apply.sh)
FetchContent_MakeAvailable(lvgl)
# MIPS code for an executable: GCC's default, -mshared, is code fit for a shared
# library, every call and global reached through the GOT ($gp, $t9) with $gp
# set up again around calls. The player is static: -mno-shared -mplt gives direct
# calls (jal) and absolute addresses, about a sixth smaller and fewer loads.
# (Not for fathom-avrcp, which is dynamic.)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^mips")
  set(FATHOM_EXE_CODE -mno-shared -mplt)
endif()
# Each function in its own section, so the link keeps only those used (--gc-sections)
target_compile_options(lvgl PRIVATE -ffunction-sections -fdata-sections ${FATHOM_EXE_CODE})
# LVGL in the player's link-time optimisation too: its many small getters
# (lv_obj_get_style_*, lv_area_*) inlined into the code that calls them across
# files. CMake then archives it with gcc-ar, which the LTO objects need.
set_property(TARGET lvgl PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
# No stack protector where nothing from outside is parsed (the review's
# decision 7, 2026-12-01; review-player-size.md 12): LVGL's widgets, drawing and
# lists (fewer instructions in its hottest getters), and the player's SQLite
# (external.mk). Kept where LVGL reads a file: its image and font loaders
# (src/libs: tiny_ttf for the themes' and language packs' fonts) and its binary
# font loader. (Buildroot's -fstack-protector-strong comes first in the
# compiler's arguments, so -fno-stack-protector here wins, and a file's own
# options come after the target's.)
target_compile_options(lvgl PRIVATE -fno-stack-protector)
file(GLOB_RECURSE FATHOM_LVGL_READERS ${lvgl_SOURCE_DIR}/src/libs/*.c)
list(APPEND FATHOM_LVGL_READERS ${lvgl_SOURCE_DIR}/src/font/lv_binfont_loader.c)
set_source_files_properties(${FATHOM_LVGL_READERS} TARGET_DIRECTORY lvgl
                            PROPERTIES COMPILE_OPTIONS -fstack-protector-strong)

find_package(PkgConfig REQUIRED)
# vorbisidec: Tremor, the integer Vorbis decoder (app/audio/vorbis.c)
pkg_check_modules(DEPS REQUIRED sqlite3 flac libmpg123 libjpeg libavformat libavcodec libavutil vorbisidec)
# FFmpeg's https is mbedTLS (radio); its pkg-config names only -lmbedtls, and a
# static link needs the other two after it
pkg_check_modules(MBEDTLS QUIET mbedtls mbedx509 mbedcrypto)
if(MBEDTLS_FOUND)
  set(DEPS_STATIC_LDFLAGS ${DEPS_STATIC_LDFLAGS} -lmbedtls -lmbedx509 -lmbedcrypto)
endif()

# The board: our own kernel's DRM display and the PB5 output switch.
set(FATHOM_BOARD_SOURCES disp_drm.c audio_route.c)

add_executable(fathom-player
  main.c early.c output.c usbmode.c clockset.c updates.c radiohooks.c power.c bgscan.c packs.c levelling.c input.c uac_relay.c bt.c wifi.c share.c ssh.c shell.c tlscert.c radiometa.c out_router.c ff_trim.c jpeg_trim.c updater.c uninstaller.c ${ROOT}/app/audio/out_bt.c ${FATHOM_BOARD_SOURCES}
  ${FATHOM_SRC_CORE}
  ${FATHOM_SRC_LIBRARY_BASE} ${FATHOM_SRC_LIBRARY}
  ${FATHOM_SRC_SHUFFLE}
  ${FATHOM_SRC_DECODE} ${FATHOM_SRC_FFMPEG}
  ${FATHOM_SRC_NET}
  ${ROOT}/app/sys/hibyupt.c
  ${ROOT}/app/sys/md5.c
  ${ROOT}/app/sys/uninstall.c
  ${FATHOM_SRC_ENGINE}
  ${ROOT}/app/audio/out_alsa.c
  ${ROOT}/app/audio/pcmring.c
  ${ROOT}/app/audio/mixer_alsa.c
  ${FATHOM_SRC_PLAYER}
  ${FATHOM_SRC_UI_BASE}
  ${FATHOM_SRC_UI})
target_include_directories(fathom-player PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${ROOT}/app ${ROOT}/third_party ${DEPS_STATIC_INCLUDE_DIRS})
# The interface's screens without the stack protector too (decision 7): they
# handle no bytes from outside themselves (tags, playlists, feeds and themes
# come parsed by the library, net/ and theme.c/layout.c, which keep it). Not
# fonts.c (it reads a font's tables) or assets.c (it loads the theme's files).
set(FATHOM_UI_NO_SSP ${FATHOM_SRC_UI})
list(FILTER FATHOM_UI_NO_SSP EXCLUDE REGEX "/(fonts|assets)\\.c$")
set_source_files_properties(${FATHOM_UI_NO_SSP} PROPERTIES COMPILE_OPTIONS -fno-stack-protector)
# 32 MiB of RAM: JPEG covers decode pre-scaled (libjpeg); PNGs are capped; small SQLite cache.
# The version shown in Settings > About: git describe of the tree being built.
execute_process(COMMAND git -C ${ROOT} describe --always --dirty
                OUTPUT_VARIABLE FATHOM_GIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT FATHOM_GIT)
  set(FATHOM_GIT "unknown")
endif()
target_compile_definitions(fathom-player PRIVATE
  "FATHOM_VERSION=\"${FATHOM_GIT}\""
  FATHOM_HAVE_LIBJPEG
  FATHOM_HAVE_FFMPEG
  FATHOM_HAVE_VORBIS FATHOM_VORBIS_TREMOR
  $<$<BOOL:${MBEDTLS_FOUND}>:FATHOM_HAVE_MBEDTLS>
  FATHOM_ART_MAX_PIXELS=1200000LL
  FATHOM_JPEG_MAX_MEMORY=4194304L
  FATHOM_ART_MAX_FILE=4194304L
  "FATHOM_SQLITE_CACHE=\"-512\""
  FATHOM_SQLITE_NO_TRACE)   # (its SQLite is built without tracing: external.mk)
target_compile_options(fathom-player PRIVATE -Wall -Wextra -Wno-unused-parameter -ffunction-sections -fdata-sections ${FATHOM_EXE_CODE})
set_source_files_properties(${ROOT}/app/library/stb_impl.c PROPERTIES COMPILE_OPTIONS "-w")
# The player's cold code built for size: start-up, settings, the network, the
# updater, Wi-Fi, Bluetooth and SSH control, radio lists and metadata, tags,
# cue sheets and playlists, themes, fonts and icons, and the screens (ui.c
# builds and fills them, a little work per key; LVGL draws them). Decoding,
# the engine and outputs, the display, input, the scan's walk and cover
# scaling, and image decoding stay at -O2.
set_property(SOURCE main.c early.c output.c usbmode.c clockset.c updates.c radiohooks.c power.c bgscan.c packs.c levelling.c bt.c wifi.c share.c ssh.c shell.c tlscert.c radiometa.c updater.c
  ${ROOT}/app/core/settings.c ${ROOT}/app/core/lang.c
  ${ROOT}/app/library/tags.c ${ROOT}/app/library/cue.c ${ROOT}/app/library/playlist.c
  ${ROOT}/app/shuffle/shuffle.c
  ${ROOT}/app/net/http.c ${ROOT}/app/net/json.c ${ROOT}/app/net/radiodir.c ${ROOT}/app/net/radioicon.c
  ${ROOT}/app/net/podcast.c ${ROOT}/app/net/podsync.c ${ROOT}/app/net/coverfind.c ${ROOT}/app/net/netclock.c
  ${ROOT}/app/net/unzip.c ${ROOT}/app/net/update.c ${ROOT}/app/net/packfetch.c ${ROOT}/app/net/lyricfind.c
  ${ROOT}/app/library/lyrics.c
  ${ROOT}/app/player/player.c ${ROOT}/app/player/radio.c ${ROOT}/app/player/rfmeta.c
  ${ROOT}/app/ui/theme.c ${ROOT}/app/ui/fonts.c ${ROOT}/app/ui/assets.c ${ROOT}/app/ui/ui.c
  ${ROOT}/app/ui/ui_graphs.c ${ROOT}/app/ui/ui_lyrics.c ${ROOT}/app/ui/layout.c
  ${ROOT}/app/ui/ui_covers.c ${ROOT}/app/ui/ui_rows.c ${ROOT}/app/ui/ui_home.c
  ${ROOT}/app/ui/ui_flow.c ${ROOT}/app/ui/ui_coverfind.c ${ROOT}/app/ui/ui_eq.c
  ${ROOT}/app/ui/ui_theme_edit.c ${ROOT}/app/ui/ui_radio.c ${ROOT}/app/ui/ui_podcasts.c
  ${ROOT}/app/ui/ui_clock.c ${ROOT}/app/ui/ui_overlays.c ${ROOT}/app/ui/ui_typing.c
  ${ROOT}/app/ui/ui_scroll.c ${ROOT}/app/ui/ui_context.c ${ROOT}/app/ui/ui_settings.c
  ${ROOT}/app/ui/ui_pane.c
  ${ROOT}/app/ui/ui_grid.c
  APPEND PROPERTY COMPILE_OPTIONS -Os)
# Link-time optimisation of the player's own code (the libraries are plain
# objects): calls across its files inlined or dropped, 22 KB less. Each file
# keeps its -O level.
target_compile_options(fathom-player PRIVATE -flto)
target_link_options(fathom-player PRIVATE -static -Wl,--gc-sections -flto=auto)
# The player's code in the order a session uses it (text-order.ld, made by
# tools/layout/layout.py): the H2 keeps only the pages it runs in memory, and
# a session's ~0.9 MB of functions were scattered over 1.6 MB of them.
# -ffunction-sections here too: LTO's code in a section a function, so it can
# be placed. A name the list has and the build doesn't is just not placed.
# (Another list for a measurement, tools/layout's spread one: FATHOM_TEXT_ORDER in
# the environment when the build is configured; not kept in the build's cache,
# so a release build never gets it by accident.)
set(text_order "${CMAKE_CURRENT_SOURCE_DIR}/text-order.ld")
if(DEFINED ENV{FATHOM_TEXT_ORDER})
  set(text_order "$ENV{FATHOM_TEXT_ORDER}")
  message(STATUS "fathom-player: code order from ${text_order}")
endif()
target_link_options(fathom-player PRIVATE -ffunction-sections "-Wl,--section-ordering-file=${text_order}")
set_property(TARGET fathom-player APPEND PROPERTY LINK_DEPENDS "${text_order}")
# The certificate bundle parsed once for all of FFmpeg's HTTPS connections
# (app/net/tls_wrap.c: FFmpeg's calls to mbedTLS are redirected to it)
if(MBEDTLS_FOUND)
  target_sources(fathom-player PRIVATE ${ROOT}/app/net/tls_wrap.c)
  target_compile_definitions(fathom-player PRIVATE FATHOM_TLS_WRAP)
  target_link_options(fathom-player PRIVATE
    -Wl,--wrap=mbedtls_x509_crt_parse_file -Wl,--wrap=mbedtls_x509_crt_free)
endif()
# DNS answers kept a while (app/net/dnscache.c): every lookup in the player,
# FFmpeg's included, goes through it
target_sources(fathom-player PRIVATE ${ROOT}/app/net/dnscache.c)
# A profiling build (tools/prof: where the CPU goes, with FATHOM_PROF=FILE at run
# time): only a test build made with -DFATHOM_PROF=ON, never the release.
option(FATHOM_PROF "link tools/prof's sampling profiler into fathom-player" OFF)
if(FATHOM_PROF)
  target_sources(fathom-player PRIVATE ${ROOT}/tools/prof/prof.c)
endif()
set_property(SOURCE ${ROOT}/app/net/dnscache.c APPEND PROPERTY COMPILE_DEFINITIONS DNSCACHE_WRAP)
target_link_options(fathom-player PRIVATE -Wl,--wrap=getaddrinfo -Wl,--wrap=freeaddrinfo)
# z: the updater's unzip (app/net/unzip.c), the zlib FFmpeg already links
target_link_libraries(fathom-player PRIVATE lvgl ${DEPS_STATIC_LDFLAGS} z pthread m)
install(TARGETS fathom-player RUNTIME DESTINATION bin)

# Bit-perfect checks (tools/bitperfect): plays files through the player's engine
# and ALSA output, recording what reaches the card. Not installed; copied by hand.
add_executable(fathom-bitperfect
  ${ROOT}/tools/bitperfect/bp_play.c
  ${FATHOM_SRC_DECODE_TOOL}
  ${ROOT}/app/audio/engine.c
  ${ROOT}/app/audio/meter.c
  ${ROOT}/app/audio/eq.c
  ${ROOT}/app/audio/tempo.c
  ${ROOT}/app/audio/crossfeed.c
  ${ROOT}/app/audio/out_alsa.c
  ${ROOT}/app/audio/pcmring.c
  ${ROOT}/app/audio/mixer_alsa.c)
target_include_directories(fathom-bitperfect PRIVATE ${ROOT}/app ${DEPS_STATIC_INCLUDE_DIRS})
target_compile_options(fathom-bitperfect PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(fathom-bitperfect PRIVATE FATHOM_HAVE_FFMPEG FATHOM_HAVE_VORBIS FATHOM_VORBIS_TREMOR)
target_link_options(fathom-bitperfect PRIVATE -static)
target_link_libraries(fathom-bitperfect PRIVATE ${DEPS_STATIC_LDFLAGS} pthread m)

# Library scan without the UI (tools/fathom-scan): tags, formats and cover art of a
# folder into a database. Not installed; copied by hand.
add_executable(fathom-scan
  ${ROOT}/tools/fathom-scan/main.c
  ${ROOT}/app/core/intern.c
  ${ROOT}/app/core/lang.c
  ${ROOT}/app/core/rng.c
  ${ROOT}/app/core/fsafe.c
  ${FATHOM_SRC_LIBRARY_BASE} ${FATHOM_SRC_LIBRARY}
  ${FATHOM_SRC_SHUFFLE}
  ${FATHOM_SRC_DECODE} ${FATHOM_SRC_FFMPEG}
  ${ROOT}/app/audio/loudness.c)
target_include_directories(fathom-scan PRIVATE ${ROOT}/app ${ROOT}/third_party ${DEPS_STATIC_INCLUDE_DIRS})
# (the player's cover limits: what it measures is what the player does)
target_compile_definitions(fathom-scan PRIVATE FATHOM_HAVE_FFMPEG FATHOM_HAVE_LIBJPEG FATHOM_HAVE_VORBIS FATHOM_VORBIS_TREMOR
  FATHOM_ART_MAX_PIXELS=1200000LL FATHOM_JPEG_MAX_MEMORY=4194304L FATHOM_ART_MAX_FILE=4194304L FATHOM_SQLITE_NO_TRACE)
target_link_options(fathom-scan PRIVATE -static)
target_link_libraries(fathom-scan PRIVATE ${DEPS_STATIC_LDFLAGS} pthread m)

# Levelling's loudness measurement, timed, against 0.8.3's (tools/rg-bench).
# Not installed; copied by hand.
add_executable(fathom-rg-bench
  ${ROOT}/tools/rg-bench/main.c
  ${ROOT}/tools/rg-bench/loudness_v1.c
  ${ROOT}/tools/rg-bench/loudness_ref.c
  ${ROOT}/app/audio/loudness.c
  ${FATHOM_SRC_DECODE_TOOL})
target_include_directories(fathom-rg-bench PRIVATE ${ROOT}/app ${DEPS_STATIC_INCLUDE_DIRS})
target_compile_options(fathom-rg-bench PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(fathom-rg-bench PRIVATE FATHOM_HAVE_FFMPEG FATHOM_HAVE_VORBIS FATHOM_VORBIS_TREMOR)
target_link_options(fathom-rg-bench PRIVATE -static)
target_link_libraries(fathom-rg-bench PRIVATE ${DEPS_STATIC_LDFLAGS} pthread m)

# A file or a stream opened and decoded as the player does, without a sound
# (tools/decode-check). Not installed; copied by hand.
add_executable(fathom-decode-check
  ${ROOT}/tools/decode-check/main.c
  ${ROOT}/app/net/dnscache.c
  ${FATHOM_SRC_DECODE_TOOL})
target_include_directories(fathom-decode-check PRIVATE ${ROOT}/app ${DEPS_STATIC_INCLUDE_DIRS})
target_compile_options(fathom-decode-check PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(fathom-decode-check PRIVATE FATHOM_HAVE_FFMPEG FATHOM_HAVE_VORBIS FATHOM_VORBIS_TREMOR)
# (the player's name lookups: IPv4 where either family would do, as on a network without IPv6)
target_link_options(fathom-decode-check PRIVATE -static -Wl,--wrap=getaddrinfo -Wl,--wrap=freeaddrinfo)
target_link_libraries(fathom-decode-check PRIVATE ${DEPS_STATIC_LDFLAGS} pthread m)

# Decoding's cost, each format (tools/decode-bench): the player's decoders, as
# fast as they go. Not installed; copied by hand.
add_executable(fathom-decode-bench
  ${ROOT}/tools/decode-bench/main.c
  ${ROOT}/app/net/dnscache.c
  ${FATHOM_SRC_DECODE_TOOL})
target_include_directories(fathom-decode-bench PRIVATE ${ROOT}/app ${DEPS_STATIC_INCLUDE_DIRS})
target_compile_options(fathom-decode-bench PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(fathom-decode-bench PRIVATE FATHOM_HAVE_FFMPEG FATHOM_HAVE_VORBIS FATHOM_VORBIS_TREMOR)
target_link_options(fathom-decode-bench PRIVATE -static -Wl,--wrap=getaddrinfo -Wl,--wrap=freeaddrinfo)
target_link_libraries(fathom-decode-bench PRIVATE ${DEPS_STATIC_LDFLAGS} pthread m)

# Request timing (tools/httptime): a URL fetched a few times through the
# player's HTTP client, each a new connection. Not installed; copied by hand.
add_executable(fathom-httptime
  ${ROOT}/tools/httptime/main.c
  ${ROOT}/app/audio/ff_util.c
  ${ROOT}/app/net/http.c
  ${ROOT}/app/core/fsafe.c)
target_include_directories(fathom-httptime PRIVATE ${ROOT}/app ${DEPS_STATIC_INCLUDE_DIRS})
target_compile_options(fathom-httptime PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(fathom-httptime PRIVATE FATHOM_HAVE_FFMPEG)
target_link_options(fathom-httptime PRIVATE -static)
target_link_libraries(fathom-httptime PRIVATE ${DEPS_STATIC_LDFLAGS} pthread m)

# fatwalk check (tools/fatcheck): lists a folder by reading the FAT directly and
# through the kernel, and compares. Not installed; copied by hand.
add_executable(fathom-fatcheck ${ROOT}/tools/fatcheck/fatcheck.c ${ROOT}/app/library/fatwalk.c)
target_include_directories(fathom-fatcheck PRIVATE ${ROOT}/app)
target_compile_options(fathom-fatcheck PRIVATE -Wall -Wextra)
target_link_options(fathom-fatcheck PRIVATE -static)

# Bluetooth check (tools/bluetooth): the chip's version and address, and the
# devices it hears nearby, over raw HCI (no BlueZ). Not installed; copied by hand.
add_executable(fathom-hcitest ${ROOT}/tools/bluetooth/hcitest.c)
target_compile_options(fathom-hcitest PRIVATE -Wall -Wextra)
target_link_options(fathom-hcitest PRIVATE -static)

# The player as an AVRCP target for Bluetooth headphones (avrcp.c),
# dynamically linked with the card's libdbus (fathom/bt), started by fathom-bt.
pkg_check_modules(DBUS QUIET dbus-1)
if(DBUS_FOUND)
  add_executable(fathom-avrcp avrcp.c ${ROOT}/app/core/pods.c)
  target_include_directories(fathom-avrcp PRIVATE ${ROOT}/app)       # (core/clock.h)
  target_compile_options(fathom-avrcp PRIVATE -Wall -Wextra ${DBUS_CFLAGS})
  target_link_libraries(fathom-avrcp PRIVATE ${DBUS_LDFLAGS})
endif()

# (The USB-C port's role, usbrole.c, and the screen for a card that is out,
# cardout.c, are built by the fathom-system package: they live in the root
# filesystem. A static fathom-usbrole was built here too and installed nowhere.)
