# BFpilot - reproducible PS5 payload builds.

SHELL := bash

ifeq ($(strip $(PS5_PAYLOAD_SDK)),)
ifeq ($(filter ps5-diag ps5-smoke ps5-storage-audit ps5-archive-perf ps5-transfer-perf,$(MAKECMDGOALS)),)
$(error PS5_PAYLOAD_SDK is required, e.g. export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk)
endif
else
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
endif

HOST_UNAME := $(shell uname -s 2>/dev/null || echo unknown)
HOST_IS_WINDOWS := 0
ifneq (,$(filter MINGW% MSYS% CYGWIN%,$(HOST_UNAME)))
HOST_IS_WINDOWS := 1
endif

PS5_HOST ?= ps5
PS5_PORT ?= 9021
PYTHON ?= python3
# Production HTTP listen port (file manager UI). Override only for local tests:
#   mingw32-make bfpilot WEB_PORT=5910
# Ship / daily use must stay 5905.
WEB_PORT ?= 5905

VERSION_TAG := bfpilot-v0.5.0-beta.1
BUILD_VERSION ?= v0.5.0-beta.1

LLVM_CONFIG ?= $(if $(wildcard $(PS5_PAYLOAD_SDK)/bin/prospero-llvm-config),$(PS5_PAYLOAD_SDK)/bin/prospero-llvm-config,$(CURDIR)/build-tools/llvm-config)
LLVM_BINDIR ?= $(shell "$(LLVM_CONFIG)" --bindir 2>/dev/null || dirname "$$(command -v clang 2>/dev/null || command -v clang.exe 2>/dev/null || command -v llvm-strip 2>/dev/null || command -v llvm-strip.exe 2>/dev/null || echo clang)" 2>/dev/null || echo .)
export LLVM_BINDIR
export LLVM_CONFIG

# FTP, WebDAV and HTTPS, also for the separate package helper.
ifneq ($(strip $(BFPILOT_NET_CURL_PREFIX)),)
NET_CURL_ROOT := $(subst \,/,$(BFPILOT_NET_CURL_PREFIX))
NET_CURL_LIBRARY := $(NET_CURL_ROOT)/lib/libcurl.a
empty :=
space := $(empty) $(empty)
NET_CURL_PREREQ := $(subst $(space),\$(space),$(NET_CURL_LIBRARY))
NET_CURL_LINK := "$(NET_CURL_LIBRARY)"
# A curl prefix built with --tls also holds mbedTLS; link it after libcurl.
NET_TLS_LIBRARIES := $(wildcard $(NET_CURL_ROOT)/lib/libmbedtls.a $(NET_CURL_ROOT)/lib/libmbedx509.a $(NET_CURL_ROOT)/lib/libmbedcrypto.a)
ifneq ($(NET_TLS_LIBRARIES),)
NET_CURL_LINK += "$(NET_CURL_ROOT)/lib/libmbedtls.a" "$(NET_CURL_ROOT)/lib/libmbedx509.a" "$(NET_CURL_ROOT)/lib/libmbedcrypto.a"
BFPILOT_HTTPS := 1
endif
endif

# NTFS disk images and USB drives. Needs Rust, so it is off by default.
BFPILOT_NTFS_IMAGE ?= 0
ifeq ($(BFPILOT_NTFS_IMAGE),1)
CARGO ?= cargo
NTFS_RUST_TARGET := x86_64-unknown-freebsd
NTFS_TARGET_DIR := build/internal/slate-target
NTFS_MANIFEST := src/ntfs_slate/Cargo.toml
NTFS_LIBRARY := $(NTFS_TARGET_DIR)/$(NTFS_RUST_TARGET)/release/libbfpilot_slate_ro.a
NTFS_INPUTS := $(NTFS_MANIFEST) src/ntfs_slate/Cargo.lock $(wildcard src/ntfs_slate/src/*.rs)
NTFS_INPUTS += third_party/slate-ntfs/Cargo.toml $(wildcard third_party/slate-ntfs/src/*.rs third_party/slate-ntfs/src/*/*.rs)
endif

ifneq ($(strip $(PS5_PAYLOAD_SDK)),)
TOOLCHAIN_STAMP := build/toolchain.json
TOOLCHAIN_ID := $(shell $(PYTHON) scripts/build_toolchain.py --stamp $(TOOLCHAIN_STAMP) --sdk "$(PS5_PAYLOAD_SDK)" --llvm-bindir "$(LLVM_BINDIR)")
ifeq ($(strip $(TOOLCHAIN_ID)),)
$(error Could not identify the PS5 toolchain; check PS5_PAYLOAD_SDK and LLVM_BINDIR)
endif

# These values enter the main payload through CFLAGS. Keep incremental builds
# from retaining the previous candidate's advertised version or listen port.
APP_BUILD_STAMP := build/app-config
APP_BUILD_CONFIG := $(VERSION_TAG) $(BUILD_VERSION) $(WEB_PORT) $(NET_CURL_ROOT)$(if $(NTFS_LIBRARY), ntfs-image)
ifneq ($(APP_BUILD_CONFIG),$(file <$(APP_BUILD_STAMP)))
$(file >$(APP_BUILD_STAMP),$(APP_BUILD_CONFIG))
endif
endif

BFPILOT_BIN := bfpilot.elf
FULL_ARCHIVE_BIN := build/internal/bfpilot-full-archive.elf
SMB_LIBRARY := build/internal/libsmb2.a
SMB_INPUTS := $(wildcard third_party/libsmb2/lib/*.[ch] third_party/libsmb2/include/*.h third_party/libsmb2/include/smb2/*.h third_party/libsmb2/ps5/*.h) third_party/libsmb2/lib/Makefile.am
FULL_ARCHIVE_INPUTS := $(shell find third_party/wfm-7zip-helper -path '*/_o_*' -prune -o -type f ! -name '*.elf' -print)
PKG_WORKER_BIN := build/internal/bfpilot-pkg-worker.elf
PKG_WORKER_OBJ := build/internal/pkg_worker_main.o build/internal/kernel_guard.o
PKG_SOURCE_BIN := build/internal/bf-pkg-source.elf
PKG_SOURCE_INPUTS := $(wildcard src/pkg_source*.[ch]) src/remote_io.c src/smb_queue.inc src/remote_io.h src/smb.c src/smb.h src/path_ops.c src/path_ops.h src/fs_at.c src/fs_at.h src/kernel_guard.c src/kernel_guard.h src/pkg_file.c src/pkg_file.h src/paths.h src/diag.h src/random_bytes.h
ifneq ($(NET_CURL_ROOT),)
PKG_SOURCE_INPUTS += src/net_io.c src/net_io.h src/net_records.c src/net_records.h
PKG_SOURCE_INPUTS += third_party/yxml/yxml.c third_party/yxml/yxml.h $(NET_CURL_PREREQ)
# The package source never uses HTTPS: it can link a curl prefix without TLS.
PKG_SOURCE_CURL_ROOT := $(if $(strip $(BFPILOT_PKG_SOURCE_CURL_PREFIX)),$(subst \,/,$(BFPILOT_PKG_SOURCE_CURL_PREFIX)),$(NET_CURL_ROOT))
PKG_SOURCE_INPUTS += $(subst $(space),\$(space),$(PKG_SOURCE_CURL_ROOT)/lib/libcurl.a)
PKG_SOURCE_CURL_ARG := --curl-prefix "$(PKG_SOURCE_CURL_ROOT)"
endif
LEGACY_HELPER_BINS := bfpilot-launcher-installer.elf
LEGACY_HELPER_BINS += bfpilot-archive-worker.elf bfpilot-pkg-installer.elf

WEB_SRCS := src/lite_main.c
WEB_SRCS += src/kernel_guard.c src/large_alloc.c src/packed_blob.c
WEB_SRCS += src/boot_marker.c
WEB_SRCS += src/diag.c
WEB_SRCS += src/websrv_lite.c
WEB_SRCS += src/asset.c
WEB_SRCS += src/fs.c
WEB_SRCS += src/mime.c
WEB_SRCS += src/notify.c
WEB_SRCS += src/search.c
WEB_SRCS += src/transfer.c
WEB_SRCS += src/archive_batch_codec.c src/archive_batch_store.c
WEB_SRCS += src/archive_merge.c
WEB_SRCS += src/text_format.c
WEB_SRCS += src/payload_launch.c
WEB_SRCS += src/tile_bootstrap.c
WEB_SRCS += src/path_ops.c
WEB_SRCS += src/tree_chmod.c
WEB_SRCS += src/tree_walk.c
WEB_SRCS += src/staging.c
WEB_SRCS += src/fs_at.c
WEB_SRCS += src/url_codec.c
WEB_SRCS += src/full_archive_client.c
WEB_SRCS += src/smb.c
WEB_SRCS += src/remote_io.c
WEB_SRCS += src/remote_walk.c
WEB_SRCS += src/pkg_install.c
WEB_SRCS += src/pkg_queue_store.c
WEB_SRCS += src/pkg_file.c
WEB_SRCS += src/pkg_remote.c
WEB_SRCS += src/pkg_worker_client.c
WEB_SRCS += src/pkg_source_client.c src/pkg_source_codec.c src/pkg_source_wire_io.c
WEB_SRCS += src/appinst_direct.c
# 0.5.0 extras: Payloads, Running, Packages, Storage, Settings.
WEB_SRCS += src/platform_ps5.c src/json_lite.c src/extras_util.c src/extras_routes.c
WEB_SRCS += src/processes.c src/payloads.c src/autoload.c src/version_compare.c
WEB_SRCS += src/titles.c src/storage.c src/packages.c src/settings_system.c src/app_settings.c src/fullscreen.c
ifeq ($(BFPILOT_HTTPS),1)
WEB_SRCS += src/https_fetch.c src/github_dns.c src/payload_catalog.c
endif
ifneq ($(NET_CURL_ROOT),)
WEB_SRCS += src/net_io.c src/net_records.c third_party/yxml/yxml.c
endif

ARCHIVE_WORKER_SRCS := src/archive_worker.cpp

UNRAR_SRC_DIR := third_party/unrar-ps5/src
LZMA_DIR := third_party/unrar-ps5/lzma2601
LZMA_C_DIR := $(LZMA_DIR)/C
LZMA_CPP_DIR := $(LZMA_DIR)/CPP
SEVENZ_DIR := $(LZMA_CPP_DIR)/7zip
MINIZ_DIR := third_party/miniz

ARCHIVE_UNRAR_SRCS := \
	$(UNRAR_SRC_DIR)/strlist.cpp $(UNRAR_SRC_DIR)/strfn.cpp $(UNRAR_SRC_DIR)/pathfn.cpp $(UNRAR_SRC_DIR)/smallfn.cpp \
	$(UNRAR_SRC_DIR)/global.cpp $(UNRAR_SRC_DIR)/file.cpp $(UNRAR_SRC_DIR)/filefn.cpp $(UNRAR_SRC_DIR)/filcreat.cpp \
	$(UNRAR_SRC_DIR)/archive.cpp $(UNRAR_SRC_DIR)/arcread.cpp $(UNRAR_SRC_DIR)/unicode.cpp $(UNRAR_SRC_DIR)/system.cpp \
	$(UNRAR_SRC_DIR)/crypt.cpp $(UNRAR_SRC_DIR)/crc.cpp $(UNRAR_SRC_DIR)/rawread.cpp $(UNRAR_SRC_DIR)/encname.cpp \
	$(UNRAR_SRC_DIR)/resource.cpp $(UNRAR_SRC_DIR)/match.cpp $(UNRAR_SRC_DIR)/timefn.cpp $(UNRAR_SRC_DIR)/rdwrfn.cpp \
	$(UNRAR_SRC_DIR)/consio.cpp $(UNRAR_SRC_DIR)/options.cpp $(UNRAR_SRC_DIR)/errhnd.cpp $(UNRAR_SRC_DIR)/rarvm.cpp \
	$(UNRAR_SRC_DIR)/secpassword.cpp $(UNRAR_SRC_DIR)/rijndael.cpp $(UNRAR_SRC_DIR)/getbits.cpp $(UNRAR_SRC_DIR)/sha1.cpp \
	$(UNRAR_SRC_DIR)/sha256.cpp $(UNRAR_SRC_DIR)/blake2s.cpp $(UNRAR_SRC_DIR)/hash.cpp $(UNRAR_SRC_DIR)/extinfo.cpp \
	$(UNRAR_SRC_DIR)/extract.cpp $(UNRAR_SRC_DIR)/volume.cpp $(UNRAR_SRC_DIR)/list.cpp $(UNRAR_SRC_DIR)/find.cpp \
	$(UNRAR_SRC_DIR)/unpack.cpp $(UNRAR_SRC_DIR)/headers.cpp $(UNRAR_SRC_DIR)/threadpool.cpp $(UNRAR_SRC_DIR)/rs16.cpp \
	$(UNRAR_SRC_DIR)/cmddata.cpp $(UNRAR_SRC_DIR)/ui.cpp $(UNRAR_SRC_DIR)/largepage.cpp \
	$(UNRAR_SRC_DIR)/filestr.cpp $(UNRAR_SRC_DIR)/recvol.cpp $(UNRAR_SRC_DIR)/rs.cpp $(UNRAR_SRC_DIR)/scantree.cpp \
	$(UNRAR_SRC_DIR)/qopen.cpp $(UNRAR_SRC_DIR)/ps5_7z.cpp

ARCHIVE_SEVENZ_C_SRCS := \
	$(LZMA_C_DIR)/7zCrc.c $(LZMA_C_DIR)/7zCrcOpt.c $(LZMA_C_DIR)/7zStream.c $(LZMA_C_DIR)/Aes.c \
	$(LZMA_C_DIR)/Alloc.c $(LZMA_C_DIR)/Bcj2.c $(LZMA_C_DIR)/Bra.c $(LZMA_C_DIR)/Bra86.c \
	$(LZMA_C_DIR)/BraIA64.c $(LZMA_C_DIR)/CpuArch.c $(LZMA_C_DIR)/Delta.c $(LZMA_C_DIR)/Lzma2Dec.c \
	$(LZMA_C_DIR)/Lzma2DecMt.c $(LZMA_C_DIR)/LzmaDec.c $(LZMA_C_DIR)/MtCoder.c $(LZMA_C_DIR)/MtDec.c \
	$(LZMA_C_DIR)/Sha256.c $(LZMA_C_DIR)/SwapBytes.c $(LZMA_C_DIR)/Threads.c \
	$(UNRAR_SRC_DIR)/ps5_7z_stubs.c $(MINIZ_DIR)/miniz.c \
	$(MINIZ_DIR)/miniz_tdef.c $(MINIZ_DIR)/miniz_tinfl.c

ARCHIVE_SEVENZ_CPP_SRCS := \
	$(LZMA_CPP_DIR)/Common/CRC.cpp $(LZMA_CPP_DIR)/Common/IntToString.cpp \
	$(LZMA_CPP_DIR)/Common/MyWindows.cpp $(LZMA_CPP_DIR)/Common/MyString.cpp \
	$(LZMA_CPP_DIR)/Common/MyVector.cpp $(LZMA_CPP_DIR)/Common/StringConvert.cpp \
	$(LZMA_CPP_DIR)/Common/StringToInt.cpp $(LZMA_CPP_DIR)/Common/UTFConvert.cpp \
	$(LZMA_CPP_DIR)/Windows/PropVariant.cpp $(LZMA_CPP_DIR)/Windows/System.cpp \
	$(SEVENZ_DIR)/Common/CreateCoder.cpp $(SEVENZ_DIR)/Common/CWrappers.cpp \
	$(SEVENZ_DIR)/Common/FilterCoder.cpp $(SEVENZ_DIR)/Common/LimitedStreams.cpp \
	$(SEVENZ_DIR)/Common/MethodId.cpp $(SEVENZ_DIR)/Common/MethodProps.cpp \
	$(SEVENZ_DIR)/Common/ProgressUtils.cpp $(SEVENZ_DIR)/Common/PropId.cpp \
	$(SEVENZ_DIR)/Common/StreamBinder.cpp $(SEVENZ_DIR)/Common/StreamObjects.cpp \
	$(SEVENZ_DIR)/Common/StreamUtils.cpp $(SEVENZ_DIR)/Common/VirtThread.cpp \
	$(SEVENZ_DIR)/Archive/Common/CoderMixer2.cpp $(SEVENZ_DIR)/Archive/Common/DummyOutStream.cpp \
	$(SEVENZ_DIR)/Archive/Common/HandlerOut.cpp $(SEVENZ_DIR)/Archive/Common/InStreamWithCRC.cpp \
	$(SEVENZ_DIR)/Archive/Common/MultiStream.cpp $(SEVENZ_DIR)/Archive/Common/ParseProperties.cpp \
	$(SEVENZ_DIR)/Compress/Bcj2Coder.cpp $(SEVENZ_DIR)/Compress/Bcj2Register.cpp \
	$(SEVENZ_DIR)/Compress/BcjCoder.cpp $(SEVENZ_DIR)/Compress/BcjRegister.cpp \
	$(SEVENZ_DIR)/Compress/BranchMisc.cpp $(SEVENZ_DIR)/Compress/BranchRegister.cpp \
	$(SEVENZ_DIR)/Compress/ByteSwap.cpp $(SEVENZ_DIR)/Compress/CopyCoder.cpp \
	$(SEVENZ_DIR)/Compress/CopyRegister.cpp $(SEVENZ_DIR)/Compress/DeltaFilter.cpp \
	$(SEVENZ_DIR)/Compress/Lzma2Decoder.cpp $(SEVENZ_DIR)/Compress/Lzma2Register.cpp \
	$(SEVENZ_DIR)/Compress/LzmaDecoder.cpp $(SEVENZ_DIR)/Compress/LzmaRegister.cpp \
	$(SEVENZ_DIR)/Crypto/7zAes.cpp $(SEVENZ_DIR)/Crypto/7zAesRegister.cpp \
	$(SEVENZ_DIR)/Crypto/MyAes.cpp $(SEVENZ_DIR)/Crypto/MyAesReg.cpp \
	$(SEVENZ_DIR)/Archive/7z/7zCompressionMode.cpp $(SEVENZ_DIR)/Archive/7z/7zDecode.cpp \
	$(SEVENZ_DIR)/Archive/7z/7zExtract.cpp $(SEVENZ_DIR)/Archive/7z/7zHandler.cpp \
	$(SEVENZ_DIR)/Archive/7z/7zHeader.cpp $(SEVENZ_DIR)/Archive/7z/7zIn.cpp \
	$(SEVENZ_DIR)/Archive/7z/7zProperties.cpp $(SEVENZ_DIR)/Archive/7z/7zSpecStream.cpp

ASSETS := $(wildcard assets/*)
GEN_SRCS := $(patsubst assets/%,gen/assets/%,$(ASSETS:=.c))
APP_ASSETS := assets-app/param.json assets-app/icon0.png assets-app/pic1.png

ifneq ($(NTFS_LIBRARY),)
WEB_SRCS += src/ntfs_image.c src/ntfs_mount.c src/ntfs_partitions.c src/ntfs_routes.c src/pkg_source_journal.c
PKG_SOURCE_INPUTS += src/ntfs_mount.c src/ntfs_mount.h src/ntfs_image.c src/ntfs_image.h src/ntfs_partitions.c src/ntfs_partitions.h src/ntfs_slate.h $(LZMA_C_DIR)/Sha256.c $(LZMA_C_DIR)/Sha256.h
PKG_SOURCE_NTFS_ARG := --ntfs-library "$(NTFS_LIBRARY)"
endif
BFPILOT_OBJS := $(patsubst %.c,build/bfpilot/%.o,$(WEB_SRCS) $(GEN_SRCS))
BFPILOT_ARCHIVE_OBJS := $(patsubst %.cpp,build/bfpilot-archive/%.o,$(ARCHIVE_WORKER_SRCS) $(ARCHIVE_UNRAR_SRCS) $(ARCHIVE_SEVENZ_CPP_SRCS))
BFPILOT_ARCHIVE_OBJS += $(patsubst %.c,build/bfpilot-archive/%.o,$(ARCHIVE_SEVENZ_C_SRCS))

COMMON_CFLAGS := -Os -Wall -Werror -Isrc
COMMON_CFLAGS += -MMD -MP
COMMON_CFLAGS += -ffunction-sections -fdata-sections
COMMON_CFLAGS += -DVERSION_TAG=\"$(VERSION_TAG)\"
COMMON_CFLAGS += -DBUILD_VERSION=\"$(BUILD_VERSION)\"
COMMON_CFLAGS += -DBFPILOT_SDK_PATH=\"$(PS5_PAYLOAD_SDK)\"

# RAR/7z/ZIP extraction is always part of the all-in-one release.
ENABLE_ARCHIVE := 1

BFPILOT_CFLAGS := $(COMMON_CFLAGS)
# The C parts never unwind; the loader would keep those tables in memory.
BFPILOT_CFLAGS += -fno-asynchronous-unwind-tables -fno-unwind-tables
BFPILOT_CFLAGS += -DBFPILOT_ENABLE_REMOTE_PKG=1
BFPILOT_CFLAGS += -DBFPILOT_ENABLE_REMOTE_PKG_INSTALL=1
BFPILOT_CFLAGS += -DBFPILOT_PKG_SOURCE_EMBED=1
BFPILOT_CFLAGS += -DBFPILOT_PAYLOAD_NAME=\"bfpilot\"
BFPILOT_CFLAGS += -DBFPILOT_BUILD_MODE=\"file-manager\"
BFPILOT_CFLAGS += -DBFPILOT_WEB_PORT=$(WEB_PORT)
BFPILOT_CFLAGS += -DBFPILOT_DEBUG_NOTIFICATIONS=0
BFPILOT_CFLAGS += -DBFPILOT_BOOT_NOTIFY=0
BFPILOT_CFLAGS += -DBFPILOT_FULL_ARCHIVE_EMBED=1
BFPILOT_CFLAGS += -Ithird_party/libsmb2/include
ifneq ($(NET_CURL_ROOT),)
BFPILOT_CFLAGS += -DBFPILOT_ENABLE_NET_READ=1 -DCURL_STATICLIB $(if $(BFPILOT_HTTPS),-DBFPILOT_ENABLE_HTTPS=1)
BFPILOT_CFLAGS += -I"$(NET_CURL_ROOT)/include" -Ithird_party/yxml
endif
ifneq ($(NTFS_LIBRARY),)
BFPILOT_CFLAGS += -DBFPILOT_ENABLE_NTFS_IMAGE=1
endif
# Tile registration and the embedded PKG worker are always in this one file.
# Match established PS5 payloads by linking AppInst together with SceIpmi.
BFPILOT_CFLAGS += -DBFPILOT_ENABLE_INTEGRATED_ARCHIVE=$(ENABLE_ARCHIVE)

ifeq ($(ENABLE_ARCHIVE),1)
BFPILOT_LINK_ARCHIVE_OBJS := $(BFPILOT_ARCHIVE_OBJS)
else
BFPILOT_LINK_ARCHIVE_OBJS :=
endif

COMMON_LDFLAGS := -Wl,--gc-sections -Wl,--icf=safe -Wl,-O2
# Large buffers go back to the console when freed (src/large_alloc.c).
LARGE_ALLOC_WRAPS := --wrap=malloc --wrap=calloc --wrap=realloc --wrap=free --wrap=posix_memalign
comma := ,
LINK_NO_AS_NEEDED := -Wl,--no-as-needed
ARCHIVE_WORKER_DEFINES := -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -D_UNIX
ARCHIVE_WORKER_DEFINES += -DPS5_PAYLOAD -DSILENT -DRAR_SMP -DNDEBUG
ARCHIVE_SEVENZ_DEFINES := -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -D_UNIX
ARCHIVE_SEVENZ_DEFINES += -DZ7_EXTRACT_ONLY -DZ7_PROG_VARIANT_R -DZ7_AFFINITY_DISABLE
ARCHIVE_WORKER_INCLUDES := -Isrc -I$(UNRAR_SRC_DIR) -I$(MINIZ_DIR)
ARCHIVE_WORKER_INCLUDES += -I$(LZMA_C_DIR) -I$(LZMA_CPP_DIR) -I$(SEVENZ_DIR)
ARCHIVE_WORKER_CXXFLAGS := -O2 -std=c++11 -Wall -fexceptions
ARCHIVE_WORKER_CXXFLAGS += -MMD -MP -ffunction-sections -fdata-sections
ARCHIVE_WORKER_CXXFLAGS += -Wno-logical-op-parentheses -Wno-switch
ARCHIVE_WORKER_CXXFLAGS += -Wno-dangling-else -Wno-unused-parameter -Wno-reorder
ARCHIVE_WORKER_CXXFLAGS += -Wno-unused-function
ARCHIVE_WORKER_CXXFLAGS += -Wno-unused-variable -Wno-unused-but-set-variable
ARCHIVE_WORKER_CXXFLAGS += -Wno-missing-braces -Wno-nontrivial-memcall
ARCHIVE_WORKER_CFLAGS := -O2 -Wall -Wno-unused-parameter
ARCHIVE_WORKER_CFLAGS += -MMD -MP -ffunction-sections -fdata-sections
ARCHIVE_WORKER_LDFLAGS := -pthread -lSceNotification

CC_CMD := $(PYTHON) compile_wrapper.py "$(CC)"
CXX_CMD := $(PYTHON) compile_wrapper.py "$(CXX)"
STRIP_CMD := "$(STRIP)"
DEPLOY_CMD := "$(PS5_DEPLOY)"

ifeq ($(HOST_IS_WINDOWS),1)
CURDIR_POSIX := $(shell pwd)
PS5_PAYLOAD_SDK_SHELL := $(subst \,/,$(PS5_PAYLOAD_SDK))
LLVM_CONFIG_SHELL := $(subst \,/,$(LLVM_CONFIG))
LLVM_BINDIR_SHELL := $(subst \,/,$(LLVM_BINDIR))
RUN_ENV := cd "$(CURDIR_POSIX)" && export LLVM_CONFIG="$(LLVM_CONFIG_SHELL)" && export LLVM_BINDIR="$(LLVM_BINDIR_SHELL)" && export PATH="$(LLVM_BINDIR_SHELL):$$PATH"
STRIP_CMD := "$(LLVM_BINDIR_SHELL)/llvm-strip"
WINDOWS_CXX_LD_CMD := "$(LLVM_BINDIR_SHELL)/ld.lld.exe"
WINDOWS_CXX_LINK_PREFIX := -m elf_x86_64_fbsd --sysroot="$(PS5_PAYLOAD_SDK_SHELL)"
WINDOWS_CXX_LINK_PREFIX += -T "$(PS5_PAYLOAD_SDK_SHELL)/ldscripts/elf_x86_64.x"
WINDOWS_CXX_LINK_PREFIX += --gc-sections --icf=safe -O2
WINDOWS_CXX_LINK_PREFIX += -pie --eh-frame-hdr --hash-style=sysv --build-id=sha1
WINDOWS_CXX_LINK_PREFIX += --unresolved-symbols=report-all -z now
WINDOWS_CXX_LINK_PREFIX += -z start-stop-visibility=hidden -z rodynamic
WINDOWS_CXX_LINK_PREFIX += -z common-page-size=0x4000 -z max-page-size=0x4000
WINDOWS_CXX_LINK_PREFIX += -z dead-reloc-in-nonalloc=.debug_*=0xffffffffffffffff
WINDOWS_CXX_LINK_PREFIX += -z dead-reloc-in-nonalloc=.debug_ranges=0xfffffffffffffffe
WINDOWS_CXX_LINK_PREFIX += -z dead-reloc-in-nonalloc=.debug_loc=0xfffffffffffffffe
WINDOWS_CXX_LINK_PREFIX += --default-script main.script --lto=full
WINDOWS_CXX_LINK_PREFIX += -plugin-opt=-emit-jump-table-sizes-section
WINDOWS_CXX_LINK_PREFIX += -L"$(PS5_PAYLOAD_SDK_SHELL)/target/lib"
WINDOWS_CXX_LINK_PREFIX += -L"$(PS5_PAYLOAD_SDK_SHELL)/target/user/homebrew/lib" -L.
WINDOWS_CXX_LINK_PREFIX += -l:crt1.o -l:crti.o -l:crtbegin.o
WINDOWS_CXX_LINK_PREFIX += -lunwind -lc++abi -lc++ -lc
# AppInst uses SceIpmi internally; keep both direct dependencies in the main ELF.
# They must follow the objects so LLD preserves the same dependency order as
# the official compiler-driver build.
WINDOWS_CXX_LINK_SUFFIX := -lSceIpmi -lSceAppInstUtil
WINDOWS_CXX_LINK_SUFFIX += -lSceNotification -lkernel_web -lSceLibcInternal
WINDOWS_CXX_LINK_SUFFIX += -lSceNet -lpthread -lc_stub_weak -lkernel_stub_weak
WINDOWS_CXX_LINK_SUFFIX += -l:crtend.o -l:crtn.o
WINDOWS_PKG_WORKER_LINK_SUFFIX := -lSceSystemService -lSceUserService
WINDOWS_PKG_WORKER_LINK_SUFFIX += -lSceAppInstUtil -lSceNotification
WINDOWS_PKG_WORKER_LINK_SUFFIX += -lkernel_sys -lSceNet -lpthread
WINDOWS_PKG_WORKER_LINK_SUFFIX += -lSceLibcInternal -lkernel_web
WINDOWS_PKG_WORKER_LINK_SUFFIX += -lc_stub_weak -lkernel_stub_weak
WINDOWS_PKG_WORKER_LINK_SUFFIX += -l:crtend.o -l:crtn.o
define run
$(RUN_ENV) && $(1)
endef
else
define run
$(1)
endef
endif

all: bfpilot

$(BFPILOT_OBJS) $(BFPILOT_ARCHIVE_OBJS) $(PKG_WORKER_OBJ) $(PKG_WORKER_BIN) $(PKG_SOURCE_BIN) $(FULL_ARCHIVE_BIN) $(SMB_LIBRARY): $(TOOLCHAIN_STAMP)
$(BFPILOT_OBJS): $(APP_BUILD_STAMP)

bfpilot: $(BFPILOT_BIN)

gen/assets:
	$(call run,mkdir -p $@)

gen/assets/%.c: assets/% scripts/pack_blob.py | gen/assets
	$(call run,$(PYTHON) scripts/pack_blob.py page $< $@ --path $*)

# Helper programs and the CA list are embedded packed (src/packed_blob.h).
build/internal/%.lzma: build/internal/%.elf scripts/pack_blob.py
	$(call run,$(PYTHON) scripts/pack_blob.py lzma $< $@)

build/internal/cacert.lzma: third_party/cacert/cacert.pem scripts/pack_blob.py
	$(call run,$(PYTHON) scripts/pack_blob.py lzma $< $@)

build/bfpilot/src/https_fetch.o: build/internal/cacert.lzma

build/bfpilot/%.o: %.c Makefile compile_wrapper.py
	$(call run,mkdir -p $(dir $@))
	$(call run,$(CC_CMD) $(BFPILOT_CFLAGS) -c $< -o $@)

# The worker is embedded as bytes in the public bfpilot.elf. It is never a
# release artifact and exists in build/ only long enough to feed .incbin.
build/internal/%.o: src/%.c src/kernel_guard.h src/pkg_protocol.h src/appinst_pkg_abi.h src/pkg_worker_uri.h src/pkg_source_wire.h src/firmware.h Makefile
	$(call run,mkdir -p $(dir $@))
	$(call run,$(CC_CMD) -Os -Wall -Wextra -Werror -MMD -MP -Isrc -c $< -o $@)

ifeq ($(HOST_IS_WINDOWS),1)
$(PKG_WORKER_BIN): $(PKG_WORKER_OBJ)
	$(call run,$(WINDOWS_CXX_LD_CMD) -o $@ $(WINDOWS_CXX_LINK_PREFIX) $(PKG_WORKER_OBJ) $(WINDOWS_PKG_WORKER_LINK_SUFFIX))
	$(call run,$(STRIP_CMD) --strip-all $@)
else
$(PKG_WORKER_BIN): $(PKG_WORKER_OBJ)
	$(call run,"$(CC)" $(COMMON_LDFLAGS) -o $@ $(PKG_WORKER_OBJ) -lSceSystemService -lSceUserService -lSceAppInstUtil -lSceNotification -lkernel_sys -lpthread)
	$(call run,$(STRIP_CMD) --strip-all $@)
endif

build/bfpilot/src/pkg_worker_client.o: $(PKG_WORKER_BIN:.elf=.lzma)

$(PKG_SOURCE_BIN): $(PKG_SOURCE_INPUTS) $(APP_BUILD_STAMP) $(SMB_LIBRARY) $(NTFS_LIBRARY) scripts/build_pkg_source.py compile_wrapper.py Makefile
	$(call run,$(PYTHON) scripts/build_pkg_source.py $(PKG_SOURCE_CURL_ARG) $(PKG_SOURCE_NTFS_ARG))

build/bfpilot/src/pkg_source_client.o: $(PKG_SOURCE_BIN:.elf=.lzma)

$(FULL_ARCHIVE_BIN): $(FULL_ARCHIVE_INPUTS) scripts/build_full_archive_helper.py src/fs_at.c src/fs_at.h src/kernel_guard.c src/kernel_guard.h
	$(call run,$(PYTHON) scripts/build_full_archive_helper.py)

build/bfpilot/src/full_archive_client.o: $(FULL_ARCHIVE_BIN:.elf=.lzma)

$(SMB_LIBRARY): $(SMB_INPUTS) scripts/build_smb_library.py
	$(call run,$(PYTHON) scripts/build_smb_library.py)

ifneq ($(NTFS_LIBRARY),)
$(NTFS_LIBRARY): $(NTFS_INPUTS)
	$(call run,"$(CARGO)" build --offline --locked --release --target $(NTFS_RUST_TARGET) --manifest-path $(NTFS_MANIFEST) --target-dir $(NTFS_TARGET_DIR))
endif

build/bfpilot-archive/%.o: %.cpp Makefile compile_wrapper.py
	$(call run,mkdir -p $(dir $@))
	$(call run,$(CXX_CMD) $(ARCHIVE_WORKER_CXXFLAGS) $(ARCHIVE_WORKER_DEFINES) $(ARCHIVE_SEVENZ_DEFINES) $(ARCHIVE_WORKER_INCLUDES) -DUNRAR -DBFPILOT_ARCHIVE_INTEGRATED=1 -c $< -o $@)

build/bfpilot-archive/%.o: %.c Makefile compile_wrapper.py
	$(call run,mkdir -p $(dir $@))
	$(call run,$(CC_CMD) $(ARCHIVE_WORKER_CFLAGS) $(ARCHIVE_WORKER_DEFINES) $(ARCHIVE_SEVENZ_DEFINES) $(ARCHIVE_WORKER_INCLUDES) -DBFPILOT_ARCHIVE_INTEGRATED=1 -c $< -o $@)

ifeq ($(HOST_IS_WINDOWS),1)
$(BFPILOT_BIN): $(BFPILOT_OBJS) $(if $(filter 1,$(ENABLE_ARCHIVE)),$(BFPILOT_ARCHIVE_OBJS)) $(APP_ASSETS) $(SMB_LIBRARY) $(NET_CURL_PREREQ) $(NTFS_LIBRARY)
	$(file >build/bfpilot-link.rsp,$(BFPILOT_OBJS) $(BFPILOT_LINK_ARCHIVE_OBJS) $(SMB_LIBRARY) $(NET_CURL_LINK) $(NTFS_LIBRARY))
	$(call run,$(WINDOWS_CXX_LD_CMD) -o $@ $(WINDOWS_CXX_LINK_PREFIX) $(LARGE_ALLOC_WRAPS) @build/bfpilot-link.rsp $(WINDOWS_CXX_LINK_SUFFIX))
	$(call run,$(STRIP_CMD) --strip-all $@)
else
$(BFPILOT_BIN): $(BFPILOT_OBJS) $(if $(filter 1,$(ENABLE_ARCHIVE)),$(BFPILOT_ARCHIVE_OBJS)) $(APP_ASSETS) $(SMB_LIBRARY) $(NET_CURL_PREREQ) $(NTFS_LIBRARY)
	$(call run,"$(CXX)" $(COMMON_LDFLAGS) $(addprefix -Wl$(comma),$(LARGE_ALLOC_WRAPS)) $(LINK_NO_AS_NEEDED) -lSceIpmi -o $@ $(BFPILOT_OBJS) $(BFPILOT_LINK_ARCHIVE_OBJS) $(SMB_LIBRARY) $(NET_CURL_LINK) $(NTFS_LIBRARY) -lSceAppInstUtil $(ARCHIVE_WORKER_LDFLAGS))
	$(call run,$(STRIP_CMD) --strip-all $@)
endif

# Release builds must carry FTP/WebDAV and NTFS; default builds omit both.
ifneq ($(filter release,$(MAKECMDGOALS)),)
ifeq ($(strip $(BFPILOT_NET_CURL_PREFIX)),)
$(error release needs BFPILOT_NET_CURL_PREFIX (the pinned libcurl install))
endif
ifneq ($(BFPILOT_HTTPS),1)
$(error release needs a curl install that was built with --tls)
endif
ifneq ($(BFPILOT_NTFS_IMAGE),1)
$(error release needs BFPILOT_NTFS_IMAGE=1)
endif
endif
release: inspect-imports
	@echo "release: FTP/WebDAV and NTFS enabled"
inspect-imports: all
	$(call run,BFPILOT_HTTPS=$(BFPILOT_HTTPS) bash scripts/inspect_imports.sh $(BFPILOT_BIN))

deploy-bfpilot: bfpilot
	$(call run,$(DEPLOY_CMD) -h $(PS5_HOST) -p $(PS5_PORT) $(BFPILOT_BIN))

ps5-diag:
	$(call run,$(PYTHON) scripts/ps5_diag.py)

ps5-smoke:
	$(call run,$(PYTHON) scripts/ps5_smoke.py)

ps5-storage-audit:
	$(call run,$(PYTHON) scripts/ps5_storage_audit.py)

ps5-archive-perf:
	$(call run,$(PYTHON) scripts/ps5_archive_perf.py)

ps5-transfer-perf:
	$(call run,$(PYTHON) scripts/ps5_transfer_perf.py)

clean:
	$(call run,rm -rf $(BFPILOT_BIN) $(LEGACY_HELPER_BINS) build gen)

.SECONDARY: $(GEN_SRCS)
-include $(BFPILOT_OBJS:.o=.d) $(BFPILOT_ARCHIVE_OBJS:.o=.d) $(PKG_WORKER_OBJ:.o=.d)
.PHONY: release all bfpilot inspect-imports clean deploy-bfpilot ps5-diag ps5-smoke ps5-storage-audit ps5-archive-perf ps5-transfer-perf
