# sz-cpp-sdk

[![CI](https://github.com/brianmacy/sz-cpp-sdk/actions/workflows/ci.yml/badge.svg)](https://github.com/brianmacy/sz-cpp-sdk/actions/workflows/ci.yml)

A C++ SDK for [Senzing](https://senzing.com) v4 entity resolution, patterned
after the official C# SDK (`senzing-garage/sz-sdk-csharp`). Type and method names
mirror the C# SDK character-for-character (PascalCase) while the types are native
C++ (`std::string`, `int64_t`, `std::set`, RAII).

The SDK is a thin, idiomatic C++ layer over the native Senzing engine
(`libSz.so`). All entity-resolution work is performed by the native engine; this
library binds its stable C ABI and presents the C# SDK's object model.

> Licensed under Apache-2.0. This SDK requires a separate Senzing installation,
> which has its own license terms.

## Two-layer architecture

- **`senzing::sdk`** — the abstract public API: interfaces (`SzEnvironment`,
  `SzEngine`, `SzProduct`, `SzConfig`, `SzConfigManager`, `SzDiagnostic`), the
  exception hierarchy (`SzException` and subclasses), and the flag constants in
  `SzFlags.hpp`. Headers live under `include/senzing/sdk/`.
- **`senzing::sdk::core`** — the native-backed implementation over `libSz`
  (`SzCoreEnvironment`, `SzCoreEngine`, ...). `SzCoreEnvironment` is the factory
  and lifecycle owner: it builds via a fluent builder, lazily creates and caches
  one instance of each subsystem (guarded by a mutex), and returns non-owning
  references that are invalid after `Destroy()`. Headers live under
  `include/senzing/sdk/core/`.

`SzFlags.hpp` is generated at build time from the installed `szflags.json`, and
the native error-code → exception mapping asks libSz at runtime for each code's
category (`SzError_getCategory`) and each category's parent
(`SzError_getCategories`, `libSzError.h`), so no flag or error data is
hardcoded: a category the engine adds later maps to its nearest ancestor's
exception class.

## Prerequisites

- **Senzing v5** (a G2 V5 build: the `SzEnvironment_*` / `SzSession_*` C API
  and the v5 `libSzLogging.h`) installed at `/opt/senzing` (the engine, native
  headers, and data files); configuration fails with a clear message if
  `libSzLogging.h` is missing. The build expects:
  - native C headers (including `libSzLogging.h`) at `/opt/senzing/er/sdk/c`
  - the native library at `/opt/senzing/er/lib/libSz.so`
  - `szflags.json` at `/opt/senzing/er/sdk/`
  These paths are overridable via the `SZ_NATIVE_ROOT` / `SZ_NATIVE_*` CMake
  cache variables.
- A C++20 compiler (g++ 13+ / clang), CMake 3.20+, Ninja, and Python 3 (used by
  the code generators).
- The native library must be on the loader path at runtime:
  `LD_LIBRARY_PATH=/opt/senzing/er/lib`.

## Building

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
LD_LIBRARY_PATH=/opt/senzing/er/lib ctest --test-dir build
```

The test suite runs against the real native engine (no mocks); it provisions a
fresh local SQLite repository per test from the shipped schema template.

On macOS with the Homebrew `senzingsdk` cask, point the cache variables at the
cask layout; CTest then sets `DYLD_LIBRARY_PATH` (the `RTLD_DEEPBIND` ASan shim is
Linux-only and not needed there):

```bash
R=/opt/homebrew/opt/senzing
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug \
      -DSZ_NATIVE_ROOT=$R/er -DSZ_NATIVE_LIB=$R/er/lib/libSz.dylib \
      -DSZ_SUPPORT_PATH=$R/data -DSZ_CONFIG_PATH=$R/er/etc
cmake --build build && ctest --test-dir build
```

### Useful CMake options

| Option | Default | Effect |
|---|---|---|
| `SZ_CPP_SDK_BUILD_TESTS` | top-level | Build the GoogleTest suite (fetched via `FetchContent`). |
| `SZ_BUILD_EXAMPLES` | top-level | Build the example programs under `examples/`. |
| `SZ_CPP_SDK_ENABLE_ASAN` | top-level | Build with AddressSanitizer (dev default). |

The three defaults above are **`ON` for a standalone (top-level) build and `OFF`
when the SDK is embedded** via `add_subdirectory`/`FetchContent`, so an embedding
parent isn't forced to build the test suite (or fetch a second GoogleTest), the
examples, or ASan. Override any of them explicitly with `-D…=ON/OFF`.

## Repository settings

The engine is configured by a settings JSON string passed to the builder's
`.Settings(...)`. Applications and the bundled examples read it from the
`SENZING_ENGINE_CONFIGURATION_JSON` environment variable. For a local SQLite
repository the shape is:

```json
{
  "PIPELINE": {
    "CONFIGPATH":   "/etc/opt/senzing",
    "RESOURCEPATH": "/opt/senzing/er/resources",
    "SUPPORTPATH":  "/opt/senzing/data"
  },
  "SQL": { "CONNECTION": "sqlite3://na:na@/absolute/path/to/G2C.db" }
}
```

See [`examples/README.md`](examples/README.md) for the full local-repo setup
(copying the `G2C.db` template and bootstrapping a default configuration).

## Minimal usage

```cpp
#include <cstdlib>
#include <iostream>
#include "senzing/sdk/SzException.hpp"
#include "senzing/sdk/core/SzCoreEnvironment.hpp"

int main() {
    using senzing::sdk::SzException;
    using senzing::sdk::core::SzCoreEnvironment;
    auto env = SzCoreEnvironment::NewBuilder()
                   .InstanceName("my-app")
                   .Settings(std::getenv("SENZING_ENGINE_CONFIGURATION_JSON"))
                   .Build();
    try {
        std::cout << env->GetProduct().GetVersion() << "\n";
    } catch (const SzException& e) {
        std::cerr << "Senzing error: " << e.what() << "\n";
    }
    env->Destroy();  // release the environment and its subsystems
    return 0;
}
```

Run with `LD_LIBRARY_PATH=/opt/senzing/er/lib`. The runnable example programs
(load, search, get/why/how, export) are in [`examples/`](examples/).

> **Bind subsystem accessors by reference.** `GetEngine()`, `GetProduct()`,
> `GetConfigManager()`, and `GetDiagnostic()` return references to *abstract*
> interface types, so `auto engine = env->GetEngine();` (or
> `SzEngine engine = env->GetEngine();`) will **not** compile. Use `auto&` /
> `SzEngine&`. The environment owns these objects; the reference is valid only
> until `Destroy()`.
>
> ```cpp
> SzEngine& engine = env->GetEngine();   // reference — NOT `auto engine = ...`
> ```

## Working with flags

Flags are a strongly-typed `SzFlags` bitmask (mirroring the C# `SzFlag`), **not**
a raw integer. Every engine method defaults its flags argument to the right
`Sz<Method>DefaultFlags`, so the common case needs nothing:

```cpp
engine.GetEntity(dataSource, recordId);            // uses SzGetEntityDefaultFlags
engine.AddRecord(ds, id, json, SzWithInfo);        // one named flag
engine.GetEntity(ds, id, SzEntityIncludeRecordData // combine with '|'
                         | SzEntityIncludeEntityName);
engine.GetEntity(ds, id, SzNoFlags);               // explicit "no flags" (not 0)
```

- **"No flags"** is `SzNoFlags` — a raw `0` will not compile.
- **"All flags"** for a usage group has a named constant: `SzEntityAllFlags`,
  `SzExportAllFlags`, `SzSearchAllFlags`, etc. (one per group). For a raw
  all-bits value, `~SzNoFlags` spells it in one token.
- **Interop with a raw `int64_t`** (e.g. migrating a suite that stores flag
  values as integers): construct with `SzFlags{rawValue}` going in, and read the
  raw value back with `.Value()` (or `static_cast<int64_t>(flags)`):

  ```cpp
  int64_t raw = /* ... */;
  std::string e = engine.GetEntity(ds, id, SzFlags{raw});   // wrap on the way in
  int64_t back = engine./*...*/ , someFlags.Value();        // unwrap on the way out
  ```

Both boundaries are **explicit by design**: `SzFlags` has no implicit conversion
to or from an integer, so a stray integer can never silently land in a flags
argument (several engine methods take `int64_t` parameters right next to the
flags argument), and a flags value can never silently drift into integer
arithmetic. This deliberate friction is a type-safety guarantee, not an
oversight.

## Native logging (`SzLogging`)

`SzLogging` is a static interface over Senzing's native logging
(`libSzLogging`): register callbacks, set the default output
(stderr, stdout, file, null, or a default callback), format and level. Logging
is process-global native state, independent of every environment: there is no
logging object to create, keep alive or destroy, it needs no environment
initialization, and it works before the environment is built and after
`Destroy()`. The environment uses whatever logging is configured.
**This API leads the C# SDK** (which has no logging API yet); the design follows
the Rust SDK (v5) and the names are its C#-style spelling (see
[`docs/csharp-sdk-api.md`](docs/csharp-sdk-api.md#szlogging--this-api-leads-c-no-c-equivalent-yet)).

```cpp
// Inside a function (or your own namespace): using-declarations, not
// `using namespace senzing::sdk;`. The native C header libSzLogging.h declares
// global SzLogLevel / SzLogFormat / SzLogOutputType / SzLogRecord; in code that includes both, a using-directive (or a
// using-declaration at global scope) makes those names ambiguous.
using senzing::sdk::SzLogging;
using senzing::sdk::SzLogLevel;
using senzing::sdk::SzLogOutput;
using senzing::sdk::SzLogRecord;
using senzing::sdk::SzLogRegistration;

SzLogging::SetDefaultOutput(SzLogOutput::Null()); // no environment needed
auto registration = SzLogging::RegisterCallback(  // RAII: destroying it unregisters
    SzLogLevel::Info,                             // options default to the Bare format
    [](const SzLogRecord& r) {                    // may run concurrently on many threads
        std::cerr << r.Level() << " " << r.Module() << ": " << r << "\n";  // << r: the message
    });
auto env = senzing::sdk::core::SzCoreEnvironment::NewBuilder()/* ... */.Build();
auto& engine = env->GetEngine();                  // initialization messages are captured
// ... use the engine; SzLogging::SetDefaultLogLevel(...) is safe at any time ...
registration.reset();                             // safe at any time, env running or not
env->Destroy();
SzLogging::SetDefaultOutput(SzLogOutput::Stderr()); // also safe at any time
```

`SzLogRecord`, `SzLogOutput`, `SzLogCallbackOptions` and `SzLogRegistration`
expose property-style accessors named like the C# properties they will become
(`Level()`, `Module()`, `ThreadHash()`, `Message()`, `Timestamp()`, `ThreadID()`,
`Session()`, `OutputType()`, `Path()`, `IsAppend()`, `MinLevel()`, `Format()`), as
`SzException::ErrorCode()` does; `SzLogging`'s own `Get*`/`Set*` functions
stay functions (static members: `SzLogging::SetDefaultLogLevel(...)`).

- **All state is native.** Each registration is its own native registration;
  the SDK keeps no registry, dispatcher or formatter.
- **Concurrency (the v5 native contract)**: every `SzLogging` function may be
  called at any time, from any thread, also while an environment is running
  and logging (`libSzLogging.h`: "Every function in this API may be called at
  any time from any thread"), including from inside a callback; there is no
  ordering requirement between logging, registrations and the environment.
  One `SzLogRegistration` object is not synchronized.
- **Callbacks** run synchronously on the logging thread: keep them fast, never
  call back into the engine, and note that exceptions they throw are caught and
  discarded at the native boundary. Do not destroy the environment from a
  callback (native refuses it there, SENZ9820).
- **Records** carry the UTC `Timestamp()`, the OS `ThreadID()` and the
  `Session()` the line was logged for (`std::nullopt` for a process-level line).
- **File output**: `SzLogOutput::File(path)` truncates, `AppendFile(path)`
  appends; native creates missing parent directories, and a file it cannot open
  throws `SzBadInputException` naming the path (the previous output is kept).
  It is flushed when the output is replaced, at `Destroy()`, and at exit.
  `SetDefaultOutput` keeps the default level and format.
- **Registration lifetime** (the v5 release hook): native destroys each
  callback exactly once, when it is removed and no invocation is in flight.
  Destroying a registration outside any callback waits for invocations in
  flight and destroys the callback before it returns; inside a callback it
  returns at once and native destroys the callback when the last invocation
  returns. A replaced default callback is destroyed the same way.
  Registrations survive `Destroy()` and `Reinitialize()`;
  `SzLogRegistration::SetLevel` changes a registration's level in place.
- **Errors**: a negative native level/status maps like the Rust SDK: `-1`/`-2`
  → `SzBadInputException`, `-3` (process exit in progress) →
  `SzUnrecoverableException`, anything else → `SzException`.

The full rules are documented at the top of `include/senzing/sdk/SzLogging.hpp`;
`examples/sz_logging_demo.cpp` is a runnable walkthrough.

## Consuming the SDK

### `add_subdirectory`

Vendor the source tree (or a submodule) and add it:

```cmake
add_subdirectory(third_party/sz-cpp-sdk)
target_link_libraries(my_app PRIVATE SzCppSdk::sz_cpp_sdk)
```

When embedded this way the SDK detects it is not the top-level project, so its
test suite, examples, and ASan default **off** — it contributes just the
`SzCppSdk::sz_cpp_sdk` library (and its `SzFlags.hpp`/error-map codegen) to your
build. Re-enable any of them with `-DSZ_CPP_SDK_BUILD_TESTS=ON`, etc.

**Embedding against an in-tree Senzing engine.** A monorepo that builds its own
copy of the engine can bind the SDK to those in-tree artifacts instead of an
installed `/opt/senzing`, by pointing the (cache-overridable) `SZ_NATIVE_*`
variables at them *before* `add_subdirectory`:

```cmake
set(SZ_NATIVE_INCLUDE "${MY_ENGINE_DIR}/sdk/c"            CACHE PATH "" FORCE)
set(SZ_NATIVE_LIB     "$<TARGET_FILE:my_libSz>"           CACHE FILEPATH "" FORCE)
set(SZ_FLAGS_JSON     "${MY_ENGINE_DIR}/sdk/szflags.json" CACHE FILEPATH "" FORCE)
add_subdirectory(third_party/sz-cpp-sdk)
```

The flag constants are regenerated from *your* `szflags.json`, and the error
categories come from *your* libSz at runtime, so the SDK stays in lockstep with
the engine you built. Reuse
the `sz_cpp_sdk` target and its codegen directly rather than re-implementing them.

### `FetchContent`

```cmake
include(FetchContent)
FetchContent_Declare(
    SzCppSdk
    GIT_REPOSITORY https://github.com/senzing-garage/sz-cpp-sdk.git
    GIT_TAG <tag>)
FetchContent_MakeAvailable(SzCppSdk)
target_link_libraries(my_app PRIVATE SzCppSdk::sz_cpp_sdk)
```

### `find_package` (installed)

Install the SDK, then consume it via the exported package config:

```bash
cmake --install build --prefix /your/prefix
```

```cmake
find_package(SzCppSdk REQUIRED)
target_link_libraries(my_app PRIVATE SzCppSdk::sz_cpp_sdk)
```

```bash
cmake -S . -B build -DCMAKE_PREFIX_PATH=/your/prefix
```

The install ships the public headers (including the generated `SzFlags.hpp`),
the static library, and `SzCppSdkConfig.cmake` + version file exporting the
`SzCppSdk::sz_cpp_sdk` target. The native `libSz` link requirement is carried on
the target by absolute path, so a consuming machine needs the matching Senzing
installation present.

## Documentation

- [`docs/csharp-sdk-api.md`](docs/csharp-sdk-api.md) — the C# public API surface
  this SDK mirrors (the port contract).
- [`docs/native-ffi-contract.md`](docs/native-ffi-contract.md) — the native
  `libSz` C ABI the core layer binds (including the `SzLogging_*` logging API).
- [`examples/README.md`](examples/README.md) — how to run the example programs.
