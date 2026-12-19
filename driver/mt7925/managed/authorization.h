/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef MT7925_STATION_AUTHORIZATION_H
#define MT7925_STATION_AUTHORIZATION_H
#include <stdint.h>

#define MT_STATION_QUERY 0x811
#define MT_STATION_OBSERVE 0x812
#define MT_STATION_OBSERVATION_VERSION 1u
#define MT_STATION_AUTHORIZED 1u

typedef struct mt_station_status {
    uint32_t version,flags;
    uint64_t luid,generation;
} mt_station_status;

typedef struct mt_station_observation {
    uint32_t version,ssid_size;
    uint64_t luid,generation;
    uint8_t bssid[6],reserved[2],ssid[32];
} mt_station_observation;

/* Only the elevated WLAN helper receives the exact interface LUID. BSSID
 * and SSID are supplied by WLAN AutoConfig after its normal privacy check. */
static inline int mt_station_observation_matches(const mt_station_status *current,
    const mt_station_observation *observed,const uint8_t *bssid,const uint8_t *ssid,uint32_t ssid_size) {
    uint32_t i;
    if (observed->version!=MT_STATION_OBSERVATION_VERSION || observed->reserved[0] || observed->reserved[1] ||
        !observed->luid || observed->luid!=current->luid ||
        !observed->generation || observed->generation!=current->generation ||
        !ssid_size || ssid_size>sizeof(observed->ssid) || ssid_size!=observed->ssid_size) return 0;
    for (i=0;i<6;++i) if (observed->bssid[i]!=bssid[i]) return 0;
    for (i=0;i<ssid_size;++i) if (observed->ssid[i]!=ssid[i]) return 0;
    return 1;
}
#endif
