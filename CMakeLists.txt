cmake_minimum_required(VERSION 3.20)
cmake_policy(SET CMP0077 NEW)
if(POLICY CMP0156)
  cmake_policy(SET CMP0156 NEW)
endif()
project(
  wolfram
  VERSION 0.60.0
  DESCRIPTION "A C/C++ SDK for the AT Protocol"
  LANGUAGES C CXX)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The version lives only in the `VERSION` above; derive the public
# WOLFRAM_VERSION_* macros from PROJECT_VERSION. Done this early so every
# target below can use them, not just `wolfram`.
string(REPLACE "." ";" WOLFRAM_VERSION_PARTS "${PROJECT_VERSION}")
list(GET WOLFRAM_VERSION_PARTS 0 WOLFRAM_VERSION_MAJOR)
list(GET WOLFRAM_VERSION_PARTS 1 WOLFRAM_VERSION_MINOR)
list(GET WOLFRAM_VERSION_PARTS 2 WOLFRAM_VERSION_PATCH)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

add_compile_options(
  -Wall
  -Wextra
  -Wpedantic
  $<$<C_COMPILER_ID:Clang>:-Wno-gcc-compat>
  -Wno-unused-function)

# Console/embedded cross-compilation targets. When any is ON, desktop-specific
# dependencies (libcurl, OpenSSL, pthreads) are replaced with platform stubs.
option(WOLFRAM_BUILD_WII "Build for Nintendo Wii (devkitPPC/libogc)" OFF)
option(WOLFRAM_BUILD_WIIU "Build for Nintendo Wii U (devkitPPC/wut)" OFF)
option(WOLFRAM_MHD_SHIM
       "Use the bundled libmicrohttpd shim instead of the real library" OFF)
option(WOLFRAM_BUILD_3DS "Build for Nintendo 3DS (devkitARM/libctru)" OFF)

# Build the Classic Mac OS 9 XRPC transport as a standalone transport library.
# The full Wolfram SDK still requires a Mac OS 9 crypto backend; the transport
# itself is useful to Platinum and other classic clients that authenticate via
# an external bridge and therefore do not need local OAuth/DPoP signing.
option(WOLFRAM_BUILD_MACOS9_TRANSPORT
       "Build the Classic Mac OS 9 Open Transport/macTLS XRPC transport" OFF)
set(WOLFRAM_MACTLS_ROOT "" CACHE PATH
    "macTLS source root containing os9/ostls_async.h")

# Windows cross-compilation (MinGW-w64). Uses Win32 APIs instead of POSIX.
#
# MinGW-w64 ships no libcurl, OpenSSL or POSIX regex for the target, so this
# builds the same subset of the library as the consoles do (it joins
# WOLFRAM_BUILD_EMBEDDED below): no OAuth client, server, CLI, tests or
# examples, with the consoles' mbedTLS-backed crypto. It has no network
# transport yet; see src/transport/windows_tls.c and docs/windows.md.
option(WOLFRAM_BUILD_WINDOWS "Build for Windows (MinGW-w64 cross-compilation)"
       OFF)

# Declared here (far above the rest of the WOLFRAM_BUILD_* option cluster
# below) because the WOLFRAM_BUILD_SERVER block reads it around line 564,
# long before its own option() would otherwise run. option() only supplies a
# default when the variable is not yet defined, and cmake's if() treats a
# variable no option() has touched yet as unset/false regardless of the
# documented default — so a `cmake -DWOLFRAM_BUILD_SERVER=ON` configure with
# no explicit -DWOLFRAM_BUILD_TESTS silently built zero of the server test
# executables (test_xrpc_server*, test_sync_publish_e2e/_server, test_pds_repo)
# while `ctest` still reported 100% passed, because it never saw them.
option(WOLFRAM_BUILD_TESTS "Build unit tests" ON)
option(WOLFRAM_BUILD_SPACES
       "Build the experimental AT Protocol Spaces protocol code (hosted only)"
       OFF)

option(WOLFRAM_BUILD_OAUTH_NODE "Build the hosted Wolfram OAuth pairing node" OFF)

# The OAuth node is a hosted web service. It deliberately never enters an
# embedded build.
# Enabling it also enables the existing HTTP/XRPC server module.
# Derived: true for any target that builds the console subset of the library.
# That is every console, and for now Windows too: like them it has no libcurl
# or OpenSSL to build the hosted modules against. Windows leaves this list when
# it gains hosted backends of its own; WOLFRAM_BUILD_NON_POSIX below is the
# axis that stays true for it.
if(WOLFRAM_BUILD_WII
   OR WOLFRAM_BUILD_WIIU
   OR WOLFRAM_BUILD_3DS
   OR WOLFRAM_BUILD_WINDOWS)
  set(WOLFRAM_BUILD_EMBEDDED ON)
else()
  set(WOLFRAM_BUILD_EMBEDDED OFF)
endif()

# libFuzzer harnesses for the decoders that read untrusted bytes (firehose,
# label and chat frames, CAR/MST/commit blocks, Jetstream and the generated
# lexicon JSON decoders). Off by default and host-only; see docs/fuzzing.md.
# The sanitizer flags are added here, before any dependency is fetched, so
# cJSON and libcbor are instrumented along with libwolfram: a harness that
# only instruments its own file cannot see coverage inside the decoders.
option(WOLFRAM_BUILD_FUZZ
       "Build libFuzzer harnesses for the untrusted-input decoders (host only)"
       OFF)
if(WOLFRAM_BUILD_FUZZ)
  if(WOLFRAM_BUILD_EMBEDDED OR WOLFRAM_BUILD_MACOS9_TRANSPORT)
    message(FATAL_ERROR "WOLFRAM_BUILD_FUZZ is only supported on hosted builds")
  endif()
  # Clang links libFuzzer; any other compiler gets a replay-only driver
  # (test/fuzz/replay_main.c) that runs the committed corpus under the same
  # sanitizers, so a regression input still replays without a fuzzer.
  if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    set(WOLFRAM_FUZZ_ENGINE libfuzzer)
    add_compile_options(-fsanitize=fuzzer-no-link,address,undefined)
  else()
    set(WOLFRAM_FUZZ_ENGINE replay)
    add_compile_options(-fsanitize=address,undefined)
  endif()
  add_compile_options(-fno-sanitize-recover=undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

if(WOLFRAM_BUILD_OAUTH_NODE AND WOLFRAM_BUILD_EMBEDDED)
  message(FATAL_ERROR "WOLFRAM_BUILD_OAUTH_NODE is only supported on hosted builds")
endif()
if(WOLFRAM_BUILD_OAUTH_NODE)
  set(WOLFRAM_BUILD_SERVER ON CACHE BOOL "" FORCE)
endif()

option(WOLFRAM_BUILD_NODE "Build the Node.js addon (wolfram_core.node)" OFF)

# The Node addon loads into Node's process; like the OAuth node it is a hosted
# feature and deliberately never enters an embedded build.
if(WOLFRAM_BUILD_NODE AND WOLFRAM_BUILD_EMBEDDED)
  message(FATAL_ERROR "WOLFRAM_BUILD_NODE is only supported on hosted builds")
endif()

# Building the Node addon pins two configure settings here, before any target
# or FetchContent dependency below reads them:
#
#  - CMAKE_POSITION_INDEPENDENT_CODE: a Node module is a loadable object and
#    the libwolfram archive members linked into it are compiled into it, so
#    they must be PIC.
#  - BUILD_SHARED_LIBS: the module links libwolfram's static archive so only
#    the members the update contract references are pulled into it, and it
#    carries no @rpath dependency on a libwolfram.dylib of the host build.
#    libcbor's own option() below defaults BUILD_SHARED_LIBS to ON when the
#    variable is unset, which would make libwolfram itself shared.
if(WOLFRAM_BUILD_NODE)
  if(BUILD_SHARED_LIBS)
    message(FATAL_ERROR "WOLFRAM_BUILD_NODE links the static archive; reconfigure with -DBUILD_SHARED_LIBS=OFF")
  endif()
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build a shared libwolfram" FORCE)
endif()

# The Windows build is a static archive only, for the same reason the console
# builds are: the console subset keeps sources whose hosted halves it leaves
# out (the generated lexicon wrappers call the OAuth-aware auth client, for
# one), so the archive carries references nothing in the subset defines. A
# program linked with --gc-sections drops the functions it never calls along
# with those references, which is how every console client links. A DLL
# exports everything, discards nothing, and cannot be linked. libcbor's own
# option() below would otherwise default BUILD_SHARED_LIBS to ON.
if(WOLFRAM_BUILD_WINDOWS)
  if(BUILD_SHARED_LIBS)
    message(FATAL_ERROR "WOLFRAM_BUILD_WINDOWS builds a static archive only; reconfigure with -DBUILD_SHARED_LIBS=OFF")
  endif()
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build a shared libwolfram" FORCE)
endif()

# Derived: true where the OAuth client is built. It needs libcurl's URL API, so
# the hosted builds and the two consoles on the curl transport have it; the Wii
# and Windows do not (yet).
if(NOT WOLFRAM_BUILD_EMBEDDED
   OR WOLFRAM_BUILD_WIIU
   OR WOLFRAM_BUILD_3DS)
  set(WOLFRAM_BUILD_OAUTH_CLIENT ON)
else()
  set(WOLFRAM_BUILD_OAUTH_CLIENT OFF)
endif()

# Derived: true for any non-POSIX target (embedded or Windows)
if(WOLFRAM_BUILD_EMBEDDED OR WOLFRAM_BUILD_WINDOWS)
  set(WOLFRAM_BUILD_NON_POSIX ON)
else()
  set(WOLFRAM_BUILD_NON_POSIX OFF)
endif()

# Transport selection is a separate axis from platform, because "embedded" is
# not one thing. The Wii and Windows use the hand-rolled socket transport
# (xrpc_wii.c / websocket_wii.c), which speaks HTTP and WebSocket over the
# connection interface in src/transport/wii_tls.h. Each of the two supplies its
# own implementation of that interface: wii_tls.c is written against libogc's
# net_* API and so only builds for the Wii, and windows_tls.c is the Windows
# one, which does not open connections yet.
#
# The Wii U and the 3DS are the other case: devkitPro packages libcurl for the
# Wii U (dkp-pacman -S wiiu-curl), and the 3DS vendors a pinned curl (see the
# 3DS block below), so both use the same curl-based
# transport as desktop. Routing either through the socket transport instead
# left libwolfram.a with undefined wii_tls_* symbols -- invisible inside a
# static archive, but a hard link failure for any executable that actually used
# XRPC.
#
# Crypto stays keyed off the embedded axis regardless: no console ships OpenSSL
# and neither does MinGW-w64, so they all use the mbedTLS-backed crypto_wii.c.
if(WOLFRAM_BUILD_WII OR WOLFRAM_BUILD_WINDOWS)
  set(WOLFRAM_USE_SOCKET_TRANSPORT ON)
else()
  set(WOLFRAM_USE_SOCKET_TRANSPORT OFF)
endif()

if(NOT WOLFRAM_BUILD_NON_POSIX)
  find_package(CURL REQUIRED)
  find_package(OpenSSL REQUIRED)
  find_package(Threads REQUIRED)
endif()
if(NOT WOLFRAM_BUILD_EMBEDDED)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(SECP256K1 libsecp256k1)
    pkg_check_modules(ZSTD libzstd)
    pkg_check_modules(CARES libcares>=1.28)
  endif()
  if(NOT ZSTD_FOUND)
    find_path(ZSTD_INCLUDE_DIR NAMES zstd.h)
    find_library(ZSTD_LIBRARY NAMES zstd)
    if(ZSTD_INCLUDE_DIR AND ZSTD_LIBRARY)
      set(ZSTD_FOUND TRUE)
      set(ZSTD_INCLUDE_DIRS ${ZSTD_INCLUDE_DIR})
      set(ZSTD_LIBRARIES ${ZSTD_LIBRARY})
      set(ZSTD_VERSION "system")
    endif()
  endif()
  if(NOT SECP256K1_FOUND)
    find_path(SECP256K1_INCLUDE_DIR NAMES secp256k1.h)
    find_library(SECP256K1_LIBRARY NAMES secp256k1)
    if(SECP256K1_INCLUDE_DIR AND SECP256K1_LIBRARY)
      set(SECP256K1_FOUND TRUE)
      set(SECP256K1_INCLUDE_DIRS ${SECP256K1_INCLUDE_DIR})
      set(SECP256K1_LIBRARIES ${SECP256K1_LIBRARY})
    endif()
  endif()
endif()

# cJSON v1.7.19 and libcbor v0.13.0 declare old cmake_minimum_required versions
# which CMake 4.x rejects. Configure them with 3.10 policies.
set(CMAKE_POLICY_VERSION_MINIMUM 3.10 CACHE STRING "" FORCE)

include(FetchContent)
if(WOLFRAM_BUILD_WINDOWS)
  # cJSON builds itself and its tests with its own -Werror warning set, and
  # MinGW-w64's isnan()/isinf() macros narrow their double argument to float
  # internally, which trips -Wfloat-conversion in cJSON.c. The warning is about
  # the C runtime's header, not cJSON's arithmetic, so build cJSON with the
  # ordinary flags here.
  set(ENABLE_CUSTOM_COMPILER_FLAGS OFF CACHE BOOL "" FORCE)
elseif(WOLFRAM_BUILD_FUZZ)
  # The same -Werror set fails a fuzz build on a newer Clang than cJSON's
  # release knew (macOS SDK sprintf deprecation under Homebrew LLVM). The
  # fuzzer wants cJSON instrumented, not linted, so use the ordinary flags.
  set(ENABLE_CUSTOM_COMPILER_FLAGS OFF CACHE BOOL "" FORCE)
endif()
FetchContent_Declare(
  cjson GIT_REPOSITORY https://github.com/DaveGamble/cJSON.git GIT_TAG v1.7.19)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
FetchContent_MakeAvailable(cjson)
target_compile_options(cjson PRIVATE -Wno-keyword-macro)

FetchContent_Declare(libcbor GIT_REPOSITORY https://github.com/PJK/libcbor.git
                     GIT_TAG v0.13.0)
set(WITH_TESTS OFF CACHE BOOL "" FORCE)
set(WITH_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CBOR_PRETTY_PRINTER OFF CACHE BOOL "" FORCE)
set(SANITIZE OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(libcbor)
set_target_properties(cbor PROPERTIES POSITION_INDEPENDENT_CODE ON)

# base64url is pinned to an immutable commit because upstream tags nothing
# (only refs/heads/master). To update: review the upstream commit you want,
# change GIT_TAG below to its full SHA-1, and verify a clean configure/build
# and the base64url tests still pass. librb64u.c is compiled directly by
# wolfram; the other vendored deps are documented in docs/roadmap.md.
FetchContent_Declare(
  base64url
  GIT_REPOSITORY https://github.com/jons/base64url.git
  GIT_TAG bef728355ec576a678c5525b51697ccbd07b881d
  # The upstream project is Autotools-only. Point MakeAvailable at an absent
  # subdirectory so it populates the sources without trying to add a CMake
  # subproject; wolfram compiles librb64u.c directly below.
  SOURCE_SUBDIR cmake-not-used)
FetchContent_MakeAvailable(base64url)

# Node's headers for the addon target below. Pinned by tarball SHA-256 for the
# same reason every dependency here is: CI must reproduce the build without
# trusting a moving dist directory. Consumers building against their own Node
# headers set WOLFRAM_NODE_HEADERS_DIR instead and this fetch never runs.
FetchContent_Declare(
  node_headers
  URL https://nodejs.org/dist/v22.21.1/node-v22.21.1-headers.tar.gz
  URL_HASH SHA256=17fe8018b051e9ce255868c301e4b305194185479c0b1831f8625fa96057c9e5
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)

# Lexicon generator tool — C++ replacement for the removed tools/wf_lexgen.py. A
# development-time codegen tool, so it is always built (not gated on
# WOLFRAM_BUILD_TESTS) and ready to regenerate atproto_lex.{h,c}. It links the
# vendored cJSON and needs OpenSSL headers, which the desktop build already
# requires; non-POSIX cross-targets have no OpenSSL and skip the tool.
if(NOT WOLFRAM_BUILD_NON_POSIX)
  add_executable(wf_lexgen_tool tools/wf_lexgen.cpp)
  set_target_properties(wf_lexgen_tool PROPERTIES CXX_STANDARD 23)
  target_include_directories(
    wf_lexgen_tool PRIVATE ${cjson_SOURCE_DIR} ${cjson_BINARY_DIR}
                           ${OPENSSL_INCLUDE_DIR})
  target_link_libraries(wf_lexgen_tool PRIVATE cjson OpenSSL::Crypto)
endif()

if(WOLFRAM_BUILD_MACOS9_TRANSPORT)
  if(NOT WOLFRAM_MACTLS_ROOT)
    message(FATAL_ERROR
      "WOLFRAM_BUILD_MACOS9_TRANSPORT=ON requires "
      "-DWOLFRAM_MACTLS_ROOT=/path/to/macTLS")
  endif()
  if(NOT EXISTS "${WOLFRAM_MACTLS_ROOT}/os9/ostls_async.h")
    message(FATAL_ERROR
      "WOLFRAM_MACTLS_ROOT does not contain os9/ostls_async.h")
  endif()

  # The Classic Mac OS 9 XRPC transport, built as its own library.
  #
  # This is deliberately not part of libwolfram. The full SDK still needs a
  # Classic Mac OS 9 crypto backend for OAuth/DPoP signing and verification,
  # whereas this transport is usable on its own by any client that
  # authenticates through an external bridge (Platinum) and therefore needs no
  # local signing. Keeping it separate makes the missing crypto backend explicit
  # instead of implying the whole SDK builds here.
  #
  # It also has no cJSON dependency. cJSON is C99 and would not compile under a
  # strict C89 CodeWarrior configuration, so the XRPC error envelope is decoded
  # by a small bounded scanner inside xrpc_mac9.c. That leaves the target with
  # nothing but libc and macTLS, which is what makes it linkable into a Mac OS
  # 9 application at all.
  add_library(wolfram-macos9-transport STATIC
              src/transport/xrpc_mac9.c
              src/transport/macos9_tls.c
              src/update/update_core.c
              src/failure.c
              src/transport/proxy_id.c
              src/rate_limit.c
              src/response_headers.c
              src/retry.c
              src/cdn.c
              src/drag.c)
  target_include_directories(
    wolfram-macos9-transport
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE ${WOLFRAM_MACTLS_ROOT}/os9)

  # Enforce the C89/CodeWarrior-era constraints on the host build instead of
  # only documenting them. The rest of the tree is C23; without this the target
  # would happily accept mid-block declarations, `//` comments and C99 libc
  # calls that a CodeWarrior-era compiler rejects, and CI would pass on code
  # that cannot be built for the platform it exists to serve.
  #
  # CMake spells C89 as the dialect value 90, which with extensions disabled
  # becomes -std=c90: no GNU keywords, no C99 anything. -Wvla rules out variable
  # length arrays, which C89 does not have, and -Wdeclaration-after-statement
  # plus -Wstrict-prototypes catch the two constructs CodeWarrior's default
  # language mode rejects most often.
  set_target_properties(wolfram-macos9-transport PROPERTIES
                        C_STANDARD 90
                        C_STANDARD_REQUIRED ON
                        C_EXTENSIONS OFF)
  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(wolfram-macos9-transport PRIVATE
                           -Wdeclaration-after-statement
                           -Wstrict-prototypes
                           -Wvla)
  endif()

  target_compile_definitions(
    wolfram-macos9-transport
    PUBLIC WOLFRAM_VERSION_MAJOR=${WOLFRAM_VERSION_MAJOR}
           WOLFRAM_VERSION_MINOR=${WOLFRAM_VERSION_MINOR}
           WOLFRAM_VERSION_PATCH=${WOLFRAM_VERSION_PATCH}
           WOLFRAM_VERSION_STRING="${PROJECT_VERSION}")
endif()

add_library(
  wolfram
  # Transport
  $<IF:$<BOOL:${WOLFRAM_USE_SOCKET_TRANSPORT}>,src/transport/xrpc_wii.c,src/transport/xrpc.c>
  $<IF:$<BOOL:${WOLFRAM_USE_SOCKET_TRANSPORT}>,src/transport/websocket_wii.c,src/transport/websocket.c>
  # Identity
  src/identity/identity.c
  # Crypto
  $<IF:$<BOOL:${WOLFRAM_BUILD_EMBEDDED}>,src/crypto/crypto_wii.c,src/crypto/crypto.c>
  # base58btc shared by both crypto backends (pure C)
  src/crypto/base58.c
  # Private-key multibase codec (goat/atcrypto form, pure C)
  src/crypto/key_multibase.c
  # Repository (DAG-CBOR, CID, CAR, MST, commit, record, diff, sync)
  src/repo/cbor.c
  src/repo/cid.c
  src/repo/car.c
  src/repo/commit.c
  src/repo/mst.c
  src/repo/diff.c
  src/repo/record.c
  src/repo/repo.c
  src/repo/sync.c
  src/repo/blob_download.c
  src/repo/cbor_build.c
  src/repo/cbor_map_find.c
  # Host-only block pager (#276): a console client has no page store yet
  $<$<NOT:$<BOOL:${WOLFRAM_BUILD_EMBEDDED}>>:src/repo/block_pager.c>
  ${base64url_SOURCE_DIR}/librb64u.c
  # Session
  src/session/session.c
  $<$<BOOL:${WOLFRAM_BUILD_OAUTH_CLIENT}>:src/session/auth_client.c>
  $<$<BOOL:${WOLFRAM_BUILD_OAUTH_CLIENT}>:src/agent/agent_oauth.c>
  # OAuth pairing client: pure begin/poll parsing and driver, console-buildable
  src/session/oauth/pairing.c
  # Client self-update: manifest, versions, SHA-256 (console-buildable)
  src/update/update_core.c
  src/update/manifest.c
  # OAuth (metadata, PKCE, DPoP, PAR, state, callback, flow)
  $<$<BOOL:${WOLFRAM_BUILD_OAUTH_CLIENT}>:
  src/session/oauth/util.c
  src/session/oauth/meta.c
  src/session/oauth/pkce.c
  src/session/oauth/dpop.c
  src/session/oauth/clock.c
  src/session/oauth/par.c
  src/session/oauth/state.c
  src/session/oauth/callback.c
  src/session/oauth/flow.c
  src/session/oauth/signin.c
  src/session/oauth/scope.c
  src/session/oauth/relay.c
  >
  $<$<BOOL:${WOLFRAM_BUILD_OAUTH_CLIENT}>:src/session/oauth/$<IF:$<BOOL:${WOLFRAM_BUILD_EMBEDDED}>,keys_mbedtls.c,keys_openssl.c>>
  # OAuth resource-server verification (Bearer + DPoP)
  $<$<NOT:$<BOOL:${WOLFRAM_BUILD_EMBEDDED}>>:src/oauth/verify.c>
  # Jetstream
  src/jetstream/jetstream.c
  src/jetstream/replay.c
  # Label subscriptions
  src/label/label.c
  # Label query/get (request/response)
  src/label/label_query.c
  # Label subscribeLabels agent consumption wrapper
  src/agent/label_subscribe_typed.c
  # Syntax validation
  cpp/wolfram/syntax.cpp
  # AT Protocol Spaces URIs (experimental, console-buildable)
  src/spaces/uri.c
  # TID generation clock
  $<IF:$<BOOL:${WOLFRAM_BUILD_EMBEDDED}>,src/platform/wii_tid.c,src/tid.c>
  # Lexicon validation (C++ with RAII for cJSON)
  $<$<NOT:$<BOOL:${WOLFRAM_BUILD_EMBEDDED}>>:cpp/wolfram/validate.cpp>
  # High-level agent API
  src/agent/agent.c
  src/agent/agent_repo_sync.c
  src/agent/post.c
  src/agent/embed_typed.c
  src/agent/feed.c
  src/agent/graph.c
  src/agent/graph_lists.c
  src/agent/notification.c
  src/agent/agent_ext.c
  src/agent/feed_typed.c
  src/agent/post_display.c
  src/agent/muted_words.c
  src/agent/post_view_typed.c
  src/agent/thread_typed.c
  src/agent/graph_typed.c
  src/agent/graph_social_typed.c
  src/agent/graph_write.c
  src/agent/actor_typed.c
  src/agent/sync_list_typed.c
  src/agent/actor_prefs_typed.c
  src/agent/actor_status_typed.c
  src/agent/moderation_report_typed.c
  src/agent/contact_typed.c
  src/agent/labeler_typed.c
  src/agent/video_typed.c
  src/agent/identity_typed.c
  src/agent/notification_v2_typed.c
  src/agent/bookmark_typed.c
  src/agent/list_typed.c
  src/agent/moderation_typed.c
  src/agent/notification_typed.c
  src/agent/repo_typed.c
  src/agent/ageassurance_typed.c
  src/agent/feedgen_typed.c
  src/agent/saved_feeds.c
  src/agent/profile_tab.c
  src/agent/profile_tab_fetch.c
  src/agent/feed_gen_typed.c
  # getFeedSkeleton builder (validate/dedupe/cursor pagination)
  src/server/feedgen.c
  src/agent/unspecced_typed.c
  src/agent/draft_typed.c
  src/agent/temp_typed.c
  src/agent/notification_prefs_typed.c
  src/agent/chat_typed.c
  src/agent/chat_mod_events.c
  src/agent/admin_typed.c
  src/agent/sync_typed.c
  $<$<NOT:$<BOOL:${WOLFRAM_BUILD_EMBEDDED}>>:src/agent/server_typed.c>
  src/agent/lexicon_typed.c
  src/agent/threadgate_postgate.c
  src/agent/moderation_actions.c
  src/agent/lexcall.c
  src/agent/pagination.c
  src/agent/push_endpoint.c
  src/agent/create_record.c
  src/agent/moderation.c
  src/agent/moderation_apply.c
  src/agent/label_persist.c
  src/agent/identity_mgmt.c
  # Owned typed wrappers for tools.ozone.report/queue/signature moderation ops
  src/agent/ozone_moderation_ops_typed.c
  # High-level BskyAgent convenience wrapper
  src/agent/bsky_agent.c
  # Rich text / facet detection (C++ RAII, no allocation-leak paths)
  cpp/wolfram/richtext.cpp
  # Firehose subscribeRepos subscription
  src/sync/sync_subscribe.c
  # Firehose subscription event frame production (builder)
  src/sync/sync_publish.c
  # Firehose commit verification
  src/sync/sync_verify.c
  # End-to-end record commit signature verification
  src/repo/verify.c
  # Generated lexicon endpoint wrappers
  src/atproto_lex.c
  # Server account management (PDS server-side)
  $<$<NOT:$<BOOL:${WOLFRAM_BUILD_EMBEDDED}>>:src/server/server.c>
  # Service-auth (service JWT) token issuance + verification
  $<$<NOT:$<BOOL:${WOLFRAM_BUILD_EMBEDDED}>>:src/server/service_auth.c>
  # DID PLC operation build / sign / submit helpers
  src/plc/plc.c
  # Pre-registered rotation keys for account recovery (#272)
  src/plc/plc_recovery.c
  # New utilities and embed support
  src/util.c
  src/time.c
  src/failure.c
  src/rate_limit.c
  src/response_headers.c
  src/transport/proxy_id.c
  src/retry.c
  src/cdn.c
  src/transport/xrpc_via.c
  src/media/media_url.c
  src/colibri/colibri_host.c
  src/colibri/colibri_typed.c
  src/crypto/sha384.c
  src/chat_group.c
  src/drag.c
  src/attach.c
  src/agent/attach_upload.c
  src/update/ed25519.c
  src/update/signature.c
  src/qr.c
  src/crypto/base64url_strict.c
  src/agent/blob.c
  # Blob persistence removed: migrated to MetalBear project.
  src/agent/embed.c
  # Ozone moderation / labeler helper
  src/ozone/ozone.c
  # Owned typed wrappers for trends / suggested users / thread v2
  src/agent/unspecced_trends_typed.c
  # Owned typed wrappers for the tools.ozone.* namespaces
  src/agent/ozone_typed.c
  # Owned typed wrappers for the remaining tools.ozone.moderation.* endpoints
  src/agent/ozone_admin_typed.c
  # Generic JSON round-trip / schema-subset validation
  $<IF:$<BOOL:${WOLFRAM_BUILD_NON_POSIX}>,src/json/json.c,cpp/wolfram/json.cpp>
  # Image dimension probing via vendored stb_image (header-only, third_party/)
  src/image.c
  $<$<BOOL:${WOLFRAM_BUILD_OAUTH_NODE}>:src/node/oauth_node.c>)

if(WOLFRAM_BUILD_SPACES)
  if(WOLFRAM_BUILD_EMBEDDED OR WOLFRAM_BUILD_WINDOWS)
    message(FATAL_ERROR "WOLFRAM_BUILD_SPACES is only supported on hosted builds")
  endif()
  # BLAKE3 for the LtHash set hash, pinned to the commit of tag 1.8.8. Only the
  # portable C implementation is built, so every host compiles the same code.
  FetchContent_Declare(
    blake3
    GIT_REPOSITORY https://github.com/BLAKE3-team/BLAKE3.git
    GIT_TAG 282d06646f0f47d90091e3413d0be2ba5bee3b1e
    SOURCE_SUBDIR cmake-not-used)
  FetchContent_MakeAvailable(blake3)
  # Its own object library, so BLAKE3 does not inherit wolfram's warning flags
  # and its symbols stay out of libwolfram's exports: a consumer may link its
  # own copy.
  add_library(
    wolfram_blake3 OBJECT
    ${blake3_SOURCE_DIR}/c/blake3.c ${blake3_SOURCE_DIR}/c/blake3_dispatch.c
    ${blake3_SOURCE_DIR}/c/blake3_portable.c)
  set_target_properties(
    wolfram_blake3 PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET
                                                           hidden)
  target_compile_definitions(
    wolfram_blake3
    PRIVATE BLAKE3_API= BLAKE3_PRIVATE= BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2
            BLAKE3_NO_AVX512 BLAKE3_USE_NEON=0)
  target_sources(
    wolfram
    PRIVATE $<TARGET_OBJECTS:wolfram_blake3>
            src/spaces/httpsig.c
            src/spaces/kem.c
            src/spaces/lthash.c
            src/spaces/sf.c
            src/spaces/token.c)
  target_include_directories(wolfram PRIVATE ${blake3_SOURCE_DIR}/c)
  # Lets a consumer test for the experimental headers' implementation.
  target_compile_definitions(wolfram PUBLIC WOLFRAM_HAS_SPACES)
endif()

if(WOLFRAM_BUILD_OAUTH_NODE)
  add_executable(wolfram-oauth-node tools/oauth_node.c)
  target_include_directories(wolfram-oauth-node PRIVATE ${cjson_SOURCE_DIR} ${cjson_BINARY_DIR})
  target_link_libraries(wolfram-oauth-node PRIVATE wolfram Threads::Threads OpenSSL::Crypto)
endif()

target_compile_definitions(
  wolfram
  PUBLIC WOLFRAM_VERSION_MAJOR=${WOLFRAM_VERSION_MAJOR}
         WOLFRAM_VERSION_MINOR=${WOLFRAM_VERSION_MINOR}
         WOLFRAM_VERSION_PATCH=${WOLFRAM_VERSION_PATCH}
         WOLFRAM_VERSION_STRING="${PROJECT_VERSION}")

# POSIX feature-test macros.
#
# glibc hides strdup, strndup, struct sigaction, clock_gettime, gmtime_r and
# friends behind a feature-test macro under strict ISO C, while macOS and the
# BSDs expose them by default. Without this, a Linux build produces implicit
# declarations of strdup — which returns int, so the pointer is truncated on
# 64-bit — and hard errors like "storage size of 'sa' isn't known". The
# Dockerfile set CFLAGS=-D_DEFAULT_SOURCE to paper over this, but CI and any
# other consumer did not, so Linux builds broke there instead.
#
# Set it on the target so every consumer inherits it and no source file has to
# remember; most of the affected files are generated and cannot carry a #define.
# Console toolchains (newlib/devkitPro) supply their own headers, so scope this
# to hosted POSIX platforms.
if(UNIX
   AND NOT WOLFRAM_BUILD_WII
   AND NOT WOLFRAM_BUILD_WIIU
   AND NOT WOLFRAM_BUILD_3DS)
  target_compile_definitions(wolfram PUBLIC _POSIX_C_SOURCE=200809L
                                            _DEFAULT_SOURCE)
  if(APPLE)
    # _POSIX_C_SOURCE alone hides BSD extensions in Apple's libc.
    target_compile_definitions(wolfram PUBLIC _DARWIN_C_SOURCE)
  endif()
endif()

# Embedded/console platform support
if(WOLFRAM_BUILD_WII)
  target_sources(wolfram PRIVATE src/platform/wii_platform.c
                                 src/platform/openssl_compat.c src/transport/wii_tls.c)
  target_compile_definitions(wolfram PUBLIC WOLFRAM_WII)
  target_include_directories(wolfram PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
                                             ${LIBOGC}/include)
  # mbedTLS is cross-compiled as a Wii portlib (see tools/build_wii_mbedtls.sh).
  # Keep the custom portlib local by default so setup never requires root.
  # WII_PORTLIBS may override the location for packaged toolchains.
  if(DEFINED ENV{WII_PORTLIBS})
    set(WII_PORTLIBS "$ENV{WII_PORTLIBS}")
  else()
    set(WII_PORTLIBS "${CMAKE_CURRENT_SOURCE_DIR}/build-wii-mbedtls")
  endif()
  if(NOT EXISTS "${WII_PORTLIBS}/lib/libmbedtls.a")
    message(
      FATAL_ERROR
        "WOLFRAM_BUILD_WII=ON requires mbedTLS for the Wii. It was not found "
        "at ${WII_PORTLIBS}/lib/libmbedtls.a. Build it with:\n"
        "    tools/build_wii_mbedtls.sh\n"
        "(network + devkitPro toolchain required).")
  endif()
  target_include_directories(wolfram PRIVATE ${WII_PORTLIBS}/include)
  # Compile against the config the library was built with: the sizes of
  # mbedTLS structures depend on it.
  target_compile_definitions(
    wolfram PRIVATE "MBEDTLS_CONFIG_FILE=\"mbedtls/wii_config.h\"")
  target_link_libraries(
    wolfram
    PUBLIC ogc ${WII_PORTLIBS}/lib/libmbedtls.a
           ${WII_PORTLIBS}/lib/libmbedx509.a
           ${WII_PORTLIBS}/lib/libmbedcrypto.a)
  message(
    STATUS "Building for Nintendo Wii (WOLFRAM_BUILD_WII=ON), mbedTLS linked")
elseif(WOLFRAM_BUILD_WIIU)
  # wiiu_random.c supplies wii_tls_random(), which crypto_wii.c needs for P-256.
  # On the Wii that symbol lives in wii_tls.c, which the Wii U does not build
  # (libogc-only, and the Wii U uses the curl transport instead).
  target_sources(wolfram PRIVATE src/platform/wiiu_platform.c
                                 src/crypto/wiiu_random.c src/platform/openssl_compat.c)
  target_compile_definitions(wolfram PUBLIC WOLFRAM_WIIU)
  target_include_directories(wolfram PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

  # Unlike the Wii, the Wii U does not need mbedTLS cross-compiled by hand:
  # devkitPro packages it (dkp-pacman -S wiiu-mbedtls), so it is found in
  # portlibs alongside wut. The embedded crypto and transport sources shared
  # with the Wii (crypto_wii.c, xrpc_wii.c) include mbedtls headers directly, so
  # this is required, not optional.
  if(DEFINED ENV{DEVKITPRO})
    set(WIIU_PORTLIBS "$ENV{DEVKITPRO}/portlibs/wiiu")
  else()
    set(WIIU_PORTLIBS "/opt/devkitpro/portlibs/wiiu")
  endif()

  if(NOT EXISTS "${WIIU_PORTLIBS}/lib/libmbedtls.a")
    message(
      FATAL_ERROR
        "WOLFRAM_BUILD_WIIU=ON requires mbedTLS for the Wii U. It was not "
        "found at ${WIIU_PORTLIBS}/lib/libmbedtls.a. Install it with:\n"
        "    dkp-pacman -S wiiu-mbedtls\n"
        "or set DEVKITPRO to your devkitPro root.")
  endif()

  # The Wii U uses the curl-based transport (see WOLFRAM_USE_SOCKET_TRANSPORT
  # above), so libcurl is required too. curl is built statically here and its
  # headers need CURL_STATICLIB or they declare the wrong linkage.
  if(NOT EXISTS "${WIIU_PORTLIBS}/lib/libcurl.a")
    message(
      FATAL_ERROR
        "WOLFRAM_BUILD_WIIU=ON requires libcurl for the Wii U. It was not "
        "found at ${WIIU_PORTLIBS}/lib/libcurl.a. Install it with:\n"
        "    dkp-pacman -S wiiu-curl")
  endif()

  target_compile_definitions(wolfram PUBLIC CURL_STATICLIB)
  target_include_directories(wolfram PRIVATE ${WIIU_PORTLIBS}/include)
  target_link_libraries(
    wolfram
    PUBLIC ${WIIU_PORTLIBS}/lib/libcurl.a ${WIIU_PORTLIBS}/lib/libmbedtls.a
           ${WIIU_PORTLIBS}/lib/libmbedx509.a
           ${WIIU_PORTLIBS}/lib/libmbedcrypto.a)
  message(
    STATUS
      "Building for Nintendo Wii U (WOLFRAM_BUILD_WIIU=ON), curl + mbedTLS linked"
  )
elseif(WOLFRAM_BUILD_3DS)
  # 3ds_random.c supplies wii_tls_random(), the mbedTLS f_rng that crypto_wii.c
  # needs for P-256 key generation and ECDSA signing. The Wii gets that symbol
  # from wii_tls.c and the Wii U from wiiu_random.c; the 3DS builds neither
  # (wii_tls.c is libogc-only, and the 3DS does not need an application-provisioned
  # seed because devkitPro's mbedTLS seeds from the console's hardware RNG).
  target_sources(wolfram PRIVATE src/platform/3ds_platform.c
                                 src/crypto/3ds_random.c
                                 src/platform/openssl_compat.c)
  target_compile_definitions(wolfram PUBLIC WOLFRAM_3DS)
  # The 3DS uses the curl-based transport (see WOLFRAM_USE_SOCKET_TRANSPORT
  # above). curl is built against mbedTLS, which is what the
  # application TLS RNG hook in xrpc.c requires; without this definition
  # wf_3ds_apply_tls_rng() would be refused by wf_xrpc_tls_rng_supported().
  # curl is linked statically here, so its headers need CURL_STATICLIB or they
  # declare the wrong linkage.
  target_compile_definitions(wolfram PUBLIC WOLFRAM_CURL_MBEDTLS CURL_STATICLIB)
  target_include_directories(wolfram PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  if(DEFINED ENV{DEVKITPRO})
    set(DEVKITPRO "$ENV{DEVKITPRO}")
  else()
    set(DEVKITPRO /opt/devkitpro)
  endif()
  set(LIBCTRU "${DEVKITPRO}/libctru")
  set(PORTLIBS "${DEVKITPRO}/portlibs/3ds")
  if(NOT EXISTS "${PORTLIBS}/lib/libmbedtls.a")
    message(
      FATAL_ERROR
        "WOLFRAM_BUILD_3DS=ON requires mbedTLS for the 3DS. It was not found "
        "at ${PORTLIBS}/lib/libmbedtls.a. Install it with:\n"
        "    dkp-pacman -S 3ds-mbedtls\n"
        "or set DEVKITPRO to your devkitPro root.")
  endif()
  # curl is built with zlib support, so libcurl.a references
  # inflate()/inflateInit_()/zlibVersion(). Link the portlib explicitly.
  if(NOT EXISTS "${PORTLIBS}/lib/libz.a")
    message(
      FATAL_ERROR
        "WOLFRAM_BUILD_3DS=ON requires zlib for the 3DS (devkitPro's libcurl is "
        "built with zlib support). It was not found at ${PORTLIBS}/lib/libz.a. "
        "Install it with:\n"
        "    dkp-pacman -S 3ds-zlib")
  endif()
  # libcurl is vendored for the 3DS instead of taken from devkitPro, whose
  # 3ds-curl is 8.4.0. This pins curl 8.12.1 and applies one patch
  # (tools/patches/curl-8.12.1-libctru-keepalive.diff): libctru has no
  # SO_KEEPALIVE, so cf-socket.c gets a no-op fallback. curl is built with the
  # same toolchain against devkitPro's mbedTLS and zlib from the portlibs.
  set(CURL_USE_MBEDTLS ON CACHE BOOL "" FORCE)
  set(CURL_USE_OPENSSL OFF CACHE BOOL "" FORCE)
  set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
  set(CURL_USE_LIBSSH OFF CACHE BOOL "" FORCE)
  set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
  set(CURL_ZLIB ON CACHE BOOL "" FORCE)
  set(USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
  set(ENABLE_UNIX_SOCKETS OFF CACHE BOOL "" FORCE)
  set(BUILD_CURL_EXE OFF CACHE BOOL "" FORCE)
  set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
  set(MBEDTLS_INCLUDE_DIR "${PORTLIBS}/include" CACHE PATH "" FORCE)
  set(MBEDTLS_LIBRARY "${PORTLIBS}/lib/libmbedtls.a" CACHE FILEPATH "" FORCE)
  set(MBEDX509_LIBRARY "${PORTLIBS}/lib/libmbedx509.a" CACHE FILEPATH "" FORCE)
  set(MBEDCRYPTO_LIBRARY "${PORTLIBS}/lib/libmbedcrypto.a" CACHE FILEPATH "" FORCE)
  set(ZLIB_INCLUDE_DIR "${PORTLIBS}/include" CACHE PATH "" FORCE)
  set(ZLIB_LIBRARY "${PORTLIBS}/lib/libz.a" CACHE FILEPATH "" FORCE)
  foreach(opt LDAP LDAPS NTLM DICT GOPHER IMAP POP3 SMTP TELNET TFTP FILE RTSP)
    set(CURL_DISABLE_${opt} ON CACHE BOOL "" FORCE)
  endforeach()
  # curl probes the target with try_compile and link checks (sys/socket.h,
  # socket(), recv(), ...). The repo's toolchain files give no libctru include or
  # link path to those probes, so every socket check fails and curl_config.h is
  # wrong. These flags supply the path and the library to the probes.
  set(CMAKE_REQUIRED_INCLUDES ${LIBCTRU}/include ${PORTLIBS}/include)
  set(CMAKE_REQUIRED_LIBRARIES ${LIBCTRU}/lib/libctru.a)
  # newlib declares basename() but does not provide it; say so, or curl's
  # mime.c calls a function no 3DS program can link.
  set(HAVE_BASENAME "" CACHE INTERNAL "")
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -I${LIBCTRU}/include -I${PORTLIBS}/include")
  include(FetchContent)
  FetchContent_Declare(
    curl_3ds
    GIT_REPOSITORY https://github.com/curl/curl.git
    GIT_TAG 57495c64871d18905a0941db9196ef90bafe9a29 # curl-8_12_1
    PATCH_COMMAND git apply --whitespace=nowarn
                  ${CMAKE_CURRENT_SOURCE_DIR}/tools/patches/curl-8.12.1-libctru-keepalive.diff)
  FetchContent_MakeAvailable(curl_3ds)

  target_include_directories(wolfram PRIVATE ${LIBCTRU}/include
                                             ${PORTLIBS}/include)
  target_link_libraries(
    wolfram
    PUBLIC ${LIBCTRU}/lib/libctru.a libcurl_static
           ${PORTLIBS}/lib/libmbedtls.a ${PORTLIBS}/lib/libmbedx509.a
           ${PORTLIBS}/lib/libmbedcrypto.a ${PORTLIBS}/lib/libz.a)
  message(STATUS "Building for Nintendo 3DS (WOLFRAM_BUILD_3DS=ON), libctru + curl + mbedtls linked")
elseif(WOLFRAM_BUILD_WINDOWS)
  # windows_tls.c implements the connection interface the socket transport is
  # written against (src/transport/wii_tls.h). It does not open connections
  # yet, so every network call fails cleanly; it exists so that libwolfram.a
  # has no undefined wii_tls_* symbols, which is the failure the transport
  # comment near the top of this file describes. windows_random.c supplies
  # wii_tls_random(), the mbedTLS f_rng crypto_wii.c needs, from the system RNG.
  target_sources(wolfram PRIVATE src/platform/windows_platform.c
                                 src/transport/windows_tls.c
                                 src/crypto/windows_random.c
                                 src/platform/openssl_compat.c)
  # MinGW-w64's <time.h> only declares gmtime_r() and localtime_r() when asked
  # to. PUBLIC because <wolfram/log.h> calls localtime_r() inline.
  target_compile_definitions(wolfram PUBLIC WOLFRAM_WINDOWS
                                            _POSIX_THREAD_SAFE_FUNCTIONS=200112L)
  target_include_directories(wolfram PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  # Every function in its own section, so a linker run with --gc-sections can
  # drop the ones a program never calls, and with them the references to
  # modules this subset does not build (see the BUILD_SHARED_LIBS note above).
  # .devdeps/windows.cmake sets the same flags; they are repeated here so the
  # build does not depend on which toolchain file or CFLAGS configured it.
  target_compile_options(wolfram PRIVATE -ffunction-sections -fdata-sections)

  # mbedTLS backs crypto_wii.c and openssl_compat.c, exactly as on the consoles.
  # The consoles take it from devkitPro's portlibs; MinGW-w64 packages none, so
  # it is fetched and built here, which keeps the Windows build to one cmake
  # invocation with no prebuild step. Pinned to an immutable commit like the
  # other fetched dependencies: this is the mbedtls-2.28.10 tag, the last
  # release of the 2.28 line crypto_wii.c is written against. To update, change
  # WOLFRAM_MBEDTLS_COMMIT to the commit the new tag points at.
  #
  # SOURCE_SUBDIR points at an absent directory so MakeAvailable only populates
  # the sources (the same device base64url uses above). add_subdirectory() then
  # adds them with EXCLUDE_FROM_ALL, so only mbedcrypto, the one library wolfram
  # links, is ever built; libmbedtls and libmbedx509 are not.
  set(WOLFRAM_MBEDTLS_COMMIT 2fc8413bfcb51354c8e679141b17b3f1a5942561)
  FetchContent_Declare(
    mbedtls
    GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
    GIT_TAG ${WOLFRAM_MBEDTLS_COMMIT}
    SOURCE_SUBDIR cmake-not-used)
  FetchContent_MakeAvailable(mbedtls)
  set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
  set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  # mbedTLS turns its own warnings into errors by default. Its sources are not
  # wolfram's to fix, and a newer compiler must not be able to break this build
  # by finding a new warning in them.
  set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
  add_subdirectory(${mbedtls_SOURCE_DIR} ${mbedtls_BINARY_DIR} EXCLUDE_FROM_ALL)

  # ws2_32 for WSAStartup (windows_platform.c), bcrypt for BCryptGenRandom
  # (windows_random.c). Threads is winpthreads, which MinGW-w64 ships: the
  # console subset uses pthreads and nanosleep() (identity.c, the subscription
  # loops) and the consoles get both from their libc.
  find_package(Threads REQUIRED)
  target_link_libraries(wolfram PUBLIC mbedcrypto Threads::Threads ws2_32
                                       bcrypt)
  message(
    STATUS
      "Building for Windows (WOLFRAM_BUILD_WINDOWS=ON), console subset, mbedTLS linked"
  )

  # A static archive hides undefined symbols until a program links against it,
  # and tests are off for every target on the embedded axis. So this one
  # program is always built for Windows: it calls into each Windows-specific
  # backend above, which turns a missing one into a link failure in this build
  # instead of in a consumer. It is offline and safe to run; see the file.
  add_executable(wolfram_windows_smoke test/windows_smoke.c)
  target_include_directories(wolfram_windows_smoke PRIVATE test)
  target_link_libraries(wolfram_windows_smoke PRIVATE wolfram)
  target_link_options(wolfram_windows_smoke PRIVATE -Wl,--gc-sections)
else()
  target_sources(wolfram PRIVATE src/platform/posix_platform.c)
endif()

# Link-only guard for the consoles that build the OAuth client; see the file.
if(WOLFRAM_BUILD_EMBEDDED AND WOLFRAM_BUILD_OAUTH_CLIENT)
  add_executable(wolfram_oauth_link test/console_oauth_link.c)
  target_link_libraries(wolfram_oauth_link PRIVATE wolfram)
  target_include_directories(wolfram_oauth_link PRIVATE ${cjson_SOURCE_DIR})
  target_link_options(wolfram_oauth_link PRIVATE -Wl,--gc-sections)
  if(WOLFRAM_BUILD_3DS)
    # Without libctru's start-up there is no entry point, --gc-sections then
    # discards everything, and the link proves nothing.
    target_link_options(wolfram_oauth_link PRIVATE -specs=3dsx.specs)
    target_link_libraries(wolfram_oauth_link PRIVATE ${LIBCTRU}/lib/libctru.a)
  else()
    # What devkitPro's Wii U libcurl itself needs, as any Wii U client links.
    foreach(lib brotlidec brotlicommon z)
      target_link_libraries(wolfram_oauth_link
                            PRIVATE $ENV{DEVKITPRO}/portlibs/ppc/lib/lib${lib}.a)
    endforeach()
  endif()
endif()

if(WOLFRAM_BUILD_EMBEDDED)
  #
  # Embedded targets skip examples and tests: there is no host to run them on.
  # The server used to be skipped here too, for want of curl/OpenSSL/pthreads —
  # but that is no longer true of the Wii U, which has curl and mbedTLS in
  # devkitPro's portlibs, pthreads in newlib, and now the libmicrohttpd shim
  # below. It is still true of the Wii and the 3DS, so those keep the old
  # behaviour.
  #
  if(NOT WOLFRAM_BUILD_WIIU)
    set(WOLFRAM_BUILD_SERVER OFF CACHE BOOL "" FORCE)
  endif()
  set(WOLFRAM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(WOLFRAM_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
endif()

# XRPC server module (optional, requires libmicrohttpd — or the shim)
if(WOLFRAM_BUILD_SERVER)
  #
  # libmicrohttpd has no port to the Nintendo consoles, so WOLFRAM_MHD_SHIM
  # substitutes an implementation of the slice xrpc_server.c uses, built on BSD
  # sockets. It is forced on for the Wii U and available everywhere else,
  # because a shim that can only be built for a target nobody can run tests on
  # is a shim nobody can trust: enabling it natively runs the whole existing
  # server suite against it.
  #
  if(WOLFRAM_BUILD_WIIU OR WOLFRAM_BUILD_WII OR WOLFRAM_BUILD_3DS)
    set(WOLFRAM_MHD_SHIM ON CACHE BOOL "" FORCE)
  endif()
  find_package(Threads REQUIRED)
  if(WOLFRAM_MHD_SHIM)
    # Ahead of any system microhttpd.h on the include path, so `#include
    # <microhttpd.h>` resolves to the shim.
    set(MICROHTTPD_INCLUDE_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/include/wolfram/compat")
    set(MICROHTTPD_LIBRARY "")
    target_sources(wolfram PRIVATE src/server/mhd_shim.c)
    message(STATUS "XRPC server using the libmicrohttpd shim")
  else()
    find_path(MICROHTTPD_INCLUDE_DIR NAMES microhttpd.h REQUIRED)
    find_library(MICROHTTPD_LIBRARY NAMES microhttpd REQUIRED)
  endif()
  target_sources(wolfram PRIVATE src/server/xrpc_server.c)
  # RFC 6455 WebSocket upgrade/framing, split out of xrpc_server.c.
  target_sources(wolfram PRIVATE src/server/xrpc_server_ws.c)
  # JSON configuration loader for the XRPC server.
  target_sources(wolfram PRIVATE src/server/xrpc_server_config.c)
  # Blob store server routes removed: migrated to MetalBear project.
  # Feed-generator skeleton server helper (builds on the XRPC server).
  target_sources(wolfram PRIVATE src/server/feedgen_server.c)
  # Generic upstream→downstream WebSocket subscription relay (builds on the XRPC
  # server and the always-built WebSocket client transport).
  target_sources(wolfram PRIVATE src/server/relay_server.c)
  # Service-token / Bearer auth middleware (built on the XRPC server + the
  # OAuth/service-auth verification primitives).
  target_sources(wolfram PRIVATE src/server/xrpc_server_auth.c)
  # Note: repo_store has been moved to MetalBear project
  target_include_directories(wolfram PRIVATE ${MICROHTTPD_INCLUDE_DIR})
  target_link_libraries(wolfram PUBLIC ${MICROHTTPD_LIBRARY} Threads::Threads)

  # SQLite3 for durable repo storage.
  find_package(SQLite3 QUIET)
  if(NOT SQLite3_FOUND)
    find_path(SQLITE3_INCLUDE_DIR NAMES sqlite3.h)
    find_library(SQLITE3_LIBRARY NAMES sqlite3)
    if(SQLITE3_INCLUDE_DIR AND SQLITE3_LIBRARY)
      set(SQLite3_FOUND TRUE)
      set(SQLite3_INCLUDE_DIRS ${SQLITE3_INCLUDE_DIR})
      set(SQLite3_LIBRARIES ${SQLITE3_LIBRARY})
    endif()
  endif()
  #
  # devkitPro packages no SQLite for the Wii U, and there is no system one to
  # find. Build it from the amalgamation instead, which is what SQLite ships for
  # exactly this case. The console is a single process with no other writer, so
  # it needs neither threading nor WAL nor the fcntl locking that newlib does
  # not provide — `unix-none` semantics are correct here rather than a
  # compromise.
  #
  if(NOT SQLite3_FOUND AND WOLFRAM_BUILD_WIIU)
    set(WOLFRAM_SQLITE_AMALGAMATION
        ""
        CACHE
          PATH
          "Directory holding sqlite3.c/sqlite3.h for targets with no packaged SQLite"
    )
    if(NOT WOLFRAM_SQLITE_AMALGAMATION)
      message(
        FATAL_ERROR
          "WOLFRAM_BUILD_WIIU=ON with the server needs SQLite, which "
          "devkitPro does not package. Download the amalgamation from "
          "https://sqlite.org/download.html and point "
          "-DWOLFRAM_SQLITE_AMALGAMATION= at the unpacked directory.")
    endif()
    target_sources(wolfram PRIVATE "${WOLFRAM_SQLITE_AMALGAMATION}/sqlite3.c")
    set_source_files_properties(
      "${WOLFRAM_SQLITE_AMALGAMATION}/sqlite3.c"
      PROPERTIES
        COMPILE_DEFINITIONS
        "SQLITE_THREADSAFE=0;SQLITE_OMIT_WAL=1;SQLITE_OMIT_LOAD_EXTENSION=1;SQLITE_DEFAULT_LOCKING_MODE=1;SQLITE_TEMP_STORE=3"
    )
    set(SQLite3_FOUND TRUE)
    set(SQLite3_INCLUDE_DIRS "${WOLFRAM_SQLITE_AMALGAMATION}")
    set(SQLite3_LIBRARIES "")
    message(STATUS "SQLite3 built from the amalgamation at "
                   "${WOLFRAM_SQLITE_AMALGAMATION}")
  endif()
  if(NOT SQLite3_FOUND)
    message(
      FATAL_ERROR
        "WOLFRAM_BUILD_SERVER=ON requires SQLite3 (needed by the PDS "
        "repo store) but it was not found on this system. Install it "
        "(e.g. `brew install sqlite3` / `apt install libsqlite3-dev`).")
  endif()
  target_include_directories(wolfram PRIVATE ${SQLite3_INCLUDE_DIRS})
  target_link_libraries(wolfram PRIVATE ${SQLite3_LIBRARIES})
  message(
    STATUS "SQLite3 found (${SQLite3_LIBRARIES}) — building PDS repo store")

  if(WOLFRAM_BUILD_TESTS)
    add_executable(test_xrpc_server test/test_xrpc_server.c)
    target_link_libraries(test_xrpc_server PRIVATE wolfram Threads::Threads)
    target_include_directories(
      test_xrpc_server PRIVATE test ${cjson_SOURCE_DIR}
                               ${MICROHTTPD_INCLUDE_DIR})
    add_test(NAME xrpc_server COMMAND test_xrpc_server)

    add_executable(test_xrpc_server_stream test/test_xrpc_server_stream.c)
    target_link_libraries(test_xrpc_server_stream PRIVATE wolfram
                                                          Threads::Threads)
    target_include_directories(test_xrpc_server_stream PRIVATE test
                                                               ${cjson_SOURCE_DIR})
    add_test(NAME xrpc_server_stream COMMAND test_xrpc_server_stream)

    add_executable(test_xrpc_server_sse test/test_xrpc_server_sse.c)
    target_link_libraries(test_xrpc_server_sse PRIVATE wolfram Threads::Threads)
    target_include_directories(
      test_xrpc_server_sse PRIVATE test ${cjson_SOURCE_DIR}
                                   ${MICROHTTPD_INCLUDE_DIR})
    add_test(NAME xrpc_server_sse COMMAND test_xrpc_server_sse)

    add_executable(test_xrpc_server_parallel test/test_xrpc_server_parallel.c)
    target_link_libraries(test_xrpc_server_parallel PRIVATE wolfram Threads::Threads)
    target_include_directories(
      test_xrpc_server_parallel PRIVATE test ${cjson_SOURCE_DIR}
                                       ${MICROHTTPD_INCLUDE_DIR})
    add_test(NAME xrpc_server_parallel COMMAND test_xrpc_server_parallel)

    add_executable(test_xrpc_server_ws test/test_xrpc_server_ws.c)
    target_link_libraries(test_xrpc_server_ws PRIVATE wolfram Threads::Threads)
    target_include_directories(
      test_xrpc_server_ws
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME xrpc_server_ws COMMAND test_xrpc_server_ws)

    add_executable(test_xrpc_server_ws_many test/test_xrpc_server_ws_many.c)
    target_link_libraries(test_xrpc_server_ws_many PRIVATE wolfram
                                                           Threads::Threads)
    target_include_directories(
      test_xrpc_server_ws_many
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME xrpc_server_ws_many COMMAND test_xrpc_server_ws_many)
    # The teardown bug this covers is a use-after-free in threads that are never
    # joined, so the process can still exit 0 while corrupting memory. Make a
    # sanitizer build fail the test instead of merely printing.
    set_tests_properties(
      xrpc_server_ws_many
      PROPERTIES ENVIRONMENT "ASAN_OPTIONS=abort_on_error=1:detect_leaks=0")

    add_executable(test_xrpc_server_ws_slow_client
                   test/test_xrpc_server_ws_slow_client.c)
    target_link_libraries(test_xrpc_server_ws_slow_client
                          PRIVATE wolfram Threads::Threads)
    target_include_directories(
      test_xrpc_server_ws_slow_client
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME xrpc_server_ws_slow_client
             COMMAND test_xrpc_server_ws_slow_client)

    add_executable(test_xrpc_server_ws_never_drains
                   test/test_xrpc_server_ws_never_drains.c)
    target_link_libraries(test_xrpc_server_ws_never_drains
                          PRIVATE wolfram Threads::Threads)
    target_include_directories(
      test_xrpc_server_ws_never_drains
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME xrpc_server_ws_never_drains
             COMMAND test_xrpc_server_ws_never_drains)

    add_executable(test_chat_modevents_sub test/test_chat_modevents_sub.c)
    target_link_libraries(test_chat_modevents_sub PRIVATE wolfram
                                                          Threads::Threads)
    target_include_directories(
      test_chat_modevents_sub
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    # The file's Layer 2 (in-process XRPC server e2e round-trip) is gated on
    # `#if defined(WOLFRAM_BUILD_SERVER)`, but nothing previously defined that C
    # macro for any target — the CMake option only ever controlled which targets
    # got built, not a -D flag — so Layer 2 silently never compiled in even with
    # the option ON. Define it here so the e2e test the file already contains
    # actually runs.
    target_compile_definitions(test_chat_modevents_sub
                               PRIVATE WOLFRAM_BUILD_SERVER)
    add_test(NAME chat_modevents_sub COMMAND test_chat_modevents_sub)

    add_executable(test_relay_server test/test_relay_server.c)
    target_link_libraries(test_relay_server PRIVATE wolfram Threads::Threads)
    target_include_directories(
      test_relay_server
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME relay_server COMMAND test_relay_server)

    add_executable(test_xrpc_server_observer test/test_xrpc_server_observer.c)
    target_link_libraries(test_xrpc_server_observer PRIVATE wolfram
                                                            Threads::Threads)
    target_include_directories(
      test_xrpc_server_observer
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME xrpc_server_observer COMMAND test_xrpc_server_observer)

    add_executable(test_xrpc_server_finalizer test/test_xrpc_server_finalizer.c)
    target_link_libraries(test_xrpc_server_finalizer PRIVATE wolfram
                                                             Threads::Threads)
    target_include_directories(
      test_xrpc_server_finalizer
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME xrpc_server_finalizer COMMAND test_xrpc_server_finalizer)

    find_package(ZLIB)
    if(ZLIB_FOUND)
      add_executable(test_xrpc_server_gzip test/test_xrpc_server_gzip.c)
      target_link_libraries(test_xrpc_server_gzip
                            PRIVATE wolfram Threads::Threads ZLIB::ZLIB)
      target_include_directories(
        test_xrpc_server_gzip
        PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
                ${OPENSSL_INCLUDE_DIR})
      add_test(NAME xrpc_server_gzip COMMAND test_xrpc_server_gzip)
    endif()

    add_executable(test_xrpc_server_auth test/test_xrpc_server_auth.c)
    target_link_libraries(test_xrpc_server_auth PRIVATE wolfram
                                                        Threads::Threads)
    target_include_directories(
      test_xrpc_server_auth
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME xrpc_server_auth COMMAND test_xrpc_server_auth)

    add_executable(test_xrpc_server_config test/test_xrpc_server_config.c)
    target_link_libraries(test_xrpc_server_config PRIVATE wolfram
                                                          Threads::Threads)
    target_include_directories(
      test_xrpc_server_config PRIVATE test ${cjson_SOURCE_DIR}
                                      ${MICROHTTPD_INCLUDE_DIR})
    add_test(NAME xrpc_server_config COMMAND test_xrpc_server_config)

    # sync_publish → subscribeRepos server-side end-to-end round-trip.
    add_executable(test_sync_publish_e2e test/test_sync_publish_e2e.c)
    target_link_libraries(test_sync_publish_e2e PRIVATE wolfram
                                                        Threads::Threads)
    target_include_directories(
      test_sync_publish_e2e
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME sync_publish_e2e COMMAND test_sync_publish_e2e)

    # sync_publish → subscribeRepos → sync_subscribe client end-to-end
    # round-trip, driven by the real subscription client.
    add_executable(test_sync_publish_server test/test_sync_publish_server.c)
    target_link_libraries(test_sync_publish_server PRIVATE wolfram
                                                           Threads::Threads)
    target_include_directories(
      test_sync_publish_server
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME sync_publish_server COMMAND test_sync_publish_server)

    # Durable, writable PDS repo store + core com.atproto.repo serving.
    add_executable(test_pds_repo test/test_pds_repo.c)
    target_link_libraries(test_pds_repo PRIVATE wolfram Threads::Threads)
    target_include_directories(
      test_pds_repo PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
                            ${OPENSSL_INCLUDE_DIR})
    add_test(NAME pds_repo COMMAND test_pds_repo)

    # Per-request repo/blob resolver for a multi-tenant PDS.
    add_executable(test_pds_repo_resolver test/test_pds_repo_resolver.c)
    target_link_libraries(test_pds_repo_resolver PRIVATE wolfram
                                                         Threads::Threads)
    target_include_directories(
      test_pds_repo_resolver
      PRIVATE test ${cjson_SOURCE_DIR} ${MICROHTTPD_INCLUDE_DIR}
              ${OPENSSL_INCLUDE_DIR})
    add_test(NAME pds_repo_resolver COMMAND test_pds_repo_resolver)

    add_executable(test_feedgen_skeleton test/test_feedgen_skeleton.c)
    target_link_libraries(test_feedgen_skeleton PRIVATE wolfram)
    target_include_directories(
      test_feedgen_skeleton PRIVATE test ${cjson_SOURCE_DIR}
                                    ${MICROHTTPD_INCLUDE_DIR})
    add_test(NAME feedgen_skeleton COMMAND test_feedgen_skeleton)
  endif()
endif()

target_include_directories(
  wolfram
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
         $<INSTALL_INTERFACE:include>
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
          ${CMAKE_CURRENT_SOURCE_DIR}/third_party
          ${cjson_SOURCE_DIR}
          ${cjson_BINARY_DIR}
          ${base64url_SOURCE_DIR}
          ${SECP256K1_INCLUDE_DIRS})

if(NOT WOLFRAM_BUILD_EMBEDDED)
  target_link_libraries(wolfram PUBLIC CURL::libcurl cjson OpenSSL::Crypto
                                       Threads::Threads)
else()
  target_link_libraries(wolfram PUBLIC cjson)
endif()
target_link_libraries(wolfram PRIVATE libcbor::libcbor)

# stb_image.h (vendored, third_party/) emits warnings under -Wextra -Wpedantic.
# Silence the toolchain warnings for this single third-party TU only.
set_source_files_properties(src/image.c PROPERTIES COMPILE_FLAGS "-w")

#
# Resolve a pkg-config module's library names to absolute paths.
#
# pkg_check_modules reports bare names ("cares") plus a separate directory list.
# target_link_directories(PRIVATE) does not propagate to consumers, but the
# names do: a static libwolfram hands `-lcares` to whatever links it, without
# the `-L` that makes it findable. On Linux the libraries sit in a default
# search path so nothing noticed; on macOS with Homebrew they do not, and the
# consumer's link fails with "library 'cares' not found".
#
# Absolute paths propagate correctly and need no search path at all.
#
function(wolfram_absolute_libs out_var names dirs)
  set(resolved "")
  foreach(name ${names})
    if(IS_ABSOLUTE "${name}")
      list(APPEND resolved "${name}")
    else()
      find_library(WF_LIB_${name} NAMES ${name} HINTS ${dirs})
      if(WF_LIB_${name})
        list(APPEND resolved "${WF_LIB_${name}}")
      else()
        # Fall back to the bare name; a default-path library still links, and
        # this is no worse than before.
        list(APPEND resolved "${name}")
      endif()
    endif()
  endforeach()
  set(${out_var} "${resolved}" PARENT_SCOPE)
endfunction()

if(CARES_FOUND)
  wolfram_absolute_libs(CARES_LINK_LIBS "${CARES_LIBRARIES}"
                        "${CARES_LIBRARY_DIRS}")
  target_include_directories(wolfram PRIVATE ${CARES_INCLUDE_DIRS})
  target_link_libraries(wolfram PUBLIC ${CARES_LINK_LIBS})
  target_compile_definitions(wolfram PRIVATE HAVE_CARES)
  message(STATUS "c-ares found: ${CARES_VERSION} (${CARES_LINK_LIBS})")
endif()

# Optional gzip of server responses. Hosted builds only.
if(NOT WOLFRAM_BUILD_EMBEDDED)
  find_package(ZLIB)
  if(ZLIB_FOUND)
    target_link_libraries(wolfram PRIVATE ZLIB::ZLIB)
    target_compile_definitions(wolfram PRIVATE HAVE_ZLIB)
  endif()
endif()

if(ZSTD_FOUND)
  wolfram_absolute_libs(ZSTD_LINK_LIBS "${ZSTD_LIBRARIES}"
                        "${ZSTD_LIBRARY_DIRS}")
  target_include_directories(wolfram PRIVATE ${ZSTD_INCLUDE_DIRS})
  target_link_libraries(wolfram PRIVATE ${ZSTD_LINK_LIBS})
  target_compile_definitions(wolfram PRIVATE HAVE_LIBZSTD)
  message(STATUS "libzstd found: ${ZSTD_VERSION} (${ZSTD_LINK_LIBS})")
else()
  message(
    STATUS "libzstd not found — Jetstream compression remains unavailable")
endif()

if(NOT WOLFRAM_BUILD_WII)
  find_library(RESOLV_LIB NAMES resolv)
  if(NOT CARES_FOUND AND RESOLV_LIB)
    target_link_libraries(wolfram PUBLIC ${RESOLV_LIB})
    target_compile_definitions(wolfram PRIVATE HAVE_RESOLV)
    message(STATUS "resolv found: ${RESOLV_LIB}")
  elseif(NOT CARES_FOUND)
    message(
      STATUS
        "resolv not found — DNS TXT lookup will fall back to HTTPS well-known")
  endif()
endif()

# Optional libidn2 IDNA2008 / punycode handle resolution. Located here (after
# the wolfram target exists) so we can compile-define and privately link it.
if(WOLFRAM_BUILD_IDN)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(IDN2 libidn2)
  endif()
  if(NOT IDN2_FOUND)
    find_path(IDN2_INCLUDE_DIR NAMES idn2.h REQUIRED)
    find_library(IDN2_LIBRARY NAMES idn2 REQUIRED)
    find_library(UNISTRING_LIBRARY NAMES unistring)
    set(IDN2_INCLUDE_DIRS ${IDN2_INCLUDE_DIR})
    set(IDN2_LIBRARIES ${IDN2_LIBRARY})
    get_filename_component(IDN2_LIBRARY_DIRS "${IDN2_LIBRARY}" DIRECTORY)
    if(UNISTRING_LIBRARY)
      list(APPEND IDN2_LIBRARIES ${UNISTRING_LIBRARY})
    endif()
  endif()
  target_include_directories(wolfram PRIVATE ${IDN2_INCLUDE_DIRS})
  target_link_directories(wolfram PRIVATE ${IDN2_LIBRARY_DIRS})
  target_link_libraries(wolfram PRIVATE ${IDN2_LIBRARIES})
  target_compile_definitions(wolfram PRIVATE WOLFRAM_BUILD_IDN)
  message(
    STATUS
      "libidn2 found (${IDN2_LIBRARIES}) — building IDNA/punycode handle resolution"
  )
endif()

if(SECP256K1_FOUND AND NOT WOLFRAM_BUILD_WII)
  find_library(SECP256K1_LIB NAMES secp256k1 HINTS ${SECP256K1_LIBRARY_DIRS}
                                                   REQUIRED)
  target_include_directories(wolfram PRIVATE ${SECP256K1_INCLUDE_DIRS})
  target_link_libraries(wolfram PUBLIC ${SECP256K1_LIB})
  target_compile_definitions(wolfram PRIVATE HAVE_LIBSECP256K1)
  message(STATUS "libsecp256k1 found: ${SECP256K1_LIB}")
else()
  message(
    STATUS
      "libsecp256k1 not found — crypto stubs will return WF_ERR_INVALID_ARG")
endif()

option(WOLFRAM_BUILD_EXAMPLES "Build example programs" ON)

# Optional SQLite3-backed persistence module (wf_store). OFF by default so the
# default build keeps its small dependency set. When ON, the system SQLite3
# library is required (no network FetchContent is used).
option(WOLFRAM_BUILD_STORE
       "Build the optional SQLite3-backed persistence module" OFF)

# Optional at-rest encryption of persisted sessions. Requires
# WOLFRAM_BUILD_STORE and the system libsodium library. OFF by default. When ON,
# the session blob is encrypted with libsodium (crypto_secretbox_easy) using a
# key derived from a caller-supplied passphrase via libsodium's crypto_pwhash
# (Argon2id). No network FetchContent is used — libsodium must be installed on
# the system.
option(WOLFRAM_BUILD_STORE_CRYPTO
       "Encrypt persisted sessions at rest with libsodium" OFF)

# Optional mock PDS for offline HTTP integration tests. When ON, the system
# libmicrohttpd (GNU MHD) library is required (no network FetchContent). It
# builds test/mock_pds.c and the offline integration test that points the SDK's
# XRPC client at a real local HTTP server. OFF by default so the default test
# suite has no extra dependency.
option(
  WOLFRAM_BUILD_TEST_HTTPD
  "Build the optional libmicrohttpd-backed mock PDS and offline HTTP integration test"
  OFF)

# Optional XRPC server module (libmicrohttpd-based). When ON, the system
# libmicrohttpd library is required. Adds wf_xrpc_server_start/stop/free and
# route registration APIs to the wolfram library.
option(WOLFRAM_BUILD_SERVER
       "Build the XRPC server module (requires libmicrohttpd)" OFF)

# Optional libidn2-backed IDNA2008 / punycode handle resolution. When ON, the
# system libidn2 library (GNU, MIT) is required (no network FetchContent). It
# converts Unicode handles to ASCII punycode (xn--…) before the DNS/HTTPS lookup
# and decodes punycode responses back to Unicode for display. OFF by default so
# the default build stays dependency-free and passes handles through unchanged.
# Install via `brew install libidn2` / `apt install libidn2-dev`.
option(WOLFRAM_BUILD_IDN "Build with libidn2 IDNA/punycode handle resolution"
       OFF)
option(WOLFRAM_BUILD_CPP "Build the C++ RAII wrapper (wolfram-cpp)" OFF)

if(WOLFRAM_BUILD_STORE_CRYPTO)
  set(WOLFRAM_BUILD_STORE ON CACHE BOOL "" FORCE)
endif()

if(WOLFRAM_BUILD_STORE)
  find_package(SQLite3 QUIET)
  if(NOT SQLite3_FOUND)
    find_path(SQLITE3_INCLUDE_DIR NAMES sqlite3.h)
    find_library(SQLITE3_LIBRARY NAMES sqlite3)
    if(SQLITE3_INCLUDE_DIR AND SQLITE3_LIBRARY)
      set(SQLite3_FOUND TRUE)
      set(SQLite3_INCLUDE_DIRS ${SQLITE3_INCLUDE_DIR})
      set(SQLite3_LIBRARIES ${SQLITE3_LIBRARY})
    endif()
  endif()
  if(NOT SQLite3_FOUND)
    message(
      FATAL_ERROR
        "WOLFRAM_BUILD_STORE=ON but SQLite3 was not found on this system. "
        "Install it (e.g. `brew install sqlite3` / `apt install libsqlite3-dev`) "
        "or build with WOLFRAM_BUILD_STORE=OFF.")
  endif()

  target_sources(wolfram PRIVATE src/store/sqlite_store.c)
  target_include_directories(wolfram PRIVATE ${SQLite3_INCLUDE_DIRS})
  target_link_libraries(wolfram PRIVATE ${SQLite3_LIBRARIES})
  target_compile_definitions(wolfram PRIVATE WOLFRAM_BUILD_STORE)
  message(
    STATUS
      "SQLite3 found (${SQLite3_LIBRARIES}) — building optional wf_store persistence module"
  )

  if(WOLFRAM_BUILD_STORE_CRYPTO)
    find_package(sodium QUIET)
    if(NOT sodium_FOUND)
      find_path(SODIUM_INCLUDE_DIR NAMES sodium.h)
      find_library(SODIUM_LIBRARY NAMES sodium)
      if(SODIUM_INCLUDE_DIR AND SODIUM_LIBRARY)
        set(sodium_FOUND TRUE)
        set(sodium_INCLUDE_DIRS ${SODIUM_INCLUDE_DIR})
        set(sodium_LIBRARIES ${SODIUM_LIBRARY})
      endif()
    endif()
    if(NOT sodium_FOUND)
      message(
        FATAL_ERROR
          "WOLFRAM_BUILD_STORE_CRYPTO=ON but libsodium was not found on this "
          "system. Install it (e.g. `brew install libsodium` / `apt install "
          "libsodium-dev`) or build with WOLFRAM_BUILD_STORE_CRYPTO=OFF.")
    endif()

    target_include_directories(wolfram PRIVATE ${sodium_INCLUDE_DIRS})
    target_link_libraries(wolfram PRIVATE ${sodium_LIBRARIES})
    target_compile_definitions(wolfram PRIVATE WOLFRAM_BUILD_STORE_CRYPTO)
    message(
      STATUS
        "libsodium found (${sodium_LIBRARIES}) — encrypting persisted sessions at rest"
    )
  endif()
endif()

# wolfram command-line client — a thin end-to-end demonstration over the SDK.
# Always built (not gated on WOLFRAM_BUILD_EXAMPLES) so the CLI is part of the
# default build. The target is named wolfram_cli because the wolfram library
# already owns the `wolfram` target name; OUTPUT_NAME keeps the binary
# `wolfram`.
if(NOT WOLFRAM_BUILD_EMBEDDED)
  add_executable(wolfram_cli src/cli/main.c src/cli/cli_oauth.c src/cli/cli_auth.c src/cli/cli_post.c src/cli/cli_thread.c src/cli/cli_social.c src/cli/cli_search.c src/cli/cli_feed.c src/cli/cli_graph.c src/cli/cli_server.c src/cli/cli_identity.c src/cli/cli_sync.c src/cli/cli_prefs.c src/cli/cli_chat.c src/cli/cli_stream.c src/cli/cli_repo.c src/cli/cli_video.c src/cli/cli_admin.c src/cli/cli_ozone.c src/cli/cli_explore.c)
  target_link_libraries(wolfram_cli PRIVATE wolfram)
  target_include_directories(wolfram_cli PRIVATE ${cjson_SOURCE_DIR}
                                                 ${cjson_BINARY_DIR})
  set_target_properties(wolfram_cli PROPERTIES OUTPUT_NAME wolf)
endif()

if(WOLFRAM_BUILD_EXAMPLES)
  add_executable(describe_repo examples/describe_repo.c)
  target_link_libraries(describe_repo PRIVATE wolfram)
  target_include_directories(describe_repo PRIVATE ${cjson_SOURCE_DIR})
  add_executable(oauth_session examples/oauth_session.c)
  target_include_directories(oauth_session PRIVATE ${cjson_SOURCE_DIR})
  target_link_libraries(oauth_session PRIVATE wolfram)
  add_executable(create_post examples/create_post.c)
  target_link_libraries(create_post PRIVATE wolfram)
  target_include_directories(create_post PRIVATE ${cjson_SOURCE_DIR})
  add_executable(post_image examples/post_image.c)
  target_link_libraries(post_image PRIVATE wolfram)
  target_include_directories(post_image PRIVATE ${cjson_SOURCE_DIR})
  target_link_libraries(create_post PRIVATE wolfram)
  target_include_directories(create_post PRIVATE ${cjson_SOURCE_DIR})
  add_executable(sync_head examples/sync_head.c)
  target_link_libraries(sync_head PRIVATE wolfram)
  target_include_directories(sync_head PRIVATE ${cjson_SOURCE_DIR})
  add_executable(upload_image examples/upload_image.c)
  target_link_libraries(upload_image PRIVATE wolfram)
  target_include_directories(upload_image PRIVATE ${cjson_SOURCE_DIR})
  add_executable(describe_server examples/describe_server.c)
  target_link_libraries(describe_server PRIVATE wolfram)
  target_include_directories(describe_server PRIVATE ${cjson_SOURCE_DIR})

  add_executable(reply_post examples/reply_post.c)
  target_link_libraries(reply_post PRIVATE wolfram)
  target_include_directories(reply_post PRIVATE ${cjson_SOURCE_DIR})
  target_include_directories(reply_post PRIVATE ${cjson_SOURCE_DIR})

  add_executable(agent_feed_search examples/agent_feed_search.c)
  target_link_libraries(agent_feed_search PRIVATE wolfram)
  target_include_directories(agent_feed_search PRIVATE ${cjson_SOURCE_DIR})
  target_include_directories(agent_feed_search PRIVATE ${cjson_SOURCE_DIR})

  add_executable(bsky_agent_demo examples/bsky_agent_demo.c)
  target_link_libraries(bsky_agent_demo PRIVATE wolfram)
  target_include_directories(bsky_agent_demo PRIVATE ${cjson_SOURCE_DIR})

  add_executable(agent_graph examples/agent_graph.c)
  target_link_libraries(agent_graph PRIVATE wolfram)
  target_include_directories(agent_graph PRIVATE ${cjson_SOURCE_DIR})
  target_include_directories(agent_graph PRIVATE ${cjson_SOURCE_DIR})

  add_executable(lex_client examples/lex_client.c)
  target_link_libraries(lex_client PRIVATE wolfram)
  target_include_directories(lex_client PRIVATE ${cjson_SOURCE_DIR})

  add_executable(lex_client_full examples/lex_client_full.c)
  target_link_libraries(lex_client_full PRIVATE wolfram)
  target_include_directories(lex_client_full PRIVATE ${cjson_SOURCE_DIR})
  add_executable(thread examples/thread.c)
  target_link_libraries(thread PRIVATE wolfram)
  target_include_directories(thread PRIVATE ${cjson_SOURCE_DIR})
  target_include_directories(thread PRIVATE ${cjson_SOURCE_DIR})

  add_executable(preferences_and_push examples/preferences_and_push.c)
  target_link_libraries(preferences_and_push PRIVATE wolfram)
  target_include_directories(preferences_and_push PRIVATE ${cjson_SOURCE_DIR})

  add_executable(labeler_service examples/labeler_service.c)
  target_link_libraries(labeler_service PRIVATE wolfram)
  target_include_directories(labeler_service PRIVATE ${cjson_SOURCE_DIR})

  add_executable(timeline_thread_typed examples/timeline_thread_typed.c)
  target_link_libraries(timeline_thread_typed PRIVATE wolfram)
  target_include_directories(timeline_thread_typed PRIVATE ${cjson_SOURCE_DIR})

  add_executable(moderation_demo examples/moderation_demo.c)
  target_link_libraries(moderation_demo PRIVATE wolfram)
  target_include_directories(moderation_demo PRIVATE ${cjson_SOURCE_DIR})

  add_executable(agent_moderate examples/agent_moderate.c)
  target_link_libraries(agent_moderate PRIVATE wolfram)
  target_include_directories(agent_moderate PRIVATE ${cjson_SOURCE_DIR})

  add_executable(timeline_paged examples/timeline_paged.c)
  target_link_libraries(timeline_paged PRIVATE wolfram)
  target_include_directories(timeline_paged PRIVATE ${cjson_SOURCE_DIR})

  add_executable(feed_generator examples/feed_generator.c)
  target_link_libraries(feed_generator PRIVATE wolfram)
  target_include_directories(feed_generator PRIVATE ${cjson_SOURCE_DIR})

  add_executable(post_image_embed examples/post_image_embed.c)
  target_link_libraries(post_image_embed PRIVATE wolfram)
  target_include_directories(post_image_embed PRIVATE ${cjson_SOURCE_DIR})

  add_executable(timeline_moderation examples/timeline_moderation.c)
  target_link_libraries(timeline_moderation PRIVATE wolfram)
  target_include_directories(timeline_moderation PRIVATE ${cjson_SOURCE_DIR})

  add_executable(ozone_moderation examples/ozone_moderation.c)
  target_link_libraries(ozone_moderation PRIVATE wolfram)
  target_include_directories(ozone_moderation PRIVATE ${cjson_SOURCE_DIR})
  target_link_libraries(timeline_moderation PRIVATE wolfram)
  target_include_directories(timeline_moderation PRIVATE ${cjson_SOURCE_DIR})

  add_executable(get_record examples/get_record.c)
  target_link_libraries(get_record PRIVATE wolfram)
  target_include_directories(get_record PRIVATE ${cjson_SOURCE_DIR})
  add_executable(subscribe_labels examples/subscribe_labels.c)
  target_link_libraries(subscribe_labels PRIVATE wolfram)
  target_include_directories(subscribe_labels PRIVATE ${cjson_SOURCE_DIR})
  add_executable(create_account examples/create_account.c)
  target_link_libraries(create_account PRIVATE wolfram)
  target_include_directories(create_account PRIVATE ${cjson_SOURCE_DIR})
  add_executable(create_app_password examples/create_app_password.c)
  target_link_libraries(create_app_password PRIVATE wolfram)
  target_include_directories(create_app_password PRIVATE ${cjson_SOURCE_DIR})

  add_executable(get_thread examples/get_thread.c)
  target_link_libraries(get_thread PRIVATE wolfram)
  target_include_directories(get_thread PRIVATE ${cjson_SOURCE_DIR})
  add_executable(list_notifications examples/list_notifications.c)
  target_link_libraries(list_notifications PRIVATE wolfram)
  target_include_directories(list_notifications PRIVATE ${cjson_SOURCE_DIR})
  add_executable(list_convos examples/list_convos.c)
  target_link_libraries(list_convos PRIVATE wolfram)
  target_include_directories(list_convos PRIVATE ${cjson_SOURCE_DIR})

  add_executable(validate_record examples/validate_record.c)
  target_link_libraries(validate_record PRIVATE wolfram)
  target_include_directories(validate_record PRIVATE ${cjson_SOURCE_DIR})

  add_executable(example_label_query examples/label_query.c)
  target_link_libraries(example_label_query PRIVATE wolfram)
  target_include_directories(example_label_query PRIVATE ${cjson_SOURCE_DIR})

  add_executable(example_identity_rotate examples/identity_rotate.c)
  target_link_libraries(example_identity_rotate PRIVATE wolfram)
  target_include_directories(example_identity_rotate
                             PRIVATE ${cjson_SOURCE_DIR})

  add_executable(example_notification_v2 examples/notification_v2.c)
  target_link_libraries(example_notification_v2 PRIVATE wolfram)
  target_include_directories(example_notification_v2
                             PRIVATE ${cjson_SOURCE_DIR})

  add_executable(example_admin_search examples/admin_search.c)
  target_link_libraries(example_admin_search PRIVATE wolfram)
  target_include_directories(example_admin_search PRIVATE ${cjson_SOURCE_DIR})

  add_executable(mint_did test/mint_did.c)
  target_link_libraries(mint_did PRIVATE wolfram)
  target_include_directories(mint_did PRIVATE test ${cjson_SOURCE_DIR})
endif()

if(WOLFRAM_BUILD_TESTS)
  enable_testing()

  add_executable(test_lexgen test/test_lexgen.cpp)
  set_target_properties(test_lexgen PROPERTIES CXX_STANDARD 23)
  target_link_libraries(test_lexgen PRIVATE cjson OpenSSL::Crypto)
  target_include_directories(
    test_lexgen PRIVATE ${cjson_SOURCE_DIR} ${cjson_BINARY_DIR}
                        ${OPENSSL_INCLUDE_DIR})
  target_compile_definitions(
    test_lexgen
    PRIVATE WF_TEST_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
            WF_TEST_GENERATOR="$<TARGET_FILE:wf_lexgen_tool>"
            WF_TEST_CJSON_INCLUDE="${cjson_SOURCE_DIR}"
            WF_TEST_CJSON_LIB="${cjson_BINARY_DIR}"
            WF_TEST_OPENSSL_INCLUDE="${OPENSSL_INCLUDE_DIR}"
            WF_TEST_OPENSSL_CRYPTO="${OPENSSL_CRYPTO_LIBRARY}")
  add_test(NAME lexgen COMMAND test_lexgen)

  add_executable(test_xrpc test/test_xrpc.c)
  target_link_libraries(test_xrpc PRIVATE wolfram)
  target_include_directories(test_xrpc PRIVATE test)
  add_test(NAME xrpc COMMAND test_xrpc)

  add_executable(test_rate_limit test/test_rate_limit.c)
  target_link_libraries(test_rate_limit PRIVATE wolfram)
  target_include_directories(test_rate_limit PRIVATE test)
  add_test(NAME rate_limit COMMAND test_rate_limit)

  if(NOT WIN32 AND NOT WOLFRAM_BUILD_EMBEDDED)
    # Loopback HTTP server + POSIX sockets: the fetch policy and shared-client
    # tests run the real libcurl path without touching the network.
    add_executable(test_xrpc_fetch_policy test/test_xrpc_fetch_policy.c)
    target_link_libraries(test_xrpc_fetch_policy PRIVATE wolfram Threads::Threads)
    target_include_directories(test_xrpc_fetch_policy PRIVATE test)
    add_test(NAME xrpc_fetch_policy COMMAND test_xrpc_fetch_policy)

    add_executable(test_response_headers test/test_response_headers.c)
    target_link_libraries(test_response_headers PRIVATE wolfram Threads::Threads)
    target_include_directories(test_response_headers
                               PRIVATE test ${cjson_SOURCE_DIR})
    target_compile_definitions(
      test_response_headers
      PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
    add_test(NAME response_headers COMMAND test_response_headers)
  endif()

  if(NOT WOLFRAM_BUILD_EMBEDDED)
    add_executable(test_xrpc_wii_host test/test_xrpc_wii_host.c
                                      src/transport/xrpc_wii.c
                                      src/response_headers.c)
    target_include_directories(test_xrpc_wii_host PRIVATE include src
                                                          ${cjson_SOURCE_DIR})
    target_link_libraries(test_xrpc_wii_host PRIVATE cjson)
    target_compile_definitions(
      test_xrpc_wii_host
      PRIVATE WOLFRAM_VERSION_MAJOR=${WOLFRAM_VERSION_MAJOR}
              WOLFRAM_VERSION_MINOR=${WOLFRAM_VERSION_MINOR}
              WOLFRAM_VERSION_PATCH=${WOLFRAM_VERSION_PATCH}
              WOLFRAM_VERSION_STRING="${PROJECT_VERSION}")
    add_test(NAME xrpc_wii_host COMMAND test_xrpc_wii_host)
  endif()

  # Real loopback servers: hosted builds with OpenSSL only.
  if(NOT WOLFRAM_BUILD_EMBEDDED)
    add_executable(test_identity_lookup test/test_identity_lookup.c)
    target_link_libraries(test_identity_lookup PRIVATE wolfram OpenSSL::SSL
                                                       OpenSSL::Crypto
                                                       Threads::Threads)
    target_include_directories(test_identity_lookup
                               PRIVATE test src ${cjson_SOURCE_DIR})
    add_test(NAME identity_lookup COMMAND test_identity_lookup)

    add_executable(test_blob_download test/test_blob_download.c)
    target_link_libraries(test_blob_download PRIVATE wolfram OpenSSL::SSL
                                                     OpenSSL::Crypto
                                                     Threads::Threads)
    target_include_directories(test_blob_download PRIVATE test src)
    add_test(NAME blob_download COMMAND test_blob_download)
  endif()

  add_executable(test_identity test/test_identity.c)
  target_link_libraries(test_identity PRIVATE wolfram)
  target_include_directories(test_identity PRIVATE test)
  target_compile_definitions(
    test_identity
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME identity COMMAND test_identity)

  add_executable(test_repo test/test_repo.c)
  target_link_libraries(test_repo PRIVATE wolfram)
  target_include_directories(test_repo PRIVATE test)
  add_test(NAME repo COMMAND test_repo)

  add_executable(test_cbor_extra test/test_cbor_extra.c)
  target_link_libraries(test_cbor_extra PRIVATE wolfram)
  target_include_directories(test_cbor_extra PRIVATE test)
  add_test(NAME cbor_extra COMMAND test_cbor_extra)

  add_executable(test_drisl test/test_drisl.c)
  target_link_libraries(test_drisl PRIVATE wolfram)
  target_include_directories(test_drisl PRIVATE test)
  add_test(NAME drisl COMMAND test_drisl)

  add_executable(test_record test/test_record.c)
  target_link_libraries(test_record PRIVATE wolfram)
  target_include_directories(test_record PRIVATE test)
  add_test(NAME record COMMAND test_record)

  add_executable(test_crypto test/test_crypto.c)
  target_link_libraries(test_crypto PRIVATE wolfram)
  target_include_directories(test_crypto PRIVATE test)
  if(SECP256K1_FOUND)
    target_compile_definitions(test_crypto PRIVATE HAVE_LIBSECP256K1)
  endif()
  add_test(NAME crypto COMMAND test_crypto)

  add_executable(test_key_multibase test/test_key_multibase.c)
  target_link_libraries(test_key_multibase PRIVATE wolfram)
  target_include_directories(test_key_multibase PRIVATE test)
  if(SECP256K1_FOUND)
    target_compile_definitions(test_key_multibase PRIVATE HAVE_LIBSECP256K1)
  endif()
  add_test(NAME key_multibase COMMAND test_key_multibase)

  add_executable(test_crypto_interop test/test_crypto_interop.c)
  target_link_libraries(test_crypto_interop PRIVATE wolfram)
  target_include_directories(test_crypto_interop PRIVATE test
                                                         ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_crypto_interop
    PRIVATE
      WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures/crypto")
  if(SECP256K1_FOUND)
    target_compile_definitions(test_crypto_interop PRIVATE HAVE_LIBSECP256K1)
  endif()
  add_test(NAME crypto_interop COMMAND test_crypto_interop)

  add_executable(test_car_interop test/test_car_interop.c)
  target_link_libraries(test_car_interop PRIVATE wolfram)
  target_include_directories(test_car_interop PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_car_interop
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME car_interop COMMAND test_car_interop)

  add_executable(test_car_malformed test/test_car_malformed.c)
  target_link_libraries(test_car_malformed PRIVATE wolfram)
  target_include_directories(test_car_malformed PRIVATE test)
  add_test(NAME car_malformed COMMAND test_car_malformed)

  add_executable(test_block_pager test/test_block_pager.c)
  target_link_libraries(test_block_pager PRIVATE wolfram)
  target_include_directories(test_block_pager PRIVATE test)
  add_test(NAME block_pager COMMAND test_block_pager)

  add_executable(test_dagcbor_interop test/test_dagcbor_interop.c)
  target_link_libraries(test_dagcbor_interop PRIVATE wolfram)
  target_include_directories(test_dagcbor_interop PRIVATE test
                                                          ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_dagcbor_interop
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME dagcbor_interop COMMAND test_dagcbor_interop)

  add_executable(test_mst_interop test/test_mst_interop.c)
  target_link_libraries(test_mst_interop PRIVATE wolfram)
  target_include_directories(test_mst_interop PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_mst_interop
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME mst_interop COMMAND test_mst_interop)

  add_executable(test_mst_depth test/test_mst_depth.c)
  target_link_libraries(test_mst_depth PRIVATE wolfram)
  target_include_directories(test_mst_depth PRIVATE test)
  add_test(NAME mst_depth COMMAND test_mst_depth)

  add_executable(test_session test/test_session.c)
  target_link_libraries(test_session PRIVATE wolfram)
  target_include_directories(test_session PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME session COMMAND test_session)

  add_executable(test_sync test/test_sync.c)
  target_link_libraries(test_sync PRIVATE wolfram)
  target_include_directories(test_sync PRIVATE test)
  add_test(NAME sync COMMAND test_sync)

  add_executable(test_jetstream test/test_jetstream.c)
  target_link_libraries(test_jetstream PRIVATE wolfram)
  target_include_directories(test_jetstream PRIVATE test ${cjson_SOURCE_DIR}
                                                    ${cjson_BINARY_DIR})
  if(ZSTD_FOUND)
    target_include_directories(test_jetstream PRIVATE ${ZSTD_INCLUDE_DIRS})
    target_link_directories(test_jetstream PRIVATE ${ZSTD_LIBRARY_DIRS})
    target_link_libraries(test_jetstream PRIVATE ${ZSTD_LIBRARIES})
    target_compile_definitions(test_jetstream PRIVATE HAVE_LIBZSTD)
  endif()
  add_test(NAME jetstream COMMAND test_jetstream)

  add_executable(test_jetstream_replay test/test_jetstream_replay.c)
  target_link_libraries(test_jetstream_replay PRIVATE wolfram)
  target_include_directories(
    test_jetstream_replay PRIVATE test ${cjson_SOURCE_DIR} ${cjson_BINARY_DIR})
  add_test(NAME jetstream_replay COMMAND test_jetstream_replay)

  add_executable(test_jetstream_typed test/test_jetstream_typed.c)
  target_link_libraries(test_jetstream_typed PRIVATE wolfram)
  target_include_directories(
    test_jetstream_typed PRIVATE test ${cjson_SOURCE_DIR} ${cjson_BINARY_DIR})
  add_test(NAME jetstream_typed COMMAND test_jetstream_typed)

  add_executable(test_label_query test/test_label_query.c)
  target_link_libraries(test_label_query PRIVATE wolfram)
  target_include_directories(test_label_query PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME label_query COMMAND test_label_query)

  add_executable(test_label_subscribe_typed test/test_label_subscribe_typed.c)
  target_link_libraries(test_label_subscribe_typed PRIVATE wolfram)
  target_include_directories(test_label_subscribe_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME label_subscribe_typed COMMAND test_label_subscribe_typed)

  add_executable(test_label_subscribe test/test_label_subscribe.c)
  target_link_libraries(test_label_subscribe PRIVATE wolfram)
  target_include_directories(test_label_subscribe PRIVATE test)
  add_test(NAME label_subscribe COMMAND test_label_subscribe)

  add_executable(test_label_frame test/test_label_frame.c)
  target_link_libraries(test_label_frame PRIVATE wolfram)
  target_include_directories(test_label_frame PRIVATE test)
  add_test(NAME label_frame COMMAND test_label_frame)

  add_executable(test_label_verify test/test_label_verify.c)
  target_link_libraries(test_label_verify PRIVATE wolfram)
  target_include_directories(test_label_verify PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME label_verify COMMAND test_label_verify)

  add_executable(test_oauth test/test_oauth.c)
  target_link_libraries(test_oauth PRIVATE wolfram)
  target_include_directories(test_oauth PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME oauth COMMAND test_oauth)

  add_executable(test_oauth_refresh test/test_oauth_refresh.c)
  target_link_libraries(test_oauth_refresh PRIVATE wolfram)
  target_include_directories(test_oauth_refresh PRIVATE test
                                                        ${cjson_SOURCE_DIR})
  add_test(NAME oauth_refresh COMMAND test_oauth_refresh)

  if(WOLFRAM_BUILD_OAUTH_NODE)
    add_executable(test_oauth_node test/test_oauth_node.c)
    target_link_libraries(test_oauth_node PRIVATE wolfram Threads::Threads)
    target_include_directories(test_oauth_node PRIVATE test src/node
                                                       ${cjson_SOURCE_DIR})
    add_test(NAME oauth_node COMMAND test_oauth_node)
  endif()

  # The console OAuth key backend, checked against OpenSSL on the host. It needs
  # the host's mbedTLS 2 or 3 and is left out when there is none.
  find_path(WOLFRAM_HOST_MBEDTLS_INCLUDE mbedtls/ecdsa.h)
  find_library(WOLFRAM_HOST_MBEDCRYPTO mbedcrypto)
  if(WOLFRAM_HOST_MBEDTLS_INCLUDE AND WOLFRAM_HOST_MBEDCRYPTO)
    add_executable(test_oauth_keys_mbedtls test/test_oauth_keys_mbedtls.c
                                           src/session/oauth/keys_mbedtls.c)
    target_include_directories(
      test_oauth_keys_mbedtls
      PRIVATE test include src ${WOLFRAM_HOST_MBEDTLS_INCLUDE})
    target_link_libraries(
      test_oauth_keys_mbedtls PRIVATE ${WOLFRAM_HOST_MBEDCRYPTO}
                                      OpenSSL::Crypto)
    add_test(NAME oauth_keys_mbedtls COMMAND test_oauth_keys_mbedtls)

    # The Wii U DRBG under concurrent draws, compiled against host mbedTLS.
    add_executable(test_wiiu_random_mt test/test_wiiu_random_mt.c
                                       src/crypto/wiiu_random.c)
    target_include_directories(
      test_wiiu_random_mt
      PRIVATE test include src ${cjson_SOURCE_DIR}
              ${WOLFRAM_HOST_MBEDTLS_INCLUDE})
    target_link_libraries(test_wiiu_random_mt PRIVATE wolfram
                                                      ${WOLFRAM_HOST_MBEDCRYPTO})
    add_test(NAME wiiu_random_mt COMMAND test_wiiu_random_mt)

    # The Wii's trust store, compiled against host mbedTLS with a stubbed
    # libogc network layer.
    find_library(WOLFRAM_HOST_MBEDTLS mbedtls)
    find_library(WOLFRAM_HOST_MBEDX509 mbedx509)
    if(WOLFRAM_HOST_MBEDTLS AND WOLFRAM_HOST_MBEDX509)
      add_executable(test_wii_tls_ca test/test_wii_tls_ca.c
                                     src/transport/wii_tls.c)
      target_include_directories(
        test_wii_tls_ca
        PRIVATE test/stubs/wii test include src src/transport
                ${WOLFRAM_HOST_MBEDTLS_INCLUDE})
      set_source_files_properties(
        src/transport/wii_tls.c
        PROPERTIES COMPILE_DEFINITIONS
                   "mbedtls_x509_crt_parse=wf_test_crt_parse;mbedtls_ssl_conf_ca_chain=wf_test_conf_ca_chain")
      target_link_libraries(
        test_wii_tls_ca
        PRIVATE ${WOLFRAM_HOST_MBEDTLS} ${WOLFRAM_HOST_MBEDX509}
                ${WOLFRAM_HOST_MBEDCRYPTO} Threads::Threads)
      add_test(NAME wii_tls_ca COMMAND test_wii_tls_ca)
    endif()
  else()
    message(STATUS "Host mbedTLS not found; skipping test_oauth_keys_mbedtls")
    message(STATUS "Host mbedTLS not found; skipping test_wiiu_random_mt")
  endif()

  add_executable(test_oauth_signin test/test_oauth_signin.c)
  target_link_libraries(test_oauth_signin PRIVATE wolfram)
  target_include_directories(test_oauth_signin PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME oauth_signin COMMAND test_oauth_signin)

  add_executable(test_oauth_verify test/test_oauth_verify.c)
  target_link_libraries(test_oauth_verify PRIVATE wolfram)
  target_include_directories(test_oauth_verify PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME oauth_verify COMMAND test_oauth_verify)

  add_executable(test_oauth_scope test/test_oauth_scope.c)
  target_link_libraries(test_oauth_scope PRIVATE wolfram)
  target_include_directories(test_oauth_scope PRIVATE test)
  add_test(NAME oauth_scope COMMAND test_oauth_scope)

  add_executable(test_syntax test/test_syntax.c)
  target_link_libraries(test_syntax PRIVATE wolfram)
  target_include_directories(test_syntax PRIVATE test)
  add_test(NAME syntax COMMAND test_syntax)

  add_executable(test_syntax_extra test/test_syntax_extra.c)
  target_link_libraries(test_syntax_extra PRIVATE wolfram)
  target_include_directories(test_syntax_extra PRIVATE test)
  add_test(NAME syntax_extra COMMAND test_syntax_extra)

  add_executable(test_tid test/test_tid.c)
  target_link_libraries(test_tid PRIVATE wolfram)
  target_include_directories(test_tid PRIVATE test)
  add_test(NAME tid COMMAND test_tid)

  add_executable(test_syntax_interop test/test_syntax_interop.c)
  target_link_libraries(test_syntax_interop PRIVATE wolfram)
  target_include_directories(test_syntax_interop PRIVATE test)
  target_compile_definitions(
    test_syntax_interop
    PRIVATE
      SYNTAX_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures/syntax")
  add_test(NAME syntax_interop COMMAND test_syntax_interop)

  add_executable(test_richtext test/test_richtext.c)
  target_link_libraries(test_richtext PRIVATE wolfram)
  target_include_directories(test_richtext PRIVATE test)
  add_test(NAME richtext COMMAND test_richtext)

  add_executable(test_richtext_extra test/test_richtext_extra.c)
  target_link_libraries(test_richtext_extra PRIVATE wolfram)
  target_include_directories(test_richtext_extra PRIVATE test)
  add_test(NAME richtext_extra COMMAND test_richtext_extra)

  add_executable(test_grapheme_clusters test/test_grapheme_clusters.c)
  target_link_libraries(test_grapheme_clusters PRIVATE wolfram)
  target_include_directories(test_grapheme_clusters PRIVATE test)
  add_test(NAME grapheme_clusters COMMAND test_grapheme_clusters)

  add_executable(test_sync_verify test/test_sync_verify.c)
  target_link_libraries(test_sync_verify PRIVATE wolfram)
  target_include_directories(test_sync_verify PRIVATE test)
  add_test(NAME sync_verify COMMAND test_sync_verify)

  add_executable(test_verify_record test/test_verify_record.c)
  target_link_libraries(test_verify_record PRIVATE wolfram)
  target_include_directories(test_verify_record PRIVATE test)
  target_include_directories(test_verify_record PRIVATE ${cjson_SOURCE_DIR})
  add_test(NAME verify_record COMMAND test_verify_record)

  add_executable(test_verify_resolver test/test_verify_resolver.c)
  target_link_libraries(test_verify_resolver PRIVATE wolfram)
  target_include_directories(test_verify_resolver PRIVATE test)
  target_include_directories(test_verify_resolver PRIVATE ${cjson_SOURCE_DIR})
  add_test(NAME verify_resolver COMMAND test_verify_resolver)

  add_executable(test_sync_subscribe test/test_sync_subscribe.c)
  target_link_libraries(test_sync_subscribe PRIVATE wolfram)
  target_include_directories(test_sync_subscribe PRIVATE test)
  add_test(NAME sync_subscribe COMMAND test_sync_subscribe)
  set_tests_properties(sync_subscribe PROPERTIES TIMEOUT 30)

  add_executable(test_sync_publish test/test_sync_publish.c)
  target_link_libraries(test_sync_publish PRIVATE wolfram libcbor::libcbor)
  target_include_directories(
    test_sync_publish
    PRIVATE test
            $<TARGET_PROPERTY:libcbor::libcbor,INTERFACE_INCLUDE_DIRECTORIES>)
  add_test(NAME sync_publish COMMAND test_sync_publish)

  add_executable(test_blob test/test_blob.c)
  target_link_libraries(test_blob PRIVATE wolfram)
  target_include_directories(test_blob PRIVATE test)
  add_test(NAME blob COMMAND test_blob)

  add_executable(test_agent_sync test/test_agent_sync.c)
  target_link_libraries(test_agent_sync PRIVATE wolfram)
  target_include_directories(test_agent_sync PRIVATE ${cjson_SOURCE_DIR})
  add_executable(test_agent_restore test/test_agent_restore.c)
  target_link_libraries(test_agent_restore PRIVATE wolfram)
  target_include_directories(test_agent_restore PRIVATE ${cjson_SOURCE_DIR})
  add_test(NAME test_agent_restore COMMAND test_agent_restore)
  target_include_directories(test_agent_sync PRIVATE test)
  add_test(NAME agent_sync COMMAND test_agent_sync)

  add_executable(test_moderation_global_defs test/test_moderation_global_defs.c)
  target_link_libraries(test_moderation_global_defs PRIVATE wolfram)
  target_include_directories(test_moderation_global_defs PRIVATE ${cjson_SOURCE_DIR})
  add_test(NAME moderation_global_defs COMMAND test_moderation_global_defs)

  add_executable(test_graph_lists test/test_graph_lists.c)
  target_link_libraries(test_graph_lists PRIVATE wolfram)
  target_include_directories(test_graph_lists PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME graph_lists COMMAND test_graph_lists)

  add_executable(test_agent_repo test/test_agent_repo.c)
  target_link_libraries(test_agent_repo PRIVATE wolfram)
  target_include_directories(test_agent_repo PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME agent_repo COMMAND test_agent_repo)

  add_executable(test_server test/test_server.c)
  target_link_libraries(test_server PRIVATE wolfram)
  target_include_directories(test_server PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME server COMMAND test_server)

  add_executable(test_plc test/test_plc.c)
  target_link_libraries(test_plc PRIVATE wolfram)
  target_include_directories(test_plc PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME plc COMMAND test_plc)

  add_executable(test_plc_recovery test/test_plc_recovery.c)
  target_link_libraries(test_plc_recovery PRIVATE wolfram)
  target_include_directories(test_plc_recovery PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_plc_recovery
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
  if(SECP256K1_FOUND)
    target_compile_definitions(test_plc_recovery PRIVATE HAVE_LIBSECP256K1)
  endif()
  add_test(NAME plc_recovery COMMAND test_plc_recovery)

  add_executable(test_identity_mgmt test/test_identity_mgmt.c)
  target_link_libraries(test_identity_mgmt PRIVATE wolfram)
  target_include_directories(test_identity_mgmt PRIVATE test
                                                        ${cjson_SOURCE_DIR})
  add_test(NAME identity_mgmt COMMAND test_identity_mgmt)

  add_executable(test_diff test/test_diff.c)
  target_link_libraries(test_diff PRIVATE wolfram)
  target_include_directories(test_diff PRIVATE test)
  add_test(NAME diff COMMAND test_diff)

  add_executable(test_validate test/test_validate.c)
  target_link_libraries(test_validate PRIVATE wolfram)
  target_include_directories(test_validate PRIVATE test)
  add_test(NAME validate COMMAND test_validate)

  add_executable(test_validate_grapheme test/test_validate_grapheme.c)
  target_link_libraries(test_validate_grapheme PRIVATE wolfram)
  target_include_directories(test_validate_grapheme PRIVATE test)
  add_test(NAME validate_grapheme COMMAND test_validate_grapheme)

  if(WOLFRAM_BUILD_IDN)
    add_executable(test_idn test/test_idn.c)
    target_link_libraries(test_idn PRIVATE wolfram ${IDN2_LIBRARIES})
    target_link_directories(test_idn PRIVATE ${IDN2_LIBRARY_DIRS})
    target_include_directories(test_idn PRIVATE test ${IDN2_INCLUDE_DIRS})
    target_compile_definitions(test_idn PRIVATE WOLFRAM_BUILD_IDN)
    add_test(NAME idn COMMAND test_idn)
  endif()

  add_executable(test_lexicon_resolve test/test_lexicon_resolve.c)
  target_link_libraries(test_lexicon_resolve PRIVATE wolfram)
  target_include_directories(test_lexicon_resolve PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_lexicon_resolve
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors"
            WF_ATPROTO_LEXICONS="${CMAKE_CURRENT_SOURCE_DIR}/lexicons")
  add_test(NAME lexicon_resolve COMMAND test_lexicon_resolve)

  add_executable(test_validate_corpus test/test_validate_corpus.c)
  target_link_libraries(test_validate_corpus PRIVATE wolfram)
  target_include_directories(test_validate_corpus PRIVATE test)
  # Default to the lexicon snapshot checked in at lexicons/, so the corpus is
  # actually validated everywhere rather than only on a machine that happens to
  # have an upstream atproto checkout at one absolute path — which is what was
  # hardcoded here, so this test SKIPped on CI and for every contributor.
  # WF_ATPROTO_LEXICONS in the environment still overrides, for checking against
  # a newer upstream tree.
  target_compile_definitions(
    test_validate_corpus
    PRIVATE WF_ATPROTO_LEXICONS="${CMAKE_CURRENT_SOURCE_DIR}/lexicons")
  add_test(NAME validate_corpus COMMAND test_validate_corpus)

  add_executable(test_embed test/test_embed.c)
  target_link_libraries(test_embed PRIVATE wolfram)
  target_include_directories(test_embed PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME embed COMMAND test_embed)

  add_executable(test_embed_typed test/test_embed_typed.c)
  target_link_libraries(test_embed_typed PRIVATE wolfram)
  target_include_directories(test_embed_typed PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME embed_typed COMMAND test_embed_typed)

  add_executable(test_video_playlist test/test_video_playlist.c)
  target_link_libraries(test_video_playlist PRIVATE wolfram)
  target_include_directories(test_video_playlist PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME video_playlist COMMAND test_video_playlist)

  add_executable(test_image_aspect test/test_image_aspect.c)
  target_link_libraries(test_image_aspect PRIVATE wolfram)
  target_include_directories(test_image_aspect PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME image_aspect COMMAND test_image_aspect)

  add_executable(test_image_decode test/test_image_decode.c)
  target_link_libraries(test_image_decode PRIVATE wolfram)
  target_include_directories(test_image_decode PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME image_decode COMMAND test_image_decode)

  add_executable(test_agent_preferences test/test_agent_preferences.c)
  target_link_libraries(test_agent_preferences PRIVATE wolfram)
  target_include_directories(test_agent_preferences PRIVATE test
                                                            ${cjson_SOURCE_DIR})
  add_test(NAME agent_preferences COMMAND test_agent_preferences)

  add_executable(test_agent_notifications test/test_agent_notifications.c)
  target_link_libraries(test_agent_notifications PRIVATE wolfram)
  target_include_directories(test_agent_notifications
                             PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_agent_notifications
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME agent_notifications COMMAND test_agent_notifications)

  add_executable(test_feed_typed test/test_feed_typed.c)
  target_link_libraries(test_feed_typed PRIVATE wolfram)
  target_include_directories(test_feed_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_feed_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME feed_typed COMMAND test_feed_typed)

  add_executable(test_space_uri test/test_space_uri.c)
  target_link_libraries(test_space_uri PRIVATE wolfram)
  target_include_directories(test_space_uri PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_space_uri
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
  add_test(NAME space_uri COMMAND test_space_uri)

  if(WOLFRAM_BUILD_SPACES)
    foreach(wf_space_test lthash kem httpsig token)
      add_executable(test_space_${wf_space_test}
                     test/test_space_${wf_space_test}.c)
      target_link_libraries(test_space_${wf_space_test} PRIVATE wolfram)
      target_include_directories(test_space_${wf_space_test}
                                 PRIVATE test ${cjson_SOURCE_DIR})
      target_compile_definitions(
        test_space_${wf_space_test}
        PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
      if(SECP256K1_FOUND)
        target_compile_definitions(test_space_${wf_space_test}
                                   PRIVATE HAVE_LIBSECP256K1)
      endif()
      add_test(NAME space_${wf_space_test}
               COMMAND test_space_${wf_space_test})
    endforeach()
  endif()

  add_executable(test_oauth_pairing test/test_oauth_pairing.c)
  target_link_libraries(test_oauth_pairing PRIVATE wolfram)
  target_include_directories(test_oauth_pairing PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_oauth_pairing
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
  add_test(NAME oauth_pairing COMMAND test_oauth_pairing)
  if(WOLFRAM_BUILD_OAUTH_CLIENT)
    add_executable(test_oauth_relay test/test_oauth_relay.c)
    target_link_libraries(test_oauth_relay PRIVATE wolfram)
    target_include_directories(test_oauth_relay PRIVATE test ${cjson_SOURCE_DIR})
    target_compile_definitions(
      test_oauth_relay
      PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
    add_test(NAME oauth_relay COMMAND test_oauth_relay)
  endif()
  add_executable(test_update test/test_update.c)
  target_link_libraries(test_update PRIVATE wolfram)
  target_include_directories(test_update PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_update
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
  add_test(NAME update COMMAND test_update)

  add_executable(test_agent_set_bearer test/test_agent_set_bearer.c)
  target_link_libraries(test_agent_set_bearer PRIVATE wolfram)
  target_include_directories(test_agent_set_bearer PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME agent_set_bearer COMMAND test_agent_set_bearer)

  add_executable(test_agent_login_discovered test/test_agent_login_discovered.c)
  target_link_libraries(test_agent_login_discovered PRIVATE wolfram)
  target_include_directories(test_agent_login_discovered PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME agent_login_discovered COMMAND test_agent_login_discovered)

  add_executable(test_time test/test_time.c)
  target_link_libraries(test_time PRIVATE wolfram)
  target_include_directories(test_time PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_time
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors"
            SYNTAX_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures/syntax")
  add_test(NAME time COMMAND test_time)
  add_executable(test_base64url_strict test/test_base64url_strict.c)
  target_link_libraries(test_base64url_strict PRIVATE wolfram)
  target_include_directories(test_base64url_strict PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_base64url_strict
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
  add_test(NAME base64url_strict COMMAND test_base64url_strict)
  add_executable(test_failure test/test_failure.c)
  target_link_libraries(test_failure PRIVATE wolfram)
  target_include_directories(test_failure PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_failure
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
  add_test(NAME failure COMMAND test_failure)
  add_executable(test_util_str test/test_util_str.c)
  target_link_libraries(test_util_str PRIVATE wolfram)
  target_include_directories(test_util_str PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME util_str COMMAND test_util_str)
  add_executable(test_saved_feeds test/test_saved_feeds.c)
  target_link_libraries(test_saved_feeds PRIVATE wolfram)
  target_include_directories(test_saved_feeds PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME saved_feeds COMMAND test_saved_feeds)
  add_executable(test_profile_tab test/test_profile_tab.c)
  target_link_libraries(test_profile_tab PRIVATE wolfram)
  target_include_directories(test_profile_tab PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME profile_tab COMMAND test_profile_tab)
  add_executable(test_attach test/test_attach.c)
  target_link_libraries(test_attach PRIVATE wolfram)
  target_include_directories(test_attach PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME attach COMMAND test_attach)
  add_executable(test_xrpc_via test/test_xrpc_via.c)
  target_link_libraries(test_xrpc_via PRIVATE wolfram)
  target_include_directories(test_xrpc_via PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME xrpc_via COMMAND test_xrpc_via)
  add_executable(test_media_url test/test_media_url.c)
  target_link_libraries(test_media_url PRIVATE wolfram)
  target_include_directories(test_media_url PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME media_url COMMAND test_media_url)
  add_executable(test_colibri_host test/test_colibri_host.c)
  target_link_libraries(test_colibri_host PRIVATE wolfram)
  target_include_directories(test_colibri_host PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME colibri_host COMMAND test_colibri_host)
  add_executable(test_colibri_typed test/test_colibri_typed.c)
  target_link_libraries(test_colibri_typed PRIVATE wolfram)
  target_include_directories(test_colibri_typed PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME colibri_typed COMMAND test_colibri_typed)
  add_executable(test_colibri_typed_channels test/test_colibri_typed_channels.c)
  target_link_libraries(test_colibri_typed_channels PRIVATE wolfram)
  target_include_directories(test_colibri_typed_channels PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME colibri_typed_channels COMMAND test_colibri_typed_channels)
  add_executable(test_colibri_typed_messages test/test_colibri_typed_messages.c)
  target_link_libraries(test_colibri_typed_messages PRIVATE wolfram)
  target_include_directories(test_colibri_typed_messages PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME colibri_typed_messages COMMAND test_colibri_typed_messages)
  add_executable(test_colibri_typed_unread test/test_colibri_typed_unread.c)
  target_link_libraries(test_colibri_typed_unread PRIVATE wolfram)
  target_include_directories(test_colibri_typed_unread PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME colibri_typed_unread COMMAND test_colibri_typed_unread)
  add_executable(test_sha384 test/test_sha384.c)
  target_link_libraries(test_sha384 PRIVATE wolfram)
  target_include_directories(test_sha384 PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME sha384 COMMAND test_sha384)
  add_executable(test_cdn test/test_cdn.c)
  target_link_libraries(test_cdn PRIVATE wolfram)
  target_include_directories(test_cdn PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_cdn
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
  add_test(NAME cdn COMMAND test_cdn)
  add_executable(test_drag test/test_drag.c)
  target_link_libraries(test_drag PRIVATE wolfram)
  target_include_directories(test_drag PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME drag COMMAND test_drag)
  add_executable(test_ed25519 test/test_ed25519.c)
  target_link_libraries(test_ed25519 PRIVATE wolfram)
  target_include_directories(test_ed25519 PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_ed25519
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
  add_test(NAME ed25519 COMMAND test_ed25519)

  add_executable(test_muted_words test/test_muted_words.c)
  target_link_libraries(test_muted_words PRIVATE wolfram)
  target_include_directories(test_muted_words PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_muted_words
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
  add_test(NAME muted_words COMMAND test_muted_words)
  add_executable(test_qr test/test_qr.c)
  target_link_libraries(test_qr PRIVATE wolfram)
  target_include_directories(test_qr PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_qr
    PRIVATE WF_TEST_VECTOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/vectors")
  add_test(NAME qr COMMAND test_qr)

  if(NOT WOLFRAM_BUILD_EMBEDDED AND NOT WIN32)
    add_executable(test_xrpc_tls_status test/test_xrpc_tls_status.c)
    target_link_libraries(test_xrpc_tls_status PRIVATE wolfram Threads::Threads)
    target_include_directories(test_xrpc_tls_status PRIVATE test ${cjson_SOURCE_DIR})
    add_test(NAME xrpc_tls_status COMMAND test_xrpc_tls_status)
  endif()

  add_executable(test_post_display test/test_post_display.c)
  target_link_libraries(test_post_display PRIVATE wolfram)
  target_include_directories(test_post_display PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME post_display COMMAND test_post_display)

  add_executable(test_post_view_typed test/test_post_view_typed.c)
  target_link_libraries(test_post_view_typed PRIVATE wolfram)
  target_include_directories(test_post_view_typed PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME post_view_typed COMMAND test_post_view_typed)

  add_executable(test_bookmark_typed test/test_bookmark_typed.c)
  target_link_libraries(test_bookmark_typed PRIVATE wolfram)
  target_include_directories(test_bookmark_typed PRIVATE test
                                                         ${cjson_SOURCE_DIR})
  add_test(NAME bookmark_typed COMMAND test_bookmark_typed)

  add_executable(test_thread_typed test/test_thread_typed.c)
  target_link_libraries(test_thread_typed PRIVATE wolfram)
  target_include_directories(test_thread_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_thread_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME thread_typed COMMAND test_thread_typed)

  add_executable(test_graph_typed test/test_graph_typed.c)
  target_link_libraries(test_graph_typed PRIVATE wolfram)
  target_include_directories(test_graph_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_graph_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME graph_typed COMMAND test_graph_typed)

  add_executable(test_graph_social_typed test/test_graph_social_typed.c)
  target_link_libraries(test_graph_social_typed PRIVATE wolfram)
  target_include_directories(test_graph_social_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_graph_social_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME graph_social_typed COMMAND test_graph_social_typed)

  add_executable(test_actor_typed test/test_actor_typed.c)
  target_link_libraries(test_actor_typed PRIVATE wolfram)
  target_include_directories(test_actor_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_actor_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME actor_typed COMMAND test_actor_typed)

  add_executable(test_actor_prefs_typed test/test_actor_prefs_typed.c)
  target_link_libraries(test_actor_prefs_typed PRIVATE wolfram)
  target_include_directories(test_actor_prefs_typed PRIVATE test
                                                            ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_actor_prefs_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME actor_prefs_typed COMMAND test_actor_prefs_typed)

  add_executable(test_actor_status_typed test/test_actor_status_typed.c)
  target_link_libraries(test_actor_status_typed PRIVATE wolfram)
  target_include_directories(test_actor_status_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_actor_status_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME actor_status_typed COMMAND test_actor_status_typed)

  add_executable(test_sync_typed test/test_sync_typed.c)
  target_link_libraries(test_sync_typed PRIVATE wolfram)
  target_include_directories(test_sync_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_sync_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME sync_typed COMMAND test_sync_typed)

  add_executable(test_sync_list_typed test/test_sync_list_typed.c)
  target_link_libraries(test_sync_list_typed PRIVATE wolfram)
  target_include_directories(test_sync_list_typed PRIVATE test
                                                          ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_sync_list_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME sync_list_typed COMMAND test_sync_list_typed)

  add_executable(test_ageassurance_typed test/test_ageassurance_typed.c)
  target_link_libraries(test_ageassurance_typed PRIVATE wolfram)
  target_include_directories(test_ageassurance_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_ageassurance_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME ageassurance_typed COMMAND test_ageassurance_typed)

  add_executable(test_list_typed test/test_list_typed.c)
  target_link_libraries(test_list_typed PRIVATE wolfram)
  target_include_directories(test_list_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_list_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME list_typed COMMAND test_list_typed)

  add_executable(test_draft_typed test/test_draft_typed.c)
  target_link_libraries(test_draft_typed PRIVATE wolfram)
  target_include_directories(test_draft_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_draft_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME draft_typed COMMAND test_draft_typed)

  add_executable(test_temp_typed test/test_temp_typed.c)
  target_link_libraries(test_temp_typed PRIVATE wolfram)
  target_include_directories(test_temp_typed PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME temp_typed COMMAND test_temp_typed)

  add_executable(test_moderation_typed test/test_moderation_typed.c)
  target_link_libraries(test_moderation_typed PRIVATE wolfram)
  target_include_directories(test_moderation_typed PRIVATE test
                                                           ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_moderation_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME moderation_typed COMMAND test_moderation_typed)

  add_executable(test_moderation_report_typed
                 test/test_moderation_report_typed.c)
  target_link_libraries(test_moderation_report_typed PRIVATE wolfram)
  target_include_directories(test_moderation_report_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_moderation_report_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME moderation_report_typed COMMAND test_moderation_report_typed)

  add_executable(test_feedgen_typed test/test_feedgen_typed.c)
  target_link_libraries(test_feedgen_typed PRIVATE wolfram)
  target_include_directories(test_feedgen_typed PRIVATE test
                                                        ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_feedgen_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME feedgen_typed COMMAND test_feedgen_typed)

  add_executable(test_feed_gen_typed test/test_feed_gen_typed.c)
  target_link_libraries(test_feed_gen_typed PRIVATE wolfram)
  target_include_directories(test_feed_gen_typed PRIVATE test
                                                         ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_feed_gen_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME feed_gen_typed COMMAND test_feed_gen_typed)

  add_executable(test_feedgen test/test_feedgen.c)
  target_link_libraries(test_feedgen PRIVATE wolfram)
  target_include_directories(test_feedgen PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME feedgen COMMAND test_feedgen)

  add_executable(test_unspecced_typed test/test_unspecced_typed.c)
  target_link_libraries(test_unspecced_typed PRIVATE wolfram)
  target_include_directories(test_unspecced_typed PRIVATE test
                                                          ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_unspecced_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME unspecced_typed COMMAND test_unspecced_typed)

  add_executable(test_unspecced_trends_typed test/test_unspecced_trends_typed.c)
  target_link_libraries(test_unspecced_trends_typed PRIVATE wolfram)
  target_include_directories(test_unspecced_trends_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_unspecced_trends_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME unspecced_trends_typed COMMAND test_unspecced_trends_typed)

  add_executable(test_chat_typed test/test_chat_typed.c)
  target_link_libraries(test_chat_typed PRIVATE wolfram)
  target_include_directories(test_chat_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_chat_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME chat_typed COMMAND test_chat_typed)

  add_executable(test_ozone_extra_typed test/test_ozone_extra_typed.c)
  target_link_libraries(test_ozone_extra_typed PRIVATE wolfram)
  target_include_directories(test_ozone_extra_typed PRIVATE test
                                                            ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_ozone_extra_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME ozone_extra_typed COMMAND test_ozone_extra_typed)

  add_executable(test_contact_typed test/test_contact_typed.c)
  target_link_libraries(test_contact_typed PRIVATE wolfram)
  target_include_directories(test_contact_typed PRIVATE test
                                                        ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_contact_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME contact_typed COMMAND test_contact_typed)

  add_executable(test_labeler_typed test/test_labeler_typed.c)
  target_link_libraries(test_labeler_typed PRIVATE wolfram)
  target_include_directories(test_labeler_typed PRIVATE test
                                                        ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_labeler_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME labeler_typed COMMAND test_labeler_typed)

  add_executable(test_video_typed test/test_video_typed.c)
  target_link_libraries(test_video_typed PRIVATE wolfram)
  target_include_directories(test_video_typed PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME video_typed COMMAND test_video_typed)

  add_executable(test_identity_typed test/test_identity_typed.c)
  target_link_libraries(test_identity_typed PRIVATE wolfram)
  target_include_directories(test_identity_typed PRIVATE test
                                                         ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_identity_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME identity_typed COMMAND test_identity_typed)

  add_executable(test_notification_v2_typed test/test_notification_v2_typed.c)
  target_link_libraries(test_notification_v2_typed PRIVATE wolfram)
  target_include_directories(test_notification_v2_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_notification_v2_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME notification_v2_typed COMMAND test_notification_v2_typed)

  add_executable(test_notification_v2_prefs_typed
                 test/test_notification_v2_prefs.c)
  target_link_libraries(test_notification_v2_prefs_typed PRIVATE wolfram)
  target_include_directories(test_notification_v2_prefs_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME notification_v2_prefs_typed
           COMMAND test_notification_v2_prefs_typed)

  add_executable(test_notification_typed test/test_notification_typed.c)
  target_link_libraries(test_notification_typed PRIVATE wolfram)
  target_include_directories(test_notification_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_notification_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME notification_typed COMMAND test_notification_typed)

  add_executable(test_repo_typed test/test_repo_typed.c)
  target_link_libraries(test_repo_typed PRIVATE wolfram)
  target_include_directories(test_repo_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_repo_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME repo_typed COMMAND test_repo_typed)

  add_executable(test_chat_write test/test_chat_write.c)
  target_link_libraries(test_chat_write PRIVATE wolfram)
  target_include_directories(test_chat_write PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_chat_write
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME chat_write COMMAND test_chat_write)

  add_executable(examples_live test/test_examples_live.c)
  target_link_libraries(examples_live PRIVATE wolfram)
  target_include_directories(examples_live PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME examples_live COMMAND examples_live)

  add_executable(test_moderation_actions test/test_moderation_actions.c)
  target_link_libraries(test_moderation_actions PRIVATE wolfram)
  target_include_directories(test_moderation_actions
                             PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_moderation_actions
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME moderation_actions COMMAND test_moderation_actions)

  add_executable(test_admin_typed test/test_admin_typed.c)
  target_link_libraries(test_admin_typed PRIVATE wolfram)
  target_include_directories(test_admin_typed PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME admin_typed COMMAND test_admin_typed)

  add_executable(test_server_typed test/test_server_typed.c)
  target_link_libraries(test_server_typed PRIVATE wolfram)
  target_include_directories(test_server_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_server_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME server_typed COMMAND test_server_typed)

  add_executable(test_service_auth test/test_service_auth.c)
  target_link_libraries(test_service_auth PRIVATE wolfram)
  target_include_directories(test_service_auth PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME service_auth COMMAND test_service_auth)

  add_executable(test_lexicon_typed test/test_lexicon_typed.c)
  target_link_libraries(test_lexicon_typed PRIVATE wolfram)
  target_include_directories(test_lexicon_typed PRIVATE test
                                                        ${cjson_SOURCE_DIR})
  add_test(NAME lexicon_typed COMMAND test_lexicon_typed)

  add_executable(test_lexcall test/test_lexcall.c)
  target_link_libraries(test_lexcall PRIVATE wolfram)
  target_include_directories(test_lexcall PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_lexcall
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME lexcall COMMAND test_lexcall)

  add_executable(test_moderation test/test_moderation.c)
  target_link_libraries(test_moderation PRIVATE wolfram)
  target_include_directories(test_moderation PRIVATE test)
  add_test(NAME moderation COMMAND test_moderation)

  add_executable(test_agent_moderation test/test_agent_moderation.c)
  target_link_libraries(test_agent_moderation PRIVATE wolfram)
  target_include_directories(test_agent_moderation PRIVATE test
                                                           ${cjson_SOURCE_DIR})
  add_test(NAME agent_moderation COMMAND test_agent_moderation)
  add_executable(test_agent_query_methods test/test_agent_query_methods.c)
  target_link_libraries(test_agent_query_methods PRIVATE wolfram)
  target_include_directories(test_agent_query_methods PRIVATE test
                                                             ${cjson_SOURCE_DIR})
  add_test(NAME agent_query_methods COMMAND test_agent_query_methods)
  add_executable(test_mod_opts_offline test/test_mod_opts_offline.c)
  target_link_libraries(test_mod_opts_offline PRIVATE wolfram)
  target_include_directories(test_mod_opts_offline PRIVATE test
                                                           ${cjson_SOURCE_DIR})
  add_test(NAME mod_opts_offline COMMAND test_mod_opts_offline)

  add_executable(test_agent_tls test/test_agent_tls.c)
  target_link_libraries(test_agent_tls PRIVATE wolfram)
  target_include_directories(test_agent_tls PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME agent_tls COMMAND test_agent_tls)

  add_executable(test_bsky_agent test/test_bsky_agent.c)
  target_link_libraries(test_bsky_agent PRIVATE wolfram)
  target_include_directories(test_bsky_agent PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME bsky_agent COMMAND test_bsky_agent)

  add_test(NAME moderation_demo COMMAND moderation_demo)

  add_executable(test_agent_pagination test/test_agent_pagination.c)
  target_link_libraries(test_agent_pagination PRIVATE wolfram)
  target_include_directories(test_agent_pagination PRIVATE test
                                                           ${cjson_SOURCE_DIR})
  add_test(NAME agent_pagination COMMAND test_agent_pagination)

  add_executable(test_json_roundtrip test/test_json_roundtrip.c)
  target_link_libraries(test_json_roundtrip PRIVATE wolfram)
  target_include_directories(test_json_roundtrip PRIVATE test
                                                         ${cjson_SOURCE_DIR})
  add_test(NAME json_roundtrip COMMAND test_json_roundtrip)

  add_executable(test_ozone test/test_ozone.c)
  target_link_libraries(test_ozone PRIVATE wolfram)
  target_include_directories(test_ozone PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME ozone COMMAND test_ozone)

  add_executable(test_ozone_typed test/test_ozone_typed.c)
  target_link_libraries(test_ozone_typed PRIVATE wolfram)
  target_include_directories(test_ozone_typed PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_ozone_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME ozone_typed COMMAND test_ozone_typed)

  add_executable(test_ozone_admin_typed test/test_ozone_admin_typed.c)
  target_link_libraries(test_ozone_admin_typed PRIVATE wolfram)
  target_include_directories(test_ozone_admin_typed PRIVATE test
                                                            ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_ozone_admin_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME ozone_admin_typed COMMAND test_ozone_admin_typed)

  add_executable(test_ozone_moderation_ops_typed
                 test/test_ozone_moderation_ops_typed.c)
  target_link_libraries(test_ozone_moderation_ops_typed PRIVATE wolfram)
  target_include_directories(test_ozone_moderation_ops_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  target_compile_definitions(
    test_ozone_moderation_ops_typed
    PRIVATE WF_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test/fixtures")
  add_test(NAME ozone_moderation_ops_typed
           COMMAND test_ozone_moderation_ops_typed)

  add_executable(test_json_schema test/test_json_schema.c)
  target_link_libraries(test_json_schema PRIVATE wolfram)
  target_include_directories(test_json_schema PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME json_schema COMMAND test_json_schema)

  add_executable(test_json_extra test/test_json_extra.c)
  target_link_libraries(test_json_extra PRIVATE wolfram)
  target_include_directories(test_json_extra PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME json_extra COMMAND test_json_extra)

  add_executable(test_notification_prefs_typed
                 test/test_notification_prefs_typed.c)
  target_link_libraries(test_notification_prefs_typed PRIVATE wolfram)
  target_include_directories(test_notification_prefs_typed
                             PRIVATE test ${cjson_SOURCE_DIR})
  add_test(NAME notification_prefs COMMAND test_notification_prefs_typed)

  add_executable(test_agent_graph_feed test/test_agent_graph_feed.c)
  target_link_libraries(test_agent_graph_feed PRIVATE wolfram)
  target_include_directories(test_agent_graph_feed PRIVATE test
                                                           ${cjson_SOURCE_DIR})
  add_test(NAME agent_graph_feed COMMAND test_agent_graph_feed)

  if(WOLFRAM_BUILD_STORE)
    if(WOLFRAM_BUILD_STORE_CRYPTO)
      add_executable(test_store_crypto test/test_store_crypto.c)
      target_link_libraries(test_store_crypto PRIVATE wolfram)
      target_include_directories(test_store_crypto PRIVATE test)
      target_compile_definitions(
        test_store_crypto PRIVATE WOLFRAM_BUILD_STORE
                                  WOLFRAM_BUILD_STORE_CRYPTO)
      add_test(NAME store_crypto COMMAND test_store_crypto)
    else()
      add_executable(test_store test/test_store.c)
      target_link_libraries(test_store PRIVATE wolfram)
      target_include_directories(test_store PRIVATE test)
      target_compile_definitions(test_store PRIVATE WOLFRAM_BUILD_STORE)
      add_test(NAME store COMMAND test_store)
    endif()

    add_executable(test_mirror_persist test/test_mirror_persist.c)
    target_link_libraries(test_mirror_persist PRIVATE wolfram)
    target_include_directories(test_mirror_persist PRIVATE test
                                                           ${cjson_SOURCE_DIR})
    target_compile_definitions(test_mirror_persist PRIVATE WOLFRAM_BUILD_STORE)
    add_test(NAME mirror_persist COMMAND test_mirror_persist)

    add_executable(test_label_persist test/test_label_persist.c)
    target_link_libraries(test_label_persist PRIVATE wolfram)
    target_include_directories(test_label_persist PRIVATE test
                                                          ${cjson_SOURCE_DIR})
    target_compile_definitions(test_label_persist PRIVATE WOLFRAM_BUILD_STORE)
    add_test(NAME label_persist COMMAND test_label_persist)
  endif()

  if(WOLFRAM_BUILD_TEST_HTTPD)
    find_path(MICROHTTPD_INCLUDE_DIR NAMES microhttpd.h REQUIRED)
    find_library(MICROHTTPD_LIBRARY NAMES microhttpd REQUIRED)

    add_executable(test_mock_pds test/test_mock_pds.c test/mock_pds.c)
    target_link_libraries(test_mock_pds PRIVATE wolfram ${MICROHTTPD_LIBRARY})
    target_include_directories(
      test_mock_pds PRIVATE test ${MICROHTTPD_INCLUDE_DIR} ${cjson_SOURCE_DIR})
    add_test(NAME mock_pds COMMAND test_mock_pds)

    add_executable(test_graph_writes test/test_graph_writes.c test/mock_pds.c)
    target_link_libraries(test_graph_writes PRIVATE wolfram
                                                    ${MICROHTTPD_LIBRARY})
    target_include_directories(
      test_graph_writes PRIVATE test ${MICROHTTPD_INCLUDE_DIR}
                                ${cjson_SOURCE_DIR})
    add_test(NAME graph_writes COMMAND test_graph_writes)

    # Real-socket check of the atproto-proxy header on an authenticated call.
    add_executable(test_auth_proxy test/test_auth_proxy.c test/mock_pds.c)
    target_link_libraries(test_auth_proxy PRIVATE wolfram ${MICROHTTPD_LIBRARY})
    target_include_directories(
      test_auth_proxy PRIVATE test ${MICROHTTPD_INCLUDE_DIR} ${cjson_SOURCE_DIR})
    add_test(NAME auth_proxy COMMAND test_auth_proxy)

    add_executable(test_video_typed_httpd test/test_video_typed_httpd.c
                                          test/mock_pds.c)
    target_link_libraries(test_video_typed_httpd PRIVATE wolfram
                                                         ${MICROHTTPD_LIBRARY})
    target_include_directories(
      test_video_typed_httpd PRIVATE test ${MICROHTTPD_INCLUDE_DIR}
                                     ${cjson_SOURCE_DIR})
    add_test(NAME video_typed_httpd COMMAND test_video_typed_httpd)

    add_executable(test_actor_status_typed_httpd
                   test/test_actor_status_typed_httpd.c test/mock_pds.c)
    target_link_libraries(test_actor_status_typed_httpd
                          PRIVATE wolfram ${MICROHTTPD_LIBRARY})
    target_include_directories(
      test_actor_status_typed_httpd PRIVATE test ${MICROHTTPD_INCLUDE_DIR}
                                     ${cjson_SOURCE_DIR})
    add_test(NAME actor_status_typed_httpd
             COMMAND test_actor_status_typed_httpd)

    # atproto-proxy on one agent request, getServiceAuth kept on the PDS, and
    # the service-auth token as the Bearer on a direct service client.
    add_executable(test_service_proxy_httpd test/test_service_proxy_httpd.c
                                            test/mock_pds.c)
    target_link_libraries(test_service_proxy_httpd PRIVATE wolfram
                                                           ${MICROHTTPD_LIBRARY})
    target_include_directories(
      test_service_proxy_httpd PRIVATE test ${MICROHTTPD_INCLUDE_DIR}
                                       ${cjson_SOURCE_DIR})
    add_test(NAME service_proxy_httpd COMMAND test_service_proxy_httpd)
  endif()

  # The Classic Mac OS 9 transport's own tests. They link the static transport
  # library directly and drive it through wf_xrpc_set_handler(), so the
  # HTTP/XRPC framing, JSON envelope decoding and refresh+retry paths are all
  # covered on a host with no Open Transport, no macTLS and no network at all.
  # Deliberately not gated on WOLFRAM_BUILD_TEST_HTTPD: there is no server here.
  if(WOLFRAM_BUILD_MACOS9_TRANSPORT)
    add_executable(test_macos9_transport test/test_macos9_transport.c
                                           test/macos9_mactls_stub.c)
    # The stubs satisfy the macTLS symbols the transport references, so the test
    # links without Open Transport. macos9_mactls_stub.h includes
    # ostls_async.h, hence the macTLS include path.
    target_include_directories(test_macos9_transport
                               PRIVATE ${WOLFRAM_MACTLS_ROOT}/os9)
    target_link_libraries(test_macos9_transport
                          PRIVATE wolfram-macos9-transport)
    add_test(NAME macos9_transport COMMAND test_macos9_transport)
  endif()
endif()

if(WOLFRAM_BUILD_CPP)
  add_subdirectory(cpp)
endif()

# ---- Install ---------------------------------------------------------------
# `cmake --install` for hosts: the library, the public headers and a pkg-config
# file. Console and Mac OS 9 builds are linked straight from their build trees.
# cJSON (and libcbor, when shared) come with their own install rules; set
# CMAKE_INSTALL_PREFIX when configuring, because cJSON ignores --prefix.
if(NOT WOLFRAM_BUILD_NON_POSIX AND NOT WOLFRAM_BUILD_WINDOWS)
  include(GNUInstallDirs)
  # While the major version is 0 a breaking change bumps the minor, so both are
  # part of the shared library's soname.
  set_target_properties(
    wolfram
    PROPERTIES VERSION ${PROJECT_VERSION}
               SOVERSION ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR})
  if(APPLE)
    set_target_properties(wolfram PROPERTIES INSTALL_RPATH "@loader_path")
    # libcbor names itself by bare file name, which dyld cannot find.
    if(TARGET cbor)
      set_target_properties(cbor PROPERTIES INSTALL_NAME_DIR "@rpath")
    endif()
  else()
    set_target_properties(wolfram PROPERTIES INSTALL_RPATH "$ORIGIN")
  endif()
  install(
    TARGETS wolfram
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(DIRECTORY include/wolfram DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

  set(WOLFRAM_PC_CFLAGS
      "-DWOLFRAM_VERSION_MAJOR=${WOLFRAM_VERSION_MAJOR} -DWOLFRAM_VERSION_MINOR=${WOLFRAM_VERSION_MINOR} -DWOLFRAM_VERSION_PATCH=${WOLFRAM_VERSION_PATCH}")
  if(WOLFRAM_BUILD_SPACES)
    string(APPEND WOLFRAM_PC_CFLAGS " -DWOLFRAM_HAS_SPACES")
  endif()
  configure_file(cmake/wolfram.pc.in ${CMAKE_CURRENT_BINARY_DIR}/wolfram.pc @ONLY)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/wolfram.pc
          DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)
endif()

if(WOLFRAM_BUILD_FUZZ)
  # At top level too, so `ctest -L fuzz` finds the replay tests from the
  # build root when WOLFRAM_BUILD_TESTS is OFF.
  enable_testing()
  add_subdirectory(test/fuzz)
endif()

# ---- Node.js addon (wolfram_core) ----------------------------------------
# node/wolfram_core.c compiles libwolfram's update contract into a loadable
# Node module: a wrapper over libwolfram per docs/bindings-cpp-csharp.md, so a
# Node consumer executes the C instead of carrying a TypeScript port of it.
# The update sources are strict C89 and cJSON is the only additional member
# manifest.c needs, so the pull-in stays small; WOLFRAM_BUILD_NODE pins PIC
# and the static archive above.
if(WOLFRAM_BUILD_NODE)
  if(WOLFRAM_NODE_HEADERS_DIR)
    set(node_include_dir ${WOLFRAM_NODE_HEADERS_DIR})
  else()
    FetchContent_MakeAvailable(node_headers)
    # The tarball lays out include/node/, so <node_api.h> resolves from the
    # node member.
    set(node_include_dir ${node_headers_SOURCE_DIR}/include/node)
  endif()

  add_library(wolfram_core MODULE node/wolfram_core.c)
  target_include_directories(wolfram_core PRIVATE ${node_include_dir}
                             ${cjson_SOURCE_DIR})
  target_compile_definitions(wolfram_core PRIVATE NODE_GYP_MODULE_NAME=wolfram_core)
  # The module is a loadable object, not an executable: the archive members it
  # references are pulled in at link time, and unresolved Node symbols are fine
  # (the host process provides them when the module loads). Dead-stripping
  # keeps dylibs the pulled-in members never reference out of the module, so
  # the addon carries only what the update contract needs.
  target_link_libraries(wolfram_core PRIVATE wolfram)
  if(APPLE)
    target_link_options(wolfram_core PRIVATE
                        -Wl,-undefined,dynamic_lookup
                        -Wl,-dead_strip_dylibs)
  endif()
  set_target_properties(wolfram_core PROPERTIES
                        LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
                        OUTPUT_NAME wolfram_core
                        PREFIX ""
                        SUFFIX ".node")
  # The update contract's vectors, driven through the addon itself.
  if(WOLFRAM_BUILD_TESTS)
    find_program(Node_EXECUTABLE NAMES node)
    if(Node_EXECUTABLE)
      add_test(NAME node_update_commands
               COMMAND ${Node_EXECUTABLE} --test node/test/update.test.mjs
               WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(node_update_commands PROPERTIES
                           ENVIRONMENT "WOLFRAM_NODE_ADDON=${CMAKE_BINARY_DIR}/wolfram_core.node")
      add_test(NAME node_oauth_pairing
               COMMAND ${Node_EXECUTABLE} --test node/test/oauth_pairing.test.mjs
               WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(node_oauth_pairing PROPERTIES
                           ENVIRONMENT "WOLFRAM_NODE_ADDON=${CMAKE_BINARY_DIR}/wolfram_core.node")
      add_test(NAME node_post_display
               COMMAND ${Node_EXECUTABLE} --test node/test/post_display.test.mjs
               WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(node_post_display PROPERTIES
                           ENVIRONMENT "WOLFRAM_NODE_ADDON=${CMAKE_BINARY_DIR}/wolfram_core.node")
      add_test(NAME node_chat_group
               COMMAND ${Node_EXECUTABLE} --test node/test/chat_group.test.mjs
               WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(node_chat_group PROPERTIES
                           ENVIRONMENT "WOLFRAM_NODE_ADDON=${CMAKE_BINARY_DIR}/wolfram_core.node")
      add_test(NAME node_ageassurance
               COMMAND ${Node_EXECUTABLE} --test node/test/ageassurance.test.mjs
               WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(node_ageassurance PROPERTIES
                           ENVIRONMENT "WOLFRAM_NODE_ADDON=${CMAKE_BINARY_DIR}/wolfram_core.node")
      add_test(NAME node_notification_v2
               COMMAND ${Node_EXECUTABLE} --test node/test/notification_v2.test.mjs
               WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(node_notification_v2 PROPERTIES
                           ENVIRONMENT "WOLFRAM_NODE_ADDON=${CMAKE_BINARY_DIR}/wolfram_core.node")
    else()
      message(STATUS "node not found -- node/test skipped; build the addon and run 'node --test node/test/' to drive the vectors")
    endif()
  endif()
endif()
