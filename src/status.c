#include "bzon.h"

#define STR_(x) #x
#define STR(x) STR_(x)

const char *bzon_version(void) {
    return STR(BZON_VERSION_MAJOR) "." STR(BZON_VERSION_MINOR) "." STR(BZON_VERSION_PATCH)
           BZON_VERSION_PRERELEASE;
}

const char *bzon_status_str(bzon_status s) {
    switch (s) {
    case BZON_OK:                 return "ok";
    case BZON_E_NOMEM:            return "out of memory";
    case BZON_E_ARG:              return "invalid argument";
    case BZON_E_ALMANAC:          return "invalid almanac";
    case BZON_E_ALMANAC_MISMATCH: return "almanac does not match container";
    case BZON_E_FORMAT:           return "malformed container";
    case BZON_E_VERSION:          return "unsupported format version or flags";
    case BZON_E_UNSUPPORTED:      return "unsupported feature";
    case BZON_E_TYPE:             return "type mismatch";
    case BZON_E_RANGE:            return "value out of range";
    case BZON_E_NOT_FOUND:        return "not found";
    case BZON_E_LIMIT:            return "limit exceeded";
    case BZON_E_JSON:             return "JSON syntax error";
    case BZON_E_ZLIB:             return "zlib error";
    case BZON_E_CHECKSUM:         return "checksum mismatch";
    case BZON_E_COMPRESSED:       return "value is compressed";
    }
    return "unknown status";
}
