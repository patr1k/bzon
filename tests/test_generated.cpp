// Generated almanac headers (bzonc), used from C++.
#include "alm_employees.h"
#include "alm_scene_split.h"
#include "alm_bios.h"
#include "alm_shared.h"

#include <cstdint>
#include <cstdio>

static_assert(ALM_SCENE_SPLIT_ID == 0x6d93u, "almanac ID");
static_assert(ALM_SCENE_SPLIT_KEY_NODE_CHILDREN == 4u, "key id");
static_assert(ALM_EMPLOYEES_STATUS_COMPLETED == 2, "enum value");
static_assert(ALM_BIOS_LANGUAGE_ISIZULU == 9, "enum value");
static_assert(alignof(decltype(alm_employees_bzal)) >= 1, "array");

int main() {
    bzon_almanac *a = nullptr, *b = nullptr, *c = nullptr;
    bool ok = alm_employees_load(&a) == BZON_OK && alm_scene_split_load(&b) == BZON_OK &&
              alm_shared_load(&c) == BZON_OK &&
              bzon_almanac_id(a) == ALM_EMPLOYEES_ID && bzon_almanac_id(b) == ALM_SCENE_SPLIT_ID &&
              reinterpret_cast<std::uintptr_t>(&alm_employees_bzal[0]) % 8 == 0;
    alm_employees_status s = ALM_EMPLOYEES_STATUS_PENDING;
    ok = ok && s == 0;
    bzon_almanac_free(a);
    bzon_almanac_free(b);
    bzon_almanac_free(c);
    std::printf(ok ? "ok   generated headers (C++)\n" : "FAIL generated headers (C++)\n");
    return ok ? 0 : 1;
}
