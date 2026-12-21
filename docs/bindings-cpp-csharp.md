# Companion language bindings (C++, C#, Node and Rust)

wolfram's core SDK **must remain pure C23**. The C23 core (`libwolfram`) is the
single source of truth: it owns transport, crypto, DAG-CBOR, DNS, and the
server. Companion languages are **consumer layers** that link `libwolfram` and
call into it — they must never re-implement signing, hashing, serialization,
transport, or server logic.

This document records the agreed conventions for the companion bindings:
**C++** (`wolfram-cpp`), **C#** (`Wolfram.Interop`), **Node** (`node/`) and
**Rust** (`rust/`).

## Hard constraints (apply to every binding)

1. **Wrappers only — never reimplement.** The C++ and C# layers are thin
   pass-through wrappers over `libwolfram`. They must **not** reimplement any
   wolfram logic: no signing/hashing (libsecp256k1/OpenSSL), no DAG-CBOR or
   CAR (libcbor), no transport/DNS (libcurl/c-ares), no server (libmicrohttpd).
   Every wrapper ultimately calls a `libwolfram` function; the binding layer
   only adds ownership (RAII/`SafeHandle`), error mapping, and idiomatic
   naming. If wolfram has an honest stub (`WF_ERR_INVALID_ARG` + `TODO`), the
   binding surfaces that as an error/exception — never a fabricated success.
2. **Ownership mirrored 1:1.** wolfram exposes a uniform contract: every owned
   output type `wf_T` has a matching `wf_T_free`, and JSON strings use
   `wf_*_json_free(char*)` (freed via `cJSON_free`, **not** `free`/`delete`).
   Each binding wraps these with its native ownership primitive.
3. **Status handling.** The `wf_status` enum (`_result.h`: `WF_OK = 0`,
   `WF_ERR_INVALID_ARG`, `WF_ERR_ALLOC`, `WF_ERR_NETWORK`, …) maps to the
   language's native error model; `WF_OK` is success.
4. **Encoding is UTF-8.** All `char*` strings are UTF-8. Marshalling must be
   explicit; do not rely on platform defaults (UTF-16 in .NET/JS).
5. **Optional modules are feature-gated.** `WOLFRAM_BUILD_SERVER`,
   `WOLFRAM_BUILD_STORE`, `WOLFRAM_BUILD_STORE_CRYPTO` change which symbols exist
   in `libwolfram`; bindings gate those surfaces accordingly.
6. **Public headers are `extern "C"`.** Both languages consume the existing
   `include/wolfram/*.h` directly (C++ includes them; C# parses them with
   ClangSharp). No hand-maintained signature duplication where a generator fits.

## C++ — `wolfram-cpp` (header-only RAII layer)

Implemented as `cpp/wolfram-cpp/` (build with `-DWOLFRAM_BUILD_CPP=ON`; the
`wolfram-cpp-smoke` test exercises it offline). C++ includes the C headers
directly, so there is **no binding generator** for the wrapper itself — just a
thin RAII layer:

- `wolfram/unique_handle.hpp` — `unique_handle<T, Free>` RAII owner mirroring
  wolfram's `wf_T` + `wf_T_free` contract (move-only, `get()`/`release()`/`reset()`).
- `wolfram/cstring.hpp` — RAII owner of a heap `char*`; default deleter is
  `std::free`, pass a `wf_*_json_free` for cJSON-backed strings.
- `wolfram/status.hpp` — `wf_status` → `std::error_code` via a custom
  `error_category`, plus `wolfram::require(wf_status)` that throws
  `std::system_error`. `wf_status` is `is_error_code_enum`-enabled so it
  constructs `std::error_code` directly.
- `tools/gen_owners.cpp` — scans `include/wolfram/*.h` for `void wf_<T>_free(...)`
  and emits `wolfram/generated_owners.hpp` with one `wf_<T>_handle` typedef per
  owned type (372 handles from 51 headers). Regenerate after changing headers.
- `wolfram/wolfram.hpp` — umbrella include.

### Core changes required for C++ consumption
The C public headers were made C++-clean as part of adding this wrapper:
- Unified the two status enums: `wf_status` (xrpc.h) is now the single canonical
  enum (full 27-code set, values preserved from the old `wf_error`); `wf_error`
  (in `_result.h`) is a `typedef` alias of `wf_status`. Previously the same
  enumerators existed in both enums with divergent values (e.g. `WF_ERR_RATE_LIMIT`
  was 8 vs 21), which broke any translation unit that included both.
- `_result.h` now wraps its declarations in `extern "C"` and no longer has a stray
  `type` token before `static inline` (a latent bug that also failed to compile
  in C++).
- `project(... LANGUAGES C CXX)` so the C++ target is buildable.

## C# — `Wolfram.Interop` (P/Invoke, AOT-capable)

Implemented as `dotnet/Wolfram.Interop/` (build + test with `dotnet test
dotnet/Wolfram.Interop.Tests`). Pure pass-through wrappers — no crypto,
transport, DAG-CBOR, or server logic is reimplemented; every call forwards to
`libwolfram`.

- **Raw tier** (`Internal/Raw.cs`) — `LibraryImport` (source-generated,
  NativeAOT/trim-safe) P/Invoke declarations, 1:1 with the C ABI. UTF-8 strings
  explicit (`StringMarshalling = Utf8` / `UnmanagedType.LPUTF8Str`), `nuint` for
  `size_t`, opaque handles as `IntPtr`. A combined `DllImportResolver` loads
  `libwolfram` (honoring `WOLFRAM_NATIVE_LIB`) and the platform libc (only to
  free owned strings the SDK returns).
- **Managed tier** — `XrpcClientHandle : SafeHandle` owns `wf_xrpc_client*`
  (released via `wf_xrpc_client_free`; no raw `IntPtr` escapes). `Status` mirrors
  `wf_status`; `WolframException` is raised on non-`Ok` (honest stubs surface
  here, never faked). `Wolfram` / `WolframClient` give an idiomatic API.
- **Regeneration** — `tools/generate.rsp` is a ClangSharpPInvokeGenerator
  response file to regenerate/expand the raw tier from `include/wolfram/*.h`
  (the hand-written `Raw.cs` currently covers the wrapped functions).

## Node — `node/wolfram_core.c` (N-API addon)

Implemented as a loadable N-API module built into `build/wolfram_core.node`
(configure `-DWOLFRAM_BUILD_NODE=ON`; the `test_update_commands` ctest entry
and `node --test node/test/` drive the update contract's shared vectors
through the addon). Every exported function calls a `libwolfram` function —
the addon never re-implements an update rule; it is bridging plumbing only.

- **Surface** — the update contract plus the offline typed contracts a Node
  consumer cannot otherwise reach without carrying a port of them:
  `compareVersions`, `versionValid`, `sha256Hex`, `parseManifest`,
  `verifySignature` (update.h); `buildPairBegin`, `parsePairBegin`,
  `parsePairPoll` (oauth_pairing.h, parsers only — the begin/poll loop stays
  in the consumer); `postDisplay` (post_display.h); `chatConvoIsGroup`,
  `chatJoinLinkUrl`, `chatJoinLinkIsEnabled` (chat_group.h);
  `ageassuranceParseBegin`, `ageassuranceParseConfig`,
  `ageassuranceParseState` (ageassurance_typed.h); `notifV2PreferencesParse`,
  `notifV2PreferencesBuild`, `notifV2ParsePutActivitySubscription`,
  `notifV2ParseListActivitySubscriptions` (notification_v2_typed.h). Every
  contract runs its shared vectors (`test/vectors/*.json`) through the addon
  in `node/test/` and CI. Errors are wolfram's statuses surfaced: every throw
  carries a `code` holding the `wf_status` name (`WF_ERR_PARSE`,
  `WF_ERR_VALIDATION`, `WF_ERR_INVALID_ARG`); the consumer maps them into its
  own error kinds. The addon never writes user-facing prose.
- **Ownership** — every call is synchronous and runs on the JS thread, and
  nothing shares state across calls; a `wf_update_policy`'s borrowed strings
  are freed before the call returns. Hex decoding is the library's
  (`wf_sha256_from_hex`); only the encode direction (digests to lowercase
  hex) is binding plumbing.
- **Build mode** — `WOLFRAM_BUILD_NODE` pins `CMAKE_POSITION_INDEPENDENT_CODE`
  and `BUILD_SHARED_LIBS=OFF` for the whole configure: the module links
  `libwolfram`'s static archive, so only the members the update contract
  references are compiled into the loadable, which stays free of curl/OpenSSL
  runtime dependencies. Node headers come from `WOLFRAM_NODE_HEADERS_DIR` or
  the pinned headers FetchContent (tarball hash-locked). Consumers link the
  built `build/wolfram_core.node` however they stage their own tree; it is a
  git artifact of the build, not a published package.

## Rust — `rust/` (`wolfram-sys` + `wolfram`)

Two crates in a Cargo workspace under `rust/`. Neither reimplements anything:
both call the shared `libwolfram`, built first with CMake.

- **Raw tier** (`rust/wolfram-sys/`) — `links = "wolfram"`. `build.rs` links the
  shared library and runs bindgen over `wrapper.h`, which lists the public
  headers the crate exposes. Status codes and constants are plain `u32` consts,
  not a Rust enum, so a status C adds later is not undefined behaviour. The
  library is found through `WOLFRAM_LIB_DIR` (default: the repository's
  `build/`), the headers through `WOLFRAM_INCLUDE_DIR` (default: `include/`),
  and cJSON's header (which `agent.h` includes) through `WOLFRAM_CJSON_DIR`
  (default: `<lib dir>/_deps/cjson-src`, where the C build fetches it).
  The build sets an rpath, so `cargo test` runs without `DYLD_LIBRARY_PATH`.
- **Safe tier** (`rust/wolfram/`) — `Result`-returning functions. Every
  `wf_status` other than `WF_OK` becomes an `Error` whose `code()` is the status
  name (`"WF_ERR_PARSE"`), the same code the Node addon throws. Owned C strings
  are copied and released with the matching C free, never Rust's allocator.
  Strings are explicit UTF-8 through `CString`/`CStr`.

The first slice is the offline contracts: TIDs (`tid.h`) and the update
contract (`update.h`: version comparison, SHA-256, manifest parsing, streaming
asset verification). Signature verification is not yet wrapped; the release key
is the owner's to supply. `XrpcClient` (`xrpc.rs`) wraps the client and
`query` and `procedure`, with the response copied out and freed. `Session`
(`session.rs`) wraps login, restore (which checks the access token with
`getSession` and refreshes only if refused), the session's own query and
procedure calls, and the JSON form of the credentials (`SessionData`, whose
`Debug` prints no token). Its tests run through the transport seam, offline.
The offline OAuth pieces are bound too (`oauth.rs`): PKCE verifiers and S256
challenges (`pkce.h`, checked against RFC 7636 Appendix B), and callback
validation against the one-time state and issuer (`callback.h`). DPoP keys and proofs are bound too (`dpop.rs`): ES256 key generate, import and
export, the RFC 7638 thumbprint, the public JWK, and the signed proof JWT. The
network steps for a public client are bound too (`oauth_net.rs`): discovery of
the protected resource and its authorization server, the PAR push, and the
authorization-code exchange. Each goes through the XRPC transport, so the tests
answer it offline with per-URL routes, or an ordered queue when a flow asks the
same URL twice. The refresh grant is bound, and PAR accepts a `private_key_jwt`
client assertion, and the code exchange and refresh grant have `_with_auth`
variants (`ClientAuth`), so a confidential client can use all three. Session
refresh (`wf_oauth_session_refresh`) is not wrapped yet.
The DPoP nonce retry is tested on PAR.

Tests run the shared vectors through the crate, as the other bindings do:
`test/vectors/update/*.json` for the update contract. The TID tests use values
the spec fixes plus round-trip and ordering properties, since no TID vector file
exists yet.

Run from the repository root:

```sh
cmake -S . -B build -DWOLFRAM_BUILD_TESTS=OFF && cmake --build build --target wolfram
cd rust && cargo clippy --all-targets -- -D warnings && cargo test --locked
```

`--locked` checks `rust/Cargo.lock`. Both crates set `publish = false`: the
binding is consumed from this repository, not from a registry.

## Layout

- `cpp/wolfram-cpp/` — header-only C++ RAII wrapper (links `libwolfram`).
- `dotnet/Wolfram.Interop/` — raw P/Invoke tier + hand-written managed layer
  (links `libwolfram`).
- `node/wolfram_core.c` — N-API addon (links libwolfram's static archive into
  `build/wolfram_core.node`).
- `rust/wolfram-sys/` and `rust/wolfram/` — bindgen raw tier and safe Rust
  layer (link the shared `libwolfram`).

All four consume the same built `libwolfram`; none ships crypto/transport
code of its own.
