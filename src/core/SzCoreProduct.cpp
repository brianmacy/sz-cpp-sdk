// SzCoreProduct.cpp -- native-backed SzProduct implementation.
#include "senzing/sdk/core/SzCoreProduct.hpp"

#include "native_ffi.hpp"
#include "senzing/sdk/core/SzCoreEnvironment.hpp"
#include "sz_helpers.hpp"

namespace senzing::sdk::core {

SzCoreProduct::SzCoreProduct(SzCoreEnvironment& env) : env_(env) {
    // The product calls are process-level: the environment initialized the
    // native environment before constructing the product.
}

std::string SzCoreProduct::GetLicense() {
    env_.EnsureEnvironment();
    return TakeResult(SzProduct_getLicense_V5());
}

std::string SzCoreProduct::GetVersion() {
    env_.EnsureEnvironment();
    return TakeResult(SzProduct_getVersion_V5());
}

void SzCoreProduct::Destroy() {
    std::lock_guard<std::mutex> guard(monitor_);
    destroyed_ = true;
}

bool SzCoreProduct::IsDestroyed() {
    std::lock_guard<std::mutex> guard(monitor_);
    return destroyed_;
}

}  // namespace senzing::sdk::core
