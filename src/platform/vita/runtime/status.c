#include "runtime.h"

const char *gr_status_name(gr_status status)
{
    switch (status) {
    case GR_OK:
        return "ok";
    case GR_E_INVALID_ARG:
        return "invalid-arg";
    case GR_E_ASSET_MISSING:
        return "asset-missing";
    case GR_E_ASSET_TRUNCATED:
        return "asset-truncated";
    case GR_E_ASSET_OVERLARGE:
        return "asset-overlarge";
    case GR_E_ASSET_IO:
        return "asset-io-error";
    case GR_E_OUT_OF_MEMORY:
        return "out-of-memory";
    case GR_E_HASH_MISMATCH:
        return "hash-mismatch";
    case GR_E_MAP_WRAP:
        return "map-address-wrap";
    case GR_E_MAP_UNMAPPED:
        return "map-unmapped";
    case GR_E_MAP_OVERLAP:
        return "map-overlap";
    case GR_E_MAP_INVALID:
        return "map-invalid";
    case GR_E_BACKEND_NOT_IMPLEMENTED:
        return "backend-not-implemented";
    case GR_E_HLE_UNIMPLEMENTED:
        return "hle-unimplemented";
    case GR_E_LOG_UNAVAILABLE:
        return "log-unavailable";
    default:
        return "unknown-status";
    }
}
