# QuickJS WASM Build
#
# Compiles quickjs-ng + our interface layer into a single .wasm WASI reactor binary.
# Requires wasi-sdk to be installed. Run `make setup` to install it automatically.

WASI_SDK_VERSION_REQUIRED = 32
WASI_SDK ?= /tmp/wasi-sdk
CC = $(WASI_SDK)/bin/clang
CXX = $(WASI_SDK)/bin/clang++
AR = $(WASI_SDK)/bin/llvm-ar
SYSROOT = $(WASI_SDK)/share/wasi-sysroot

# QuickJS source directory (upstream submodule, patched into build/quickjs-ng/)
QJS_DIR = quickjs-ng
QJS_PATCHED_DIR = $(BUILD_DIR)/quickjs-ng
QJS_CHECKPOINT_PATCH = c/quickjs-ng-checkpoint.patch
QJS_CHECKPOINT_SRC = c/quickjs-checkpoint.c

# Source files
QJS_SRCS = \
	$(QJS_DIR)/quickjs.c \
	$(QJS_DIR)/dtoa.c \
	$(QJS_DIR)/libregexp.c \
	$(QJS_DIR)/libunicode.c

INTERFACE_SRC = c/interface.c

# Output
BUILD_DIR = build
OUTPUT = quickjs.wasm

# Optimization level for the main quickjs.wasm build.
# -Oz (optimize aggressively for size) shrinks the binary substantially with
# no measurable runtime regression for our workloads. Override with e.g.
# `make OPT=-O2` to trade size for a bit more speed.
OPT ?= -Oz

# Post-process a linked wasm binary with binaryen's wasm-opt for a further
# size reduction (strips debug info + size-optimizes the code). This is applied
# to both quickjs.wasm and the extension .so files.
#
# `binaryen` is a devDependency, so after `pnpm install` it is available at
# node_modules/.bin/wasm-opt. Fall back to a wasm-opt on PATH otherwise. If
# wasm-opt isn't found at all, the build continues (with a warning) rather than
# hard-failing.
WASM_OPT ?= $(shell if [ -x node_modules/.bin/wasm-opt ]; then echo node_modules/.bin/wasm-opt; else echo wasm-opt; fi)

# $(call wasm_opt,<file>[,<level>]): optimize <file> in place, for size by default.
define wasm_opt
	@if command -v $(WASM_OPT) >/dev/null 2>&1; then \
		before=$$(wc -c < $(1)); \
		$(WASM_OPT) $(or $(2),-Oz) --strip-debug --strip-producers $(1) -o $(1); \
		after=$$(wc -c < $(1)); \
		echo "wasm-opt: $(1) $$before -> $$after bytes"; \
	else \
		echo "wasm-opt: not found, skipping $(1) (install binaryen for a smaller binary)"; \
	fi
endef

# Compiler flags
#
# BUILDING_QJS_SHARED: since quickjs-ng 0.16 (commit 66adc82), JS_EXTERN only
# carries default visibility when this is defined. Without it, -fvisibility=hidden
# hides the JS_* API from the dynamic symbol table and extension .so files can no
# longer resolve them at runtime through -Wl,--export-dynamic.
CFLAGS = \
	--target=wasm32-wasip1 \
	--sysroot=$(SYSROOT) \
	$(OPT) \
	-flto \
	-I$(QJS_PATCHED_DIR) \
	-I$(QJS_DIR) \
	-Ic \
	-D_GNU_SOURCE \
	-D_WASI_EMULATED_PROCESS_CLOCKS \
	-D_WASI_EMULATED_SIGNAL \
	-DQJS_BUILD_LIBC=0 \
	-DBUILDING_QJS_SHARED \
	-fvisibility=hidden \
	-Wall \
	-Wno-implicit-fallthrough \
	-Wno-sign-compare \
	-Wno-missing-field-initializers \
	-Wno-unused-parameter \
	-Wno-unused-but-set-variable

# Linker flags
LDFLAGS = \
	--target=wasm32-wasip1 \
	--sysroot=$(SYSROOT) \
	$(OPT) \
	-flto \
	-mexec-model=reactor \
	-lwasi-emulated-process-clocks \
	-lwasi-emulated-signal \
	-Wl,--strip-debug \
	-Wl,--wrap=__secs_to_zone \
	-Wl,--export-dynamic \
	-Wl,--export=__stack_pointer \
	-Wl,-z,stack-size=1048576 \
	-Wl,--export=__indirect_function_table \
	-Wl,--growable-table \
	-Wl,--export=malloc \
	-Wl,--export=free \
	-Wl,--export=realloc \
	-Wl,--export=calloc \
	-Wl,--export=memcpy \
	-Wl,--export=memset \
	-Wl,--export=memmove \
	-Wl,--export=memcmp \
	-Wl,--export=memchr \
	-Wl,--export=strlen \
	-Wl,--export=strcmp \
	-Wl,--export=strncmp \
	-Wl,--export=strchr \
	-Wl,--export=strrchr \
	-Wl,--export=strstr \
	-Wl,--export=strcpy \
	-Wl,--export=strncpy \
	-Wl,--export=strcat \
	-Wl,--export=strncat \
	-Wl,--export=strdup \
	-Wl,--export=stpcpy \
	-Wl,--export=strtol \
	-Wl,--export=strtoul \
	-Wl,--export=strtod \
	-Wl,--export=atoi \
	-Wl,--export=atof \
	-Wl,--export=isalpha \
	-Wl,--export=isalnum \
	-Wl,--export=isdigit \
	-Wl,--export=isxdigit \
	-Wl,--export=isspace \
	-Wl,--export=isprint \
	-Wl,--export=isupper \
	-Wl,--export=islower \
	-Wl,--export=toupper \
	-Wl,--export=tolower \
	-Wl,--export=snprintf \
	-Wl,--export=sprintf \
	-Wl,--export=vsnprintf \
	-Wl,--export=sscanf \
	-Wl,--export=qsort \
	-Wl,--export=bsearch \
	-Wl,--export=strerror \
	-Wl,--export=abort \
	-Wl,--export=sin \
	-Wl,--export=cos \
	-Wl,--export=tan \
	-Wl,--export=asin \
	-Wl,--export=acos \
	-Wl,--export=atan \
	-Wl,--export=atan2 \
	-Wl,--export=sqrt \
	-Wl,--export=pow \
	-Wl,--export=exp \
	-Wl,--export=log \
	-Wl,--export=log2 \
	-Wl,--export=log10 \
	-Wl,--export=fabs \
	-Wl,--export=floor \
	-Wl,--export=ceil \
	-Wl,--export=round \
	-Wl,--export=trunc \
	-Wl,--export=fmod \
	-Wl,--export=fmin \
	-Wl,--export=fmax \
	-Wl,--export=cbrt \
	-Wl,--export=exp2 \
	-Wl,--export=sinh \
	-Wl,--export=cosh \
	-Wl,--export=tanh \
	-Wl,--export=asinh \
	-Wl,--export=acosh \
	-Wl,--export=atanh \
	-Wl,--export=copysign \
	-Wl,--export=ldexp \
	-Wl,--export=frexp \
	-Wl,--export=modf \
	-Wl,--export=remainder \
	-Wl,--export=JS_RegisterContinuationClass

# Object files
QJS_OBJS = $(patsubst $(QJS_DIR)/%.c,$(BUILD_DIR)/%.o,$(QJS_SRCS))
INTERFACE_OBJ = $(BUILD_DIR)/interface.o

ALL_OBJS = $(QJS_OBJS) $(INTERFACE_OBJ)

# Extension compiler flags (C, PIC, no LTO)
EXT_CFLAGS = \
	--target=wasm32-wasip1 \
	--sysroot=$(SYSROOT) \
	-fPIC $(OPT) \
	-I$(QJS_PATCHED_DIR) \
	-I$(QJS_DIR)

# Extension compiler flags (C++20, PIC, no LTO)
#
# Note: wasi-sdk 32 does not auto-add the libc++ include path on clang++ for
# wasm32-wasip1 (it only adds the libc include dirs), so we add it explicitly
# with -isystem. This keeps the order correct (libc++ before sysroot's libc).
EXT_CXXFLAGS = \
	--target=wasm32-wasip1 \
	--sysroot=$(SYSROOT) \
	-isystem $(SYSROOT)/include/wasm32-wasip1/c++/v1 \
	-fPIC $(OPT) -std=c++20 \
	-fno-exceptions -fno-rtti \
	-D_LIBCPP_HAS_NO_THREADS \
	-D_LIBCPP_DISABLE_EXTERN_TEMPLATE

# Extensions: URL (backed by ada-url)
# The libc++ string.cpp.o is extracted from the archive and linked directly
# to provide std::basic_string<char> method implementations that ada uses.
# The wstring (wchar_t) symbols it pulls in are dead code never called at runtime.
EXT_URL_DIR = extensions/url
EXT_URL_BUILD = $(EXT_URL_DIR)/build
WASM_LIB_DIR = $(SYSROOT)/lib/wasm32-wasip1
EXT_URL_OBJS = \
	$(EXT_URL_DIR)/url.o \
	$(EXT_URL_DIR)/ada/ada.o \
	$(EXT_URL_DIR)/cxxstubs.o \
	$(EXT_URL_BUILD)/string.cpp.o
EXT_URL_SO = $(EXT_URL_DIR)/url.so

# Extensions: Encoding (TextEncoder / TextDecoder)
# Pure C extension; no C++ dependencies needed.
EXT_ENC_DIR = extensions/encoding
EXT_ENC_SO = $(EXT_ENC_DIR)/encoding.so

# Extensions: Headers
EXT_HDR_DIR = extensions/headers
EXT_HDR_SO = $(EXT_HDR_DIR)/headers.so

# Extensions: structuredClone
EXT_SC_DIR = extensions/structured-clone
EXT_SC_SO = $(EXT_SC_DIR)/structured-clone.so

# Extensions: Crypto (Web Crypto API backed by mbedTLS 4.0 PSA)
EXT_CRYPTO_DIR = extensions/crypto
EXT_CRYPTO_BUILD = $(EXT_CRYPTO_DIR)/build
MBEDTLS_DIR = $(EXT_CRYPTO_DIR)/mbedtls

# mbedTLS / PSA Crypto include paths
MBEDTLS_INCLUDES = \
	-I$(MBEDTLS_DIR)/include \
	-I$(MBEDTLS_DIR)/tf-psa-crypto/include \
	-I$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/include \
	-I$(MBEDTLS_DIR)/tf-psa-crypto/drivers/everest/include \
	-I$(MBEDTLS_DIR)/tf-psa-crypto/drivers/everest/include/tf-psa-crypto/private/everest \
	-I$(MBEDTLS_DIR)/tf-psa-crypto/drivers/everest/include/tf-psa-crypto/private/everest/kremlib \
	-I$(MBEDTLS_DIR)/tf-psa-crypto/core \
	-I$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src \
	-I$(MBEDTLS_DIR)/library

# mbedTLS config: use our custom WASM config for both mbedTLS and TF-PSA-Crypto
MBEDTLS_CONFIG_FLAGS = \
	-DMBEDTLS_CONFIG_FILE='"mbedtls_config_wasm.h"' \
	-DTF_PSA_CRYPTO_CONFIG_FILE='"mbedtls_config_wasm.h"' \
	-I$(EXT_CRYPTO_DIR)

# Crypto extension C flags
EXT_CRYPTO_CFLAGS = $(EXT_CFLAGS) $(MBEDTLS_INCLUDES) $(MBEDTLS_CONFIG_FLAGS) \
	-Wno-unused-function -Wno-unused-variable

# PSA Core source files
MBEDTLS_PSA_CORE_SRCS = \
	$(MBEDTLS_DIR)/tf-psa-crypto/core/psa_crypto.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/core/psa_crypto_client.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/core/psa_crypto_driver_wrappers_no_static.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/core/psa_crypto_slot_management.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/core/psa_crypto_storage.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/core/psa_its_file.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/core/tf_psa_crypto_config.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/core/tf_psa_crypto_version.c

# Builtin driver source files
MBEDTLS_BUILTIN_SRCS = \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/aes.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/asn1parse.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/asn1write.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/base64.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/bignum.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/bignum_core.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/bignum_mod.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/bignum_mod_raw.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/block_cipher.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/cipher.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/cipher_wrap.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/constant_time.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/ecdh.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/ecdsa.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/ecp.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/ecp_curves.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/ecp_curves_new.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/entropy.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/entropy_poll.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/gcm.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/md.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/nist_kw.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/oid.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/pem.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/pk.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/pk_ecc.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/pk_rsa.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/pk_wrap.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/pkcs5.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/pkparse.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/pkwrite.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/platform.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/platform_util.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/psa_crypto_aead.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/psa_crypto_cipher.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/psa_crypto_ecp.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/psa_crypto_ffdh.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/psa_crypto_hash.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/psa_crypto_mac.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/psa_crypto_pake.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/psa_crypto_rsa.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/psa_util.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/rsa.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/rsa_alt_helpers.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/sha1.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/sha256.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/sha512.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/builtin/src/threading.c

# Everest (X25519/Curve25519)
MBEDTLS_EVEREST_SRCS = \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/everest/library/everest.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/everest/library/x25519.c \
	$(MBEDTLS_DIR)/tf-psa-crypto/drivers/everest/library/Hacl_Curve25519_joined.c

# Top-level library (error strings)
MBEDTLS_LIB_SRCS = \
	$(MBEDTLS_DIR)/library/error.c

# All mbedTLS sources
MBEDTLS_ALL_SRCS = $(MBEDTLS_PSA_CORE_SRCS) $(MBEDTLS_BUILTIN_SRCS) $(MBEDTLS_EVEREST_SRCS) $(MBEDTLS_LIB_SRCS)

# Object files: flatten into build dir
MBEDTLS_ALL_OBJS = $(patsubst %.c,$(EXT_CRYPTO_BUILD)/%.o,$(notdir $(MBEDTLS_ALL_SRCS)))

# Add the crypto.c object
EXT_CRYPTO_OBJ = $(EXT_CRYPTO_BUILD)/crypto.o
EXT_CRYPTO_ALL_OBJS = $(EXT_CRYPTO_OBJ) $(MBEDTLS_ALL_OBJS)
EXT_CRYPTO_SO = $(EXT_CRYPTO_DIR)/crypto.so

.PHONY: all clean setup check-wasi-sdk

all: check-wasi-sdk $(OUTPUT) $(EXT_URL_SO) $(EXT_ENC_SO) $(EXT_HDR_SO) $(EXT_SC_SO) $(EXT_CRYPTO_SO)

# Verify wasi-sdk is installed and matches the required version
check-wasi-sdk:
	@if [ ! -f "$(WASI_SDK)/VERSION" ]; then \
		echo ""; \
		echo "ERROR: wasi-sdk not found at $(WASI_SDK)"; \
		echo ""; \
		echo "Run 'make setup' to install wasi-sdk $(WASI_SDK_VERSION_REQUIRED) automatically,"; \
		echo "or set WASI_SDK to point to an existing installation."; \
		echo ""; \
		exit 1; \
	fi
	@INSTALLED=$$(head -1 "$(WASI_SDK)/VERSION" | cut -d. -f1); \
	if [ "$$INSTALLED" != "$(WASI_SDK_VERSION_REQUIRED)" ]; then \
		echo ""; \
		echo "ERROR: wasi-sdk version mismatch"; \
		echo "  Required: $(WASI_SDK_VERSION_REQUIRED)"; \
		echo "  Installed: $$INSTALLED (at $(WASI_SDK))"; \
		echo ""; \
		echo "Run 'make setup' to install the correct version."; \
		echo ""; \
		exit 1; \
	fi

# Download and install the correct wasi-sdk version for the current platform
setup:
	@echo "Installing wasi-sdk $(WASI_SDK_VERSION_REQUIRED)..."
	@case "$$(uname -s)-$$(uname -m)" in \
		Linux-x86_64)  PLATFORM="x86_64-linux" ;; \
		Linux-aarch64) PLATFORM="arm64-linux" ;; \
		Darwin-arm64)  PLATFORM="arm64-macos" ;; \
		Darwin-x86_64) PLATFORM="x86_64-macos" ;; \
		*) echo "Unsupported platform: $$(uname -s)-$$(uname -m)"; exit 1 ;; \
	esac; \
	URL="https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-$(WASI_SDK_VERSION_REQUIRED)/wasi-sdk-$(WASI_SDK_VERSION_REQUIRED).0-$$PLATFORM.tar.gz"; \
	echo "Downloading $$URL"; \
	rm -rf "$(WASI_SDK)"; \
	mkdir -p "$(WASI_SDK)"; \
	curl -sL "$$URL" | tar xz -C "$(WASI_SDK)" --strip-components=1; \
	echo ""; \
	echo "wasi-sdk $(WASI_SDK_VERSION_REQUIRED) installed to $(WASI_SDK)"

$(OUTPUT): $(ALL_OBJS)
	$(CC) $(LDFLAGS) -o $@ $^
	$(call wasm_opt,$@)

$(QJS_PATCHED_DIR)/.patched: $(QJS_DIR)/quickjs.c $(QJS_DIR)/quickjs.h $(QJS_CHECKPOINT_PATCH) | $(BUILD_DIR)
	mkdir -p $(QJS_PATCHED_DIR)
	cp $(QJS_DIR)/quickjs.c $(QJS_DIR)/quickjs.h $(QJS_PATCHED_DIR)/
	git apply --directory=$(QJS_PATCHED_DIR) $(QJS_CHECKPOINT_PATCH)
	touch $@

$(QJS_PATCHED_DIR)/quickjs.h $(QJS_PATCHED_DIR)/quickjs.c: $(QJS_PATCHED_DIR)/.patched
	@test -f $@ || rm -f $(QJS_PATCHED_DIR)/.patched

$(BUILD_DIR)/quickjs.o: $(QJS_PATCHED_DIR)/quickjs.c $(QJS_PATCHED_DIR)/quickjs.h $(QJS_CHECKPOINT_SRC) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/%.o: $(QJS_DIR)/%.c $(QJS_PATCHED_DIR)/quickjs.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/interface.o: $(INTERFACE_SRC) $(QJS_PATCHED_DIR)/quickjs.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

.PHONY: test-checkpoint-native check-checkpoint-fields print-checkpoint-fields
check-checkpoint-fields print-checkpoint-fields: $(QJS_PATCHED_DIR)/quickjs.c $(QJS_PATCHED_DIR)/quickjs.h
	@node test/checkpoint-fields.mjs $@ $(CC) $(CFLAGS) $<

test-checkpoint-native: $(QJS_PATCHED_DIR)/quickjs.c $(QJS_PATCHED_DIR)/quickjs.h $(QJS_CHECKPOINT_SRC)
	cc -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I$(QJS_PATCHED_DIR) -I$(QJS_DIR) -Ic -D_GNU_SOURCE \
		test/native/test_checkpoint.c $(QJS_PATCHED_DIR)/quickjs.c \
		$(QJS_DIR)/dtoa.c $(QJS_DIR)/libregexp.c $(QJS_DIR)/libunicode.c \
		-lm -lpthread -o $(BUILD_DIR)/test_checkpoint_ng
	$(BUILD_DIR)/test_checkpoint_ng test/native/test_checkpoint.js

# Compact continuation support is built directly into quickjs-ng (`quickjs.wasm`)
# and the standard extensions (`extensions/*/*.so`). Keep the `compact` and
# `compact-extensions` aliases for existing build scripts.
.PHONY: compact compact-extensions
compact: check-wasi-sdk $(OUTPUT)
compact-extensions: check-wasi-sdk $(EXT_URL_SO) $(EXT_ENC_SO) $(EXT_HDR_SO) $(EXT_SC_SO) $(EXT_CRYPTO_SO)

# URL extension: compile C source
$(EXT_URL_DIR)/url.o: $(EXT_URL_DIR)/url.c extensions/engine-compat.h $(QJS_PATCHED_DIR)/quickjs.h
	$(CC) $(EXT_CFLAGS) -I$(EXT_URL_DIR) -c -o $@ $<

# URL extension: compile ada C++ source
$(EXT_URL_DIR)/ada/ada.o: $(EXT_URL_DIR)/ada/ada.cpp
	$(CXX) $(EXT_CXXFLAGS) -c -o $@ $<

# URL extension: compile C++ runtime stubs
$(EXT_URL_DIR)/cxxstubs.o: $(EXT_URL_DIR)/cxxstubs.cpp
	$(CXX) $(EXT_CXXFLAGS) -c -o $@ $<

# URL extension: extract libc++ std::string implementation
$(EXT_URL_BUILD)/string.cpp.o: | $(EXT_URL_BUILD)
	$(AR) x $(WASM_LIB_DIR)/libc++.a string.cpp.o --output=$(EXT_URL_BUILD)

$(EXT_URL_BUILD):
	mkdir -p $(EXT_URL_BUILD)

# URL extension: link as shared library
$(EXT_URL_SO): $(EXT_URL_OBJS)
	$(WASI_SDK)/bin/wasm-ld \
		--shared --no-entry --export-dynamic --allow-undefined --strip-debug \
		-o $@ $(EXT_URL_OBJS)
	$(call wasm_opt,$@)

# Encoding extension: compile C source
$(EXT_ENC_DIR)/encoding.o: $(EXT_ENC_DIR)/encoding.c extensions/engine-compat.h $(QJS_PATCHED_DIR)/quickjs.h
	$(CC) $(EXT_CFLAGS) -c -o $@ $<

# Encoding extension: link as shared library
$(EXT_ENC_SO): $(EXT_ENC_DIR)/encoding.o
	$(WASI_SDK)/bin/wasm-ld \
		--shared --no-entry --export-dynamic --allow-undefined --strip-debug \
		-o $@ $<
	$(call wasm_opt,$@)

# Headers extension: compile and link
$(EXT_HDR_DIR)/headers.o: $(EXT_HDR_DIR)/headers.c extensions/engine-compat.h $(QJS_PATCHED_DIR)/quickjs.h
	$(CC) $(EXT_CFLAGS) -c -o $@ $<

$(EXT_HDR_SO): $(EXT_HDR_DIR)/headers.o
	$(WASI_SDK)/bin/wasm-ld \
		--shared --no-entry --export-dynamic --allow-undefined --strip-debug \
		-o $@ $<
	$(call wasm_opt,$@)

# structuredClone extension: compile and link
$(EXT_SC_DIR)/structured-clone.o: $(EXT_SC_DIR)/structured-clone.c extensions/engine-compat.h $(QJS_PATCHED_DIR)/quickjs.h
	$(CC) $(EXT_CFLAGS) -c -o $@ $<

$(EXT_SC_SO): $(EXT_SC_DIR)/structured-clone.o
	$(WASI_SDK)/bin/wasm-ld \
		--shared --no-entry --export-dynamic --allow-undefined --strip-debug \
		-o $@ $<
	$(call wasm_opt,$@)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# ---- Crypto extension ----

$(EXT_CRYPTO_BUILD):
	mkdir -p $(EXT_CRYPTO_BUILD)

# Compile crypto.c (our extension code)
$(EXT_CRYPTO_BUILD)/crypto.o: $(EXT_CRYPTO_DIR)/crypto.c $(QJS_PATCHED_DIR)/quickjs.h | $(EXT_CRYPTO_BUILD)
	$(CC) $(EXT_CRYPTO_CFLAGS) -c -o $@ $<

# Compile mbedTLS sources. We use VPATH-like pattern rules via a define+eval loop
# to map each source file to its corresponding .o in the build directory.
define MBEDTLS_COMPILE_RULE
$(EXT_CRYPTO_BUILD)/$(notdir $(1:.c=.o)): $(1) | $(EXT_CRYPTO_BUILD)
	$(CC) $(EXT_CRYPTO_CFLAGS) -c -o $$@ $$<
endef
$(foreach src,$(MBEDTLS_ALL_SRCS),$(eval $(call MBEDTLS_COMPILE_RULE,$(src))))

# Link crypto extension as shared library
$(EXT_CRYPTO_SO): $(EXT_CRYPTO_ALL_OBJS)
	$(WASI_SDK)/bin/wasm-ld \
		--shared --no-entry --export-dynamic --allow-undefined --strip-debug \
		-o $@ $(EXT_CRYPTO_ALL_OBJS)
	$(call wasm_opt,$@)

clean:
	rm -rf $(BUILD_DIR) $(OUTPUT) \
		$(EXT_URL_DIR)/url.o $(EXT_URL_DIR)/ada/ada.o \
		$(EXT_URL_DIR)/cxxstubs.o $(EXT_URL_BUILD) \
		$(EXT_URL_SO) \
		$(EXT_ENC_DIR)/encoding.o $(EXT_ENC_SO) \
		$(EXT_HDR_DIR)/headers.o $(EXT_HDR_SO) \
		$(EXT_SC_DIR)/structured-clone.o $(EXT_SC_SO) \
		$(EXT_CRYPTO_BUILD) $(EXT_CRYPTO_SO)
