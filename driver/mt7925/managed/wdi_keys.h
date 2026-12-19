/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#pragma once
#include "../station_keys.h"

typedef struct MT_WDI_KEYS {
    mt_station_key_change keys[MT_STATION_KEY_ROLES];
    UINT32 count;
} MT_WDI_KEYS;

NTSTATUS MtWdiCipherKeys(MT_WDI_KEYS *,const uint8_t bssid[6],UINT32 peer_version,
    BOOLEAN install,const uint8_t *tlvs,UINT32 bytes);
