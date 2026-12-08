// native_ffi.hpp -- single include point for the vendor native ABI.
//
// Per docs/native-ffi-contract.md we bind the Senzing-shipped C headers
// directly (compiled with -I/opt/senzing/er/sdk/c) rather than hand-declaring
// externs. The SDK runs on the v5 session-handle C API: the environment
// (libSzEnvironment.h: process-wide init/destroy + this thread's last
// exception), one session (libSzSession.h), the engine and config manager
// (libSzEngine.h, libSzConfigManager.h: session handle first), and the
// process-level config, diagnostic and product forms (libSzConfig.h /
// libSzDiagnostic.h / libSzProduct.h), the error categories (libSzError.h) and
// the SzLogging_* logging API (libSzLogging.h).
// The result structs and SzHelper_free come from the helper header. All are
// `extern "C"`-wrapped.
#ifndef SENZING_SDK_CORE_NATIVE_FFI_HPP
#define SENZING_SDK_CORE_NATIVE_FFI_HPP

#include "szhelpers/SzLang_helpers.h"

#include "libSzEnvironment.h"
#include "libSzSession.h"
#include "libSzEngine.h"
#include "libSzConfigManager.h"
#include "libSzConfig.h"
#include "libSzDiagnostic.h"
#include "libSzProduct.h"
#include "libSzError.h"
#include "libSzLogging.h"

extern "C" {
// The SDK takes ONE settings document (runtime and session groups together, as
// SzEnvironmentBuilder::Settings always has) and splits it by the engine's own
// rules: {"RUNTIME":{...},"SESSION":{...}}. libSzPrivate.h, which declares it,
// is not shipped, so the binding declares the one export it uses (identical to
// the libSzPrivate.h declaration).
struct SzStringResult Szinternal_splitSettings(const char* settings);
}

#endif  // SENZING_SDK_CORE_NATIVE_FFI_HPP
