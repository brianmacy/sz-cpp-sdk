# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

Versions follow `X.Y.Z-N`: `X.Y.Z` is the **minimum Senzing version** this SDK
requires (as in sz-rust-sdk) and `-N` is this C++ SDK's release revision against
that minimum (mirrors Senzing's own `version-build` packaging scheme). CMake and
vcpkg carry `X.Y.Z`; the tag and this file carry `-N`. Releases up to `4.3.0-2`
used `4.3.0` for the mirrored C# SDK API version instead.

## [Unreleased]

### Added

- **Sanitizer builds and CI jobs.** New CMake options
  `SZ_CPP_SDK_ENABLE_TSAN` (ThreadSanitizer; requires
  `SZ_CPP_SDK_ENABLE_ASAN=OFF`) and `SZ_CPP_SDK_ENABLE_UBSAN`
  (UndefinedBehaviorSanitizer, `-fno-sanitize-recover`, combines with ASan).
  On Linux the TSan test runs preload the `sz_no_deepbind` shim as the ASan
  runs do. CI runs the real-engine suite three ways: ASan (the existing
  required check, `Build & real-engine tests`), ASan + UBSan, and TSan.
  The TSan job suppresses reports inside the uninstrumented `libSz.so`
  (`test/tsan.supp`); races in this SDK's own code are still reported.

### Fixed

- **`Destroy()` racing native calls on other threads.** Subsystem methods
  checked that the environment was active and then released the lock before
  the native call, so `Destroy()` on another thread could tear the native
  modules down under a call in flight. Each subsystem method now holds a shared
  lifecycle lock (`SzCoreEnvironment::AcquireActive()`) across its native call
  and `Destroy()` takes it exclusively: `Destroy()` waits for in-flight calls,
  and calls that start after it throw `SzEnvironmentDestroyedException`.
  `Destroy()` first marks the environment as being destroyed, so new calls
  are refused at once and a steady stream of readers cannot starve it
  (`std::shared_mutex` is not fair, and glibc prefers readers). New test
  `SzCoreEnvironmentTest.TestDestroyRaceConditions`, which also fails if
  `Destroy()` takes more than 60 s.
- **Native responses leaked on error paths.** A heap response the native layer
  returned together with a non-zero return code was never freed, because the
  return code was checked (and threw) before the response was taken. The
  response is now owned by a `std::unique_ptr` with `SzHelper_free` before the
  check.
- **Unbounded read of the last-exception message.** The 4096-byte message
  buffer is now measured with `strnlen` bounded by the buffer size instead of
  an unbounded `strlen`.
- **README `FetchContent` example.** It pointed at a repository that does not
  exist; it now uses `https://github.com/brianmacy/sz-cpp-sdk.git` pinned to
  the `v4.5.0-3` commit SHA, and says never to use a branch.
- **CI hardening.** `ci.yml` runs with a read-only `GITHUB_TOKEN`
  (`permissions: contents: read`) and verifies the downloaded `senzingrepo`
  `.deb` against a pinned SHA-256 before installing it.

## [4.5.0-3] - 2026-12-20

### Added

- **`code-snippets/`**: 26 self-contained, single-file C++ programs, one for
  each [sz-rust-sdk](https://github.com/brianmacy/sz-rust-sdk) code snippet,
  with the same category directories and file stems
  (`code-snippets/<category>/<name>.cpp`): configuration, deleting, error
  handling, information, initialization, loading, logging, redo, searching
  and stewardship. Each file inlines its own setup (settings from
  `SENZING_ENGINE_CONFIGURATION_JSON`, else an in-memory `internal://`
  repository over the detected install paths; a default configuration is
  registered when the repository has none) so it can be read and copied on
  its own. New CMake option `SZ_BUILD_SNIPPETS` (ON standalone, OFF when
  embedded) builds them to `<build>/code-snippets/<category>/<name>` and, with
  the test suite on, registers each as a CTest (label `snippets`) that runs it
  against an in-memory repository. The snippets read engine responses with
  nlohmann/json (the existing `third_party/nlohmann_json` submodule, now also
  configured when only the snippets are built). Where the Rust snippet does
  not exercise the API it is named for, the C++ snippet does:
  `stewardship/force_resolve` and `force_unresolve` use `TRUSTED_ID_NUMBER` /
  `TRUSTED_ID_TYPE` as the official Senzing C# snippets do,
  `redo/load_with_redo_via_loop` processes the redo the load produced with
  `GetRedoRecord` / `ProcessRedoRecord`, and `searching/why_search` loads
  records before it searches. `redo/redo_continuous_via_futures` uses
  `std::async` futures.

### Fixed

- **Code snippets that dropped work or could abort.** The three continuous
  redo snippets retry `SzRetryableException` with bounded backoff and set a
  redo record that still fails, or is rejected as bad input, aside in
  `failed_redo.jsonl` instead of dropping it (`GetRedoRecord` has already
  dequeued it); `redo_with_info_continuous` no longer stops on an unexpected
  info shape, and the futures variant keeps each record beside its task and
  makes room before it fetches. `init_default_config` only initializes a
  repository that has no default configuration, instead of replacing an
  existing default with the bare template. `register_data_sources` uses
  `ReplaceDefaultConfigID` and retries on `SzReplaceConflictException`, so
  concurrent writers cannot discard each other's data sources. The two
  thread-pool snippets join their workers from an RAII guard (a joinable
  `std::thread` destroyed during unwinding calls `std::terminate`), and the
  loader's workers catch `std::exception`. The load snippets write their
  retry file beside the input instead of in the shared temp directory.
- **Embedding with an existing nlohmann/json.** The `nlohmann_json` submodule
  is added only when no `nlohmann_json::nlohmann_json` target exists, so a
  parent project that provides it can turn on `SZ_BUILD_SNIPPETS`.

### Changed

- **Breaking: logging is independent of the environment.** `SzLogging` is now
  a static interface (a `final` class with only static member functions and
  deleted constructors and destructor) instead of an abstract class reached
  through `SzEnvironment::GetLogging()`: logging is process-global native state
  with one implementation (libSzLogging), so there is no logging object to
  create, keep alive or destroy. It needs no environment and works before the
  environment is built and after `Destroy()`; the environment uses whatever
  logging is configured. Function names are unchanged. Removed with no shim:
  `SzEnvironment::GetLogging()` (and the `SzCoreEnvironment` override),
  `senzing::sdk::core::SzCoreLogging` and its `GetInstance()` singleton (folded
  into `SzLogging`, implemented in `src/core/SzLogging.cpp`);
  `SzEnvironment.hpp` no longer includes `SzLogging.hpp`.
  **Migration:** `env->GetLogging().SetDefaultLogLevel(level)` becomes
  `SzLogging::SetDefaultLogLevel(level)`, `logging.RegisterCallback(..)` becomes
  `SzLogging::RegisterCallback(..)`, and code that includes only
  `SzEnvironment.hpp` adds `#include "senzing/sdk/SzLogging.hpp"`.
  The Senzing 4.5.0 usage rule and registration-lifetime rules are unchanged:
  change sinks only before the first initialization of any subsystem (engine,
  diagnostic, config manager, product) or after `Destroy()`, and declare a registration before the environment (or call
  `Destroy()` first) so it is destroyed after it.
- Tests: `SzCoreLoggingTest` / `SzCoreLoggingEngineTest` are renamed
  `SzLoggingNativeTest` / `SzLoggingEngineTest` (`test/SzLoggingNativeTest.cpp`).
  `TestGetLoggingBeforeInitAndAfterDestroy` is replaced by
  `SzLoggingEngineTest.TestLoggingIndependentOfEnvironment` (delivery with no
  environment, the environment's init keeps the level set outside it,
  registrations outlive `Destroy()` and the environment object), and
  `SzLoggingTest.cpp` checks at compile time that `SzLogging` is final and not
  constructible, copyable, movable or destructible.
- **Logging: the SDK never frees memory native can call into.** Native now
  holds a small permanent SDK shell per callback instead of the callback itself. Destroying a registration, or
  replacing the default callback (by `SetDefaultCallback` or
  `SetDefaultOutput`), deactivates it at once and destroys the `std::function`
  and its captures exactly once, as soon as no invocation runs it. The shell
  (a few dozen bytes) is intentionally leaked: at process exit Senzing 4.5.0
  ignores `SzLogging_unregisterCallback` and never waits for callbacks running
  on other threads.
  The replaced default callback and a registration destroyed inside a callback
  are no longer leaked: their captures are destroyed once idle.

### Fixed

- **Logging: use-after-free on Senzing 4.5.0.** A registration destroyed at
  process exit (at the end of `main()` or in a static destructor) while a
  worker still logged freed the callback that native kept calling: 4.5.0
  ignores unregister once static destruction has started. The same happened on
  any break of the 4.5.0 usage rule. Native may still call the registration
  afterwards; the call is now dropped.
- **Logging: unsynchronized native sink calls.** 4.5.0 locks its sink registry
  only in register/unregister, while `setDefaultCallback` and
  `SzLogging_setDefaultOutput` replace the default sink (`sinks[0]`) and
  `setDefaultFormatter` replaces its formatter with no lock (`setLogLevel`
  only reads the list and sets atomic levels), so two application threads
  calling, e.g., `RegisterCallback` and `SetDefaultCallback` raced. The
  SDK now serializes every call that touches native's sink list (register,
  unregister, `SetDefaultCallback/Output/Format/LogLevel`,
  `GetEffectiveLogLevel`) under one process-wide recursive mutex, re-entered
  rather than deadlocked when native logs into a callback on the thread that
  holds it and that callback calls `SetDefaultLogLevel`.
- **Logging: a file default output the SDK accepted could fail in native.** The
  SDK's pre-check opened the file for append, but native 4.5.0 opens it with
  truncate, so an append-only file (macOS `UF_APPEND`, Linux `chattr +a`)
  passed the check, native kept the old sink, and the old default callback was
  released and went silent without an error. The pre-check now opens in
  native's mode (write, create, truncate) and throws `SzBadInputException`
  before the default output is touched.
- **Logging docs: two more 4.5.0 callback rules.** Do not call `SzLogging`
  while holding a lock your callback also takes (native may log synchronously
  into callbacks during a locked SDK call on a failure path). A default
  callback in the Default format races across logging threads in native 4.5.0
  (unlocked sink, Default formatter caches its timestamp): use Bare, Legacy or
  JSONL for a default callback when more than one thread logs; registered
  callbacks and the stream/file/null outputs are unaffected.
- **Logging docs: the 4.5.0 usage rule.** "Before the first initialization"
  means the first initialization of ANY subsystem the environment exposes
  (`GetEngine()`, `GetDiagnostic()`, `GetConfigManager()`, `GetProduct()`), not
  only the engine and diagnostic. Breaking the rule is undefined behavior inside
  native (it rebuilds its sink list unlocked while logging threads iterate it);
  the SDK keeps its own memory valid but cannot make native safe.
  `SetDefaultLogLevel` / `GetEffectiveLogLevel` are safe while logging threads
  run. A registration destroyed inside a callback still stays registered,
  inactive, for the rest of the process: native formats each record for it and
  it keeps the effective level lowered.
- Tests: `TestDestroyInsideOwnCallbackDeactivatesAndLeaks` is renamed
  `TestDestroyInsideOwnCallbackDeactivatesAndFrees`; the default-callback tests
  now expect the replaced callback to be destroyed. New:
  `TestShellReleaseWhileRunningDefersDestroy`,
  `TestShellConcurrentInvokeAndRelease` (N threads drive the trampoline while
  another releases; run under ASan),
  `TestLevelCallsInsideCallbackUnderSdkLock` and
  `TestDefaultOutputAppendOnlyFileKeepsDefault` (macOS `chflags(UF_APPEND)`).

## [4.5.0-2] - 2026-11-22

SzLogging review fixes (still Senzing 4.5.0 minimum).

### Changed

- **Breaking:** logging value accessors are property-style, named like the C#
  properties they will become (as `SzException::ErrorCode()`), which also avoids
  the Win32 `GetMessage` macro:
  - `SzLogRecord`: `GetLevel` → `Level`, `GetModule` → `Module`,
    `GetThreadHash` → `ThreadHash`, `GetMessage` → `Message`, `GetRawModule` →
    `RawModule`, `GetTimestamp` → `Timestamp`, `GetTimestampNs` →
    `TimestampNs`, `GetThreadID` → `ThreadID`.
  - `SzLogOutput`: `GetOutputType` → `OutputType`, `GetPath` → `Path`
    (`IsAppend` unchanged).
  - `SzLogCallbackOptions`: `GetMinLevel` → `MinLevel`, `GetFormat` → `Format`.
  - `SzLogRegistration`: `GetLevel` → `Level` (`SetLevel` unchanged).
  - `SzLogging` methods (`Get*` / `Set*`, `RegisterCallback`, ...) are unchanged.
- `[[nodiscard]]` on `SzLogRegistration::Level`, `GetDefaultOutput`,
  `GetDefaultFormat`, `GetDefaultLogLevel` and `GetEffectiveLogLevel`.
- The "needs a newer Senzing" error text now reads "requires Senzing >=
  4.5.1/4.6.0 support in this SDK", accurate whichever `libSzLogging.h` the SDK
  is compiled against.

### Added

- `operator<<` for `SzLogRecord` and `SzLogEntry` (streams the message, like
  the Rust SDK's `Display`).

### Fixed

- `RegisterCallback` could leak the callback slot, with the native registration
  left live and no handle, if allocating the handle threw `std::bad_alloc` after
  native accepted the registration. Everything is now allocated before the native
  call.
- Native negative returns map like the Rust SDK (`status_error` /
  `level_from_native`): `-1`/`-2` → `SzBadInputException`, `-3` (process exit
  in progress) → `SzUnrecoverableException`, other → `SzException`.
  `GetEffectiveLogLevel` threw a plain `SzException` for `-3`.
- File output paths reach native as UTF-8 (`path::u8string()`) on every
  platform, and the pre-open check uses the platform's native path encoding
  (`_wfopen` on Windows). Previously `path::string()` used the ANSI code page on
  Windows.
- Docs: a registration declared after the environment is destroyed first at scope
  exit, while the engine may still log (a use-after-free on 4.5.0). Declare it
  before the environment or call `Destroy()` explicitly; the example now does.
  A registration leaked inside a callback keeps the effective level lowered (and
  native formatting for it) for the rest of the process. README/docs use
  block-scope using-declarations instead of `using namespace senzing::sdk;`
  (the C header `libSzLogging.h` declares the same global type names, plus
  `SzLogRecord` from Senzing 4.6.0). The FFI contract notes
  the setters return `int` from the 4.5.1 / 4.6.0 headers (ignored on 4.5.0).
- Tests: the native status mapping; a `SetDefaultLogLevel` before init survives
  engine init (even with `VerboseLogging(true)`); `VerboseLogging(true)` with no
  user configuration yields TRACE; registrations survive `Reinitialize()`; a
  non-ASCII file output path; record/entry streaming.

## [4.5.0-1] - 2026-11-21

SzLogging (designed after sz-rust-sdk 4.5.0); the minimum Senzing version is now 4.5.0.

### Added

- **Minimum Senzing version is now 4.5.0**: the SDK binds the native logging API
  (`libSzLogging.h`, first shipped in Senzing 4.5.0; symbols exported by `libSz`).
  CMake fails at configure time with a clear message if the header is missing.
- `SzLogging` — native logging over libSzLogging, obtained with the new
  `SzEnvironment::GetLogging()` (no native init; also works after `Destroy()`).
  **This API leads the C# SDK**, which has no logging API yet; it ports the Rust
  SDK v4.5.0 design with C#-style PascalCase names (`docs/csharp-sdk-api.md`).
  All state stays native: no SDK registry, dispatch or formatting.
  - `RegisterCallback` returns an RAII `std::unique_ptr<SzLogRegistration>`
    (destruction unregisters; `Unregister()`, `Leak()`); `SetDefaultCallback`;
    `SetDefaultOutput(SzLogOutput)` (stderr, stdout, file, null);
    `SetDefaultFormat`; `SetDefaultLogLevel`; `GetEffectiveLogLevel`.
  - Types `SzLogLevel`, `SzLogFormat` (`ToString`, `ParseSzLogLevel` /
    `ParseSzLogFormat`, `operator<<`, `SzLogLevels` / `SzLogFormats`),
    `SzLogOutput` / `SzLogOutputType`, `SzLogCallbackOptions` (implicit from a
    level; default format `Bare`), `SzLogRecord` (borrowed), `SzLogEntry`
    (owned), `SzLogCallback` (`std::function`), `SzLogCapture`.
  - Callbacks run behind a `noexcept` trampoline: exceptions are caught and
    discarded, never propagated into native code.
  - File output is pre-opened (creating missing parent directories) and throws
    `SzBadInputException` naming the path if it cannot be opened (4.5.0 reports
    no status).
  - Documented (not enforced) Senzing 4.5.0 usage rule: change registrations,
    the default callback, output or format only while no engine threads run
    (before the first init or after `Destroy()`); level set/get is safe at any
    time. Also documented: `VerboseLogging` vs. user configuration, 4.5.0 file
    flushing, and that a replaced default callback / a registration destroyed
    inside a callback are leaked (4.5.0 has no release hook).
  - Needs Senzing >= 4.5.1 / 4.6.0 (final signatures; throw
    `SzConfigurationException` naming the native function until then, marked
    `SZ-FUTURE`): `SzLogRegistration::SetLevel` / `GetLevel`, `GetDefaultOutput`
    / `GetDefaultFormat` / `GetDefaultLogLevel`, `SzLogOutput::AppendFile`,
    `RegisterThreadLocalCallback` / `CaptureThreadLogs` (GDEV-4960), and sink
    changes from inside a callback; `SzLogRecord` timestamp / thread ID are
    `std::nullopt`.
- Tests: `SzLoggingTest` (value types) and `SzCoreLoggingTest` /
  `SzCoreLoggingEngineTest` (real native libSzLogging, including engine
  init/destroy and 4-thread concurrent delivery); four `DISABLED_` tests hold
  the final-shape checks that need Senzing >= 4.5.1 / 4.6.0.
- Example `sz_logging_demo`.
- macOS development builds against the Homebrew `senzingsdk` cask: the
  `RTLD_DEEPBIND` ASan interposer is now Linux-only and CTest sets
  `DYLD_LIBRARY_PATH` on Apple platforms (README recipe).

### Changed

- Versioning: `X.Y.Z` is now the minimum Senzing version (CMake/vcpkg `4.5.0`),
  matching sz-rust-sdk; `-N` remains the C++ SDK revision. This release replaces
  the briefly published `4.3.0-3`.
- CI installs Senzing 4.5.0 (`senzingsdk-runtime` + `senzingsdk-setup`; the
  4.3.x `senzingsdk-tools` pin is no longer needed) and asserts
  `libSzLogging.h` is present.
- The CI job is named `Build & real-engine tests` (no Senzing version), so a
  Senzing bump no longer renames the check the `main` ruleset requires.
- `SzEnvironment` gains the pure virtual `GetLogging()`; out-of-tree
  `SzEnvironment` implementations must add it.

### Fixed

- Linux ASan test wiring: the CTest `ENVIRONMENT` list was split by
  `gtest_discover_tests`, so only `LD_LIBRARY_PATH` reached the tests and the
  `RTLD_DEEPBIND` shim was never preloaded (latent until Senzing 4.5.0, whose
  SQLite plugin load ASan then rejected: 85 tests failed). `ENVIRONMENT` now
  carries only `LD_PRELOAD`; ASan options are compiled into the test binary
  (`test/sz_asan_default_options.cpp`), which also drops `LD_PRELOAD` at startup
  so the `sqlite3` CLI child is not aborted by the ASan runtime (that would
  silently skip every repository-backed suite).

### Documentation

- `CLAUDE.md`: Senzing 4.5.0 minimum, `SzLogging`, macOS cask builds, the Linux ASan test wiring,
  and the sqlite3-CLI repository fixture.

## [4.3.0-2] - 2026-08-28

### Added

- `SzFlags` now provides an `explicit operator int64_t()` (generated by
  `tools/gen_flags.py`) so a flag/flag-set converts to its underlying `int64_t`
  value with an explicit cast, and a "Working with flags" section in the README
  documenting flag combination and conversion ergonomics (#10).
- `add_subdirectory` / `FetchContent` embedding support: `SZ_CPP_SDK_BUILD_TESTS`,
  `SZ_BUILD_EXAMPLES`, and `SZ_CPP_SDK_ENABLE_ASAN` now default ON only when this
  project is the top-level build and default OFF when embedded, and a README
  recipe for consuming the SDK via `add_subdirectory` (#11).

### Fixed

- Corrected 17 mis-scoped `CMAKE_SOURCE_DIR` / `CMAKE_BINARY_DIR` references to
  `CMAKE_CURRENT_SOURCE_DIR` / `CMAKE_CURRENT_BINARY_DIR` so the build behaves
  correctly when embedded in a parent CMake tree (#11).
- SHA-pinned the `actions/upload-pages-artifact` and `actions/deploy-pages`
  GitHub Actions in `docs.yml` (were tag-pinned) so every third-party action is
  hash-pinned with a Dependabot-updatable tag comment.
- Generated `SzFlags.hpp` now forms per-bit masks with an unsigned shift
  (`static_cast<int64_t>(1ULL << index)`) instead of a signed `1LL << index` in
  the flag-reflection helpers, clearing the cppcheck `shiftTooManyBitsSigned`
  portability finding at bit 63 (a signed shift into the sign bit is
  implementation-defined). Bit pattern is unchanged on two's-complement targets;
  no API or value change (#13).

### Documentation

- Documented the `internal://` single-environment-lifetime constraint (#8).
- Clarified that subsystem accessors (`GetEngine`, `GetConfigManager`, etc.)
  return env-owned references bound by reference, invalidated after `Destroy()`
  (#9).

## [4.3.0-1] - 2026-06-29

First tagged release. C++ SDK for Senzing v4, ported 1:1 from the official C#
SDK (`senzing-garage/sz-sdk-csharp@4.3.0`).

### Added

- Initial C++ SDK for Senzing v4. Two-layer design: `senzing::sdk` abstract
  interfaces and `senzing::sdk::core` native-backed implementation over `libSz`.
  Mirrors the C# public API name-for-name (PascalCase); types are idiomatic C++.
- All six subsystems: `SzEnvironment`, `SzEngine`, `SzConfig`, `SzConfigManager`,
  `SzProduct`, `SzDiagnostic`, plus the full `SzException` hierarchy.
- Flags **runtime API** generated from `szflags.json` (no hardcoded data):
  `SzFlagUsageGroup`, per-group `*AllFlags` aggregates, and `SzFlags` static
  methods `GetFlags` / `GetFlagsByName` / `GetNamesByFlag` / `GetGroups` /
  `FlagsToString` (+ group overload) / `FlagsToLong`. Error→exception mapping is
  also generated (from `szerrors.json`).
- `SzEnvironment` per-process singleton enforcement with `GetActiveInstance()`,
  and builder normalization (blank → default, non-blank trimmed) matching C#.
- **C#-parity test suite: 207 tests** running against the real engine via a local
  SQLite repository fixture (no mocks), on a C#-faithful `AbstractTest` harness
  (shared per-suite repo, `ValidateJsonDataMap`, `SzRecord` builder). Every C#
  test class is ported, or documented in `test/PARITY_NOTES.md` as a
  C#-language-ism with no public C++ analog. Clean `-Wall -Wextra -Wpedantic`
  build with AddressSanitizer.
- Runnable examples: scenario programs plus per-subsystem demos mirroring the C#
  `Senzing.Sdk.Demo` project (product/config/config-manager/diagnostic/engine).
- **Doxygen API reference deployed to GitHub Pages** (`docs/Doxyfile`,
  `doxygen-awesome-css` theme, `.github/workflows/docs.yml`).
- CMake install + `find_package(SzCppSdk)` export (target `SzCppSdk::sz_cpp_sdk`);
  nlohmann/json and doxygen-awesome-css vendored as pinned submodules.
- GitHub Actions CI building and running the real-engine suite against Senzing
  4.3.x; Dependabot with a 21-day cooldown for GitHub Actions.
- Contract docs (`docs/`) extracted from the C# source and the native headers.

### Notes

- Verified to build and pass all tests against both Senzing 4.4.0 and 4.3.2; the
  public API is identical across those versions. CI (real-engine suite) and the
  Docs/Pages deploy are both green on GitHub Actions.
