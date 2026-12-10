# SPDX-License-Identifier: GPL-2.0-or-later
include $(sort $(wildcard $(BR2_EXTERNAL_FATHOM_PATH)/package/*/*.mk))

# aptX for bluez-alsa through libfreeaptx (LGPL), not Buildroot's libopenaptx,
# whose 0.2.1 adds terms of its own to the GPL. Buildroot's bluez-alsa.mk knows
# only libopenaptx: its configure options are expanded when configure runs (so
# these come last and win), and the dependency goes on its configure step here.
# aptX HD stays off: it's 24-bit, and the player sends the link 16-bit.
# FFmpeg's https through mbedTLS (Buildroot's ffmpeg.mk knows only GnuTLS and
# OpenSSL): the option is in FFMPEG_EXTRACONF; the dependency goes here.
ifeq ($(BR2_PACKAGE_FFMPEG)$(BR2_PACKAGE_MBEDTLS),yy)
$(FFMPEG_TARGET_CONFIGURE): | mbedtls
endif
# With mbedTLS (Apache-2.0) FFmpeg is built LGPL-3.0 (--enable-version3 in
# FFMPEG_EXTRACONF), not ffmpeg.mk's LGPL-2.1: the licence the release's
# THIRD-PARTY.txt names, and its text with the others (its hash:
# board/h2/package-patches/ffmpeg/ffmpeg.hash, read with Buildroot's)
ifeq ($(BR2_PACKAGE_FFMPEG):$(BR2_PACKAGE_FFMPEG_GPL),y:)
FFMPEG_LICENSE = LGPL-3.0+, libjpeg license
FFMPEG_LICENSE_FILES += COPYING.LGPLv3
endif

# Two builds of one commit make the same kernel image (buildroot/build.sh
# gives the commit's time as SOURCE_DATE_EPOCH): the initramfs inside it is
# the same when every file in it has that time (the files are copied afresh
# for each build, and /init and /dev/console made again) and cpio leaves out
# the inode and device numbers, which change with each copy. What Buildroot's
# BR2_REPRODUCIBLE does for it (fs/common.mk, fs/cpio/cpio.mk), without the
# rest of that option. /run and /tmp are emptied first, as Buildroot does
# just after these hooks, so that emptying them changes no time. (Debian's
# cpio, in the build container, knows --reproducible.)
ifneq ($(SOURCE_DATE_EPOCH),)
ifneq ($(BR2_REPRODUCIBLE),y)
define FATHOM_CPIO_SAME_TIMES
	find $(TARGET_DIR)/run/ $(TARGET_DIR)/tmp/ -mindepth 1 -prune -print0 | xargs -0r rm -rf --
	find $(TARGET_DIR) -print0 | xargs -0 -r touch -hd @$(SOURCE_DATE_EPOCH)
endef
ROOTFS_CPIO_PRE_GEN_HOOKS += FATHOM_CPIO_SAME_TIMES
ROOTFS_CPIO_OPTS += --reproducible
endif
endif

ifeq ($(BR2_PACKAGE_BLUEZ_ALSA)$(BR2_PACKAGE_LIBFREEAPTX),yy)
BLUEZ_ALSA_CONF_OPTS += --enable-aptx --disable-aptx-hd --with-libfreeaptx
$(BLUEZ_ALSA_TARGET_CONFIGURE): | libfreeaptx
endif

# bluealsa as the H2 uses it, an A2DP source sending SBC or aptX: without the
# MP3 and Opus codecs (MPEG is decoded only for a sink; few headphones offer
# Opus, and those fall back to aptX or SBC), bluealsa-aplay and a2dpconf, and
# linked only to the libraries it calls (it names libasound and calls nothing
# in it). mpg123 and Opus are then the player's alone, built static below.
# (Changing this needs bluez-alsa-dirclean.)
BLUEZ_ALSA_CONF_OPTS += --disable-mpg123 --disable-opus --disable-aplay --disable-a2dpconf
BLUEZ_ALSA_CONF_ENV += LDFLAGS="$(TARGET_LDFLAGS) -Wl,--as-needed"

# musl's libc.so is in the initramfs (RAM for good): built for size. (With no
# -O flag musl would pick its own default, -O2 with -O3 for malloc and the
# string functions: 47 KB more. On MIPS memcpy, memset and the rest are C,
# already unrolled by hand: -O3 gives them the same code within a few
# instructions, so -Os costs them nothing. memcpy's loops load their words
# before storing them: package-patches/musl/0001.)
# (Changing this or musl's patches needs musl-dirclean, then
# fathom-player-rebuild: the player is linked statically.)
MUSL_EXTRA_CFLAGS += -Os

# SQLite and mbedTLS for size: about 1.7 MB of the player's code, nearly all
# cold (the player runs a few dozen kinds of query; TLS mostly sits in its
# record layer), and the player's code is page cache that competes with
# everything else in 24.5 MB. -Os takes 340 KB off the player; on a computer a
# scan and browsing were 0-6 % slower and AES-GCM faster, while ChaCha20 stays
# at -O2 (package-patches/mbedtls: at -Os it ran at half the speed). SQLite's
# flags are expanded when configure runs, so this, coming last, wins over
# Buildroot's -O2. mbedTLS's CMakeLists sets its own Release flags (-O2, after
# ours); its MinSizeRel is CMake's "-Os -DNDEBUG" (Release's NDEBUG too).
# lighttpd's mbedTLS (the network drive) is this build too.
# (Changing these needs sqlite-dirclean / mbedtls-dirclean.)
SQLITE_CFLAGS += -Os
MBEDTLS_CONF_OPTS += -DCMAKE_BUILD_TYPE=MinSizeRel

# mbedTLS without what nothing on the H2 uses: its debug messages (neither the
# player nor lighttpd sets a debug callback: ~55 KB of the player's code, and a
# call per TLS record), DTLS, renegotiation, saving a connection's state, the
# self-tests and the feature list. lighttpd's mod_mbedtls checks each of these
# with #if. (Changing this needs mbedtls-dirclean.)
FATHOM_MBEDTLS_OFF = DEBUG_C SSL_PROTO_DTLS SSL_DTLS_CONNECTION_ID SSL_DTLS_ANTI_REPLAY \
	SSL_DTLS_HELLO_VERIFY SSL_DTLS_CLIENT_PORT_REUSE SSL_RENEGOTIATION \
	SSL_CONTEXT_SERIALIZATION SELF_TEST VERSION_FEATURES
define FATHOM_MBEDTLS_TRIM
	$(foreach o,$(FATHOM_MBEDTLS_OFF),\
		$(SED) 's:^#define MBEDTLS_$(o)\b:// &:' $(@D)/include/mbedtls/mbedtls_config.h$(sep))
endef
MBEDTLS_PRE_CONFIGURE_HOOKS += FATHOM_MBEDTLS_TRIM

# The player's libraries, built as code for its static binary: where only the
# player links them (post-build.sh deletes their shared copies), they're built
# static only, as
#  - code for an executable (-mno-shared -mplt): GCC's MIPS default is code fit
#    for a shared library, every call and global reached through the GOT; direct
#    calls and absolute addresses are smaller and need fewer loads (the player's
#    own code is built the same way, device/CMakeLists.txt);
#  - one function per section, so the player's --gc-sections leaves out what it
#    never calls (FLAC's encoder, most of SQLite's API, ...).
# Code like this can't go into a shared library or a position-independent
# program (the toolchain's default), hence static only and -no-pie for the
# programs these packages build (configure's link tests, tools that aren't
# installed). SQLite (lighttpd's WebDAV) has shared users on the card: it
# keeps its shared library and gets only the sections, and its static library
# is compiled again for the player (below). mbedTLS: a package patch does the same for its static
# libraries.
# (Changing these needs <package>-dirclean.)
FATHOM_LIB_CFLAGS = -mno-shared -mplt -ffunction-sections -fdata-sections
FATHOM_LIB_ENV = CFLAGS="$(TARGET_CFLAGS) $(FATHOM_LIB_CFLAGS)" LDFLAGS="$(TARGET_LDFLAGS) -no-pie"
# (Ogg FLAC goes through FFmpeg, so libFLAC needs no Ogg)
FLAC_CONF_OPTS += --disable-shared --disable-ogg
# libFLAC's bit reader in 32-bit words, the X1000's own: its default, 64, makes
# every shift, mask and count-leading-zeros of the Rice decoding two operations
# on a 32-bit CPU. The decoded samples are the same (rg-bench's hash pass, two
# builds, the same files).
FLAC_CONF_OPTS += --disable-64-bit-words
FLAC_CONF_ENV += $(FATHOM_LIB_ENV)
LIBOGG_CONF_OPTS += --disable-shared
LIBOGG_CONF_ENV += $(FATHOM_LIB_ENV)
TREMOR_CONF_OPTS += --disable-shared
TREMOR_CONF_ENV += $(FATHOM_LIB_ENV)
OPUS_CONF_OPTS += --disable-extra-programs --disable-shared
OPUS_CONF_ENV += $(FATHOM_LIB_ENV)
MPG123_CONF_OPTS += --disable-shared
MPG123_CONF_ENV += $(FATHOM_LIB_ENV)
JPEG_TURBO_CONF_OPTS += -DENABLE_SHARED=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=OFF \
	-DCMAKE_C_FLAGS="$(TARGET_CFLAGS) $(FATHOM_LIB_CFLAGS)" \
	-DCMAKE_EXE_LINKER_FLAGS="$(TARGET_LDFLAGS) -no-pie"
SQLITE_CFLAGS += -ffunction-sections -fdata-sections
FFMPEG_CONF_OPTS += --disable-shared --disable-pic --extra-ldflags=-no-pie
FFMPEG_CFLAGS += $(FATHOM_LIB_CFLAGS)

# FFmpeg for size (-Os, instead of its own -O3), except its decoders and what
# they call per frame, which stay at -O3 as before: the demuxers, protocols,
# option parsing and setup around them run a little per packet or once per
# track, the decoders all the time (on another computer, -Os made the AAC,
# MP3 and WavPack decoders 5-35 % slower). The list names objects in the build
# tree; a name that's wrong just builds that file for size. --enable-small
# also leaves out FFmpeg's long names and descriptions (35 KB) and picks
# smaller, slower CRC, AES and MD5 code: the Ogg demuxer's page checks and
# HLS's AES-128 run over a radio stream's few KB/s, and the decoders check
# CRCs only on headers (MP3's when present, FLAC's).
FFMPEG_CONF_OPTS += --enable-small --optflags=-Os
# Its tables computed at build time rather than on the first MP3 stream or AAC
# file (the MP3 dequantisation tables, cbrt, AAC's parametric stereo: ~250 KB):
# constant data in the file, read from the card only where touched and dropped
# under memory pressure, instead of heap that stays. Coming after Buildroot's
# --disable-hardcoded-tables, this one wins. (Needs ffmpeg-dirclean.)
FFMPEG_CONF_OPTS += --enable-hardcoded-tables
FATHOM_FFMPEG_HOT = \
	libavcodec/aacdec_fixed.o libavcodec/aacsbr_fixed.o libavcodec/aacps_fixed.o \
	libavcodec/aacpsdsp_fixed.o libavcodec/sbrdsp_fixed.o libavcodec/aacps_common.o \
	libavcodec/mpegaudiodec_fixed.o libavcodec/mpegaudiodsp.o \
	libavcodec/mpegaudiodsp_fixed.o libavcodec/dct32_fixed.o \
	libavcodec/alac.o libavcodec/alacdsp.o libavcodec/wavpack.o libavcodec/dsd.o \
	libavcodec/apedec.o libavcodec/lossless_audiodsp.o libavcodec/bswapdsp.o \
	libavcodec/tta.o libavcodec/ttadsp.o libavcodec/flacdec.o libavcodec/flacdsp.o \
	libavcodec/pcm.o libavcodec/libopusdec.o \
	libavutil/tx_int32.o libavutil/fixed_dsp.o libavutil/crc.o
define FATHOM_FFMPEG_HOT_O3
	echo '$(FATHOM_FFMPEG_HOT): CFLAGS += -O3' >> $(@D)/ffbuild/config.mak
endef
FFMPEG_POST_CONFIGURE_HOOKS += FATHOM_FFMPEG_HOT_O3

# The player's SQLite: the amalgamation compiled again after the package's
# own build, as code for an executable, one function per section, and without
# what the player's SQL never asks for: JSON, date and math functions,
# extensions, UTF-16, shared cache, tracing and the
# deprecated or introspection APIs (only options that leave the amalgamation's
# parser alone). Progress callbacks are kept: a scan's "Sorting albums and
# artists" step says it is at work through one (library.c, grp_busy). No memory statistics either: nothing reads them, and they
# cost a lock around every allocation. It replaces the staged libsqlite3.a,
# which only the player and its tools link; lighttpd's shared library is
# SQLite as built by the package. 250 KB of the player's code less. No stack
# protector in it (the review's decision 7: it parses only our own database).
# PCACHE_INITSZ=0: no 20-page bulk allocated up front by each connection at its
# first read (up to ~86 KB each); pages are allocated as the cache grows.
FATHOM_SQLITE_PLAYER_OPTS = -DSQLITE_THREADSAFE=1 -DSQLITE_OMIT_JSON \
	-DSQLITE_OMIT_LOAD_EXTENSION=1 -DSQLITE_OMIT_DATETIME_FUNCS -DSQLITE_OMIT_UTF16 \
	-DSQLITE_OMIT_SHARED_CACHE -DSQLITE_OMIT_TRACE \
	-DSQLITE_OMIT_DEPRECATED -DSQLITE_OMIT_DECLTYPE \
	-DSQLITE_OMIT_GET_TABLE -DSQLITE_OMIT_DESERIALIZE \
	-DSQLITE_OMIT_COMPILEOPTION_DIAGS -DSQLITE_OMIT_INTROSPECTION_PRAGMAS \
	-DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_DEFAULT_PCACHE_INITSZ=0
define FATHOM_SQLITE_PLAYER_LIB
	$(TARGET_CC) -c $(@D)/sqlite3.c -o $(@D)/sqlite3-player.o \
		$(TARGET_CFLAGS) -Os $(FATHOM_LIB_CFLAGS) $(FATHOM_SQLITE_PLAYER_OPTS) -fno-stack-protector
	rm -f $(STAGING_DIR)/usr/lib/libsqlite3.a
	$(TARGET_AR) rcs $(STAGING_DIR)/usr/lib/libsqlite3.a $(@D)/sqlite3-player.o
endef
SQLITE_POST_INSTALL_STAGING_HOOKS += FATHOM_SQLITE_PLAYER_LIB

# mpg123: only the library (no programs), without what the player never asks
# of it: 8-bit and floating-point output, resampling and downsampling, the
# equalizer, ICY (radio goes through FFmpeg), frame analysis and console
# messages (it runs quiet). bluealsa's MP3 decoding (feeding a stream, 16-bit
# out) needs none of them either.
MPG123_CONF_OPTS += --disable-components --enable-libmpg123 \
	--disable-8bit --disable-real --disable-ntom --disable-downsample \
	--disable-equalizer --disable-icy --disable-moreinfo --disable-messages \
	--disable-feature_report

# busybox, half of the RAM disk (unreclaimable RAM): code for an executable, as
# for the player's libraries above, and so not position-independent. 102 KB of
# code less (678 -> 576 KB); busybox's own code is no longer at a random
# address (its libraries, stack and heap still are). musl's dynamic linker
# handles the PLT and copy relocations this needs. (busybox already builds
# itself -Oz, after Buildroot's -O2.) (Changing this needs busybox-dirclean.)
BUSYBOX_CFLAGS += -mno-shared -mplt
BUSYBOX_LDFLAGS += -no-pie

# wpa_supplicant and wpa_cli with only what the H2 uses. Its output goes to
# /dev/null (fathom-wifi), so its debug messages and their strings go
# (NO_STDOUT_DEBUG; control-interface events still come through wpa_msg). The
# Wi-Fi chip is FullMAC and joins by itself, so fast roaming (802.11r) and
# TDLS never run; 802.11ac/ax matter only for an access point; MATCH_IFACE,
# PKCS#12 (EAP-TLS) and the D-Bus introspection (no D-Bus interface) have no
# use. wpa_cli without line editing no longer maps readline and ncurses (718
# KB) at every fathom-wifi call. Built for size (-Os after Buildroot's -O2).
# (Changing this needs wpa_supplicant-dirclean.)
FATHOM_WPA_OFF = READLINE TDLS IEEE80211R IEEE80211AC IEEE80211AX MATCH_IFACE PKCS12 \
	CTRL_IFACE_DBUS_INTRO DEBUG_FILE
define FATHOM_WPA_TRIM
	$(foreach o,$(FATHOM_WPA_OFF),\
		$(SED) 's/^CONFIG_$(o)=/#&/' $(WPA_SUPPLICANT_CONFIG)$(sep))
	echo CONFIG_NO_STDOUT_DEBUG=y >> $(WPA_SUPPLICANT_CONFIG)
endef
WPA_SUPPLICANT_POST_CONFIGURE_HOOKS += FATHOM_WPA_TRIM
WPA_SUPPLICANT_CFLAGS += -Os

# dropbear (the SSH server, a copy in RAM while SSH is on): code for an
# executable, like busybox (busybox lost 15 % that way). Its options:
# board/h2/dropbear-localoptions.h. (Changing this needs dropbear-dirclean.)
DROPBEAR_CONF_ENV += CFLAGS="$(TARGET_CFLAGS) -mno-shared -mplt" \
	LDFLAGS="$(TARGET_LDFLAGS) -no-pie"
