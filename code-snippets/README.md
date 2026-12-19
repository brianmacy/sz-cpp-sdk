# sz-cpp-sdk Code Snippets

Small, focused C++ programs, one per Senzing SDK task, using the `senzing::sdk`
API. They port the [sz-rust-sdk code snippets](https://github.com/brianmacy/sz-rust-sdk/tree/main/code-snippets)
one for one: the same category directories and the same file names, with
`.cpp` in place of `.rs`.

## Snippet design

- **One file, one program.** Every snippet is a single `.cpp` file with one
  `main`, readable top to bottom. It shares no header with the others, so any
  file can be copied out and used as a starting point on its own.
- **Same setup in every file.** A short block at the top of each file reads the
  repository settings from `SENZING_ENGINE_CONFIGURATION_JSON` or, when it is not
  set, uses an in-memory repository (`"CONNECTION": "internal://na:na@"`,
  Senzing 4.3+) over the detected install paths (Homebrew cask, then
  `/opt/senzing`). It builds the environment with
  `SzCoreEnvironment::NewBuilder()` and registers a default configuration if
  the repository has none. The environment is a `std::unique_ptr` whose
  destructor calls `Destroy()`.
- **The `TEST` data source** from the default configuration is used wherever
  possible, so no data source setup is needed.
- **JSON responses** are read with [nlohmann/json](https://github.com/nlohmann/json)
  (the repository's `third_party/nlohmann_json` submodule) where a snippet
  needs fields from them.

## Building and running

The snippets are built by default in a standalone build (CMake option
`SZ_BUILD_SNIPPETS`, OFF when the SDK is embedded in another project). Each
builds to `build/code-snippets/<category>/<name>`.

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug   # see the top-level README for macOS
cmake --build build

# Run one (in-memory repository; no database needed):
LD_LIBRARY_PATH=/opt/senzing/er/lib ./build/code-snippets/loading/load_records

# Run them all as CTests:
ctest --test-dir build -L snippets --output-on-failure
```

On macOS use `DYLD_LIBRARY_PATH=/opt/homebrew/opt/senzing/er/lib`. To run a
snippet against your own repository, export `SENZING_ENGINE_CONFIGURATION_JSON`
first (see `examples/README.md`). For ASan builds on Linux, use the
`LD_PRELOAD` recipe in `examples/README.md`; the CTest entries set it up
themselves.

The three continuous redo snippets stop after a 5-second demo limit
(`kMaxRuntime`) as well as on Ctrl+C; remove the limit for a real service.

## Snippets

### Configuration

| Snippet | What it shows |
|---|---|
| `configuration/init_default_config.cpp` | Create a configuration and make it the default with `SetDefaultConfig`, then `Reinitialize`. Leaves a repository that already has a default unchanged. |
| `configuration/register_data_sources.cpp` | `RegisterDataSource` on a copy of the default configuration, `RegisterConfig` + `ReplaceDefaultConfigID` (retried on a concurrent change), `Reinitialize`. |

### Deleting

| Snippet | What it shows |
|---|---|
| `deleting/delete_records.cpp` | `DeleteRecord`, then `SzNotFoundException` from `GetRecord`. |
| `deleting/delete_via_loop.cpp` | Batch deletion with progress reporting and a bounded retry on `SzRetryableException`. |

### Error handling

| Snippet | What it shows |
|---|---|
| `error_handling/error_inspection.cpp` | The `SzException` hierarchy, `ErrorCode()`, and finding a Senzing error inside a `std::nested_exception` chain. |
| `error_handling/retry_with_backoff.cpp` | Retry `SzRetryableException` with bounded exponential backoff; skip `SzBadInputException`. |

### Information

| Snippet | What it shows |
|---|---|
| `information/database_demo.cpp` | `GetRepositoryInfo`, `CheckRepositoryPerformance`, `GetFeature`, active and default configuration IDs. |
| `information/get_license.cpp` | `SzProduct::GetLicense` (raw and selected fields) and `GetVersion`. |
| `information/get_version.cpp` | `SzProduct::GetVersion`. |

### Initialization

| Snippet | What it shows |
|---|---|
| `initialization/engine_priming.cpp` | `PrimeEngine`, timed. |
| `initialization/environment_and_hubs.cpp` | Build the environment and get `SzProduct`, `SzConfigManager`, `SzDiagnostic`, `SzEngine`; `Destroy` / `IsDestroyed`. |
| `initialization/lifecycle_patterns.cpp` | RAII vs explicit `Destroy()`; one active environment per process; `SzEnvironmentDestroyedException` after `Destroy()`. |
| `initialization/purge_repository.cpp` | `PurgeRepository` behind a confirmation prompt (`--auto-confirm` skips it). |

### Loading

| Snippet | What it shows |
|---|---|
| `loading/load_records.cpp` | `AddRecord` for a few records. |
| `loading/load_via_loop.cpp` | Load a JSON-lines file (or generated records) in a loop; failed lines go to a retry file. |
| `loading/load_via_loop_threadpool.cpp` | Concurrent loading: worker `std::thread`s sharing one engine, fed by a bounded queue. |

### Logging

| Snippet | What it shows |
|---|---|
| `logging/log_callback.cpp` | Receive Senzing log messages with `SzLogging::RegisterCallback` (Senzing 4.5.0+). |

### Redo

| Snippet | What it shows |
|---|---|
| `redo/load_with_redo_via_loop.cpp` | Load records, then drain the redo queue with `GetRedoRecord` / `ProcessRedoRecord`. |
| `redo/redo_continuous.cpp` | A polling redo service loop with graceful Ctrl+C shutdown. Retries retryable errors and sets failed redo records aside in `failed_redo.jsonl`. |
| `redo/redo_continuous_via_futures.cpp` | The redo service loop with `ProcessRedoRecord` run concurrently as `std::async` futures, with the same retry and set-aside handling. |
| `redo/redo_with_info_continuous.cpp` | The redo service loop with `SzWithInfo`, reporting the affected entities, with the same retry and set-aside handling. |

### Searching

| Snippet | What it shows |
|---|---|
| `searching/search_records.cpp` | `SearchByAttributes` and reading `RESOLVED_ENTITIES`. |
| `searching/search_threadpool.cpp` | Concurrent searches on worker threads sharing one engine, with timing statistics. |
| `searching/why_search.cpp` | `WhySearch` for each search result: why key, rule, feature scores. |

### Stewardship

| Snippet | What it shows |
|---|---|
| `stewardship/force_resolve.cpp` | Force two records together with `TRUSTED_ID_NUMBER` / `TRUSTED_ID_TYPE` `FORCE_RESOLVE`. |
| `stewardship/force_unresolve.cpp` | Force two records apart with `TRUSTED_ID_TYPE` `FORCE_UNRESOLVE`. |

**Total: 26 snippets.**
