/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef MT7925_STATION_JOIN_H
#define MT7925_STATION_JOIN_H
#include "core.h"

#define MT_STATION_REQUEST_BYTES 96u
#define MT_STATION_RESPONSE_BYTES 2304u

enum mt_station_phase {
    MT_STATION_IDLE=0, MT_STATION_AUTH_READY, MT_STATION_AUTH_SENT,
    MT_STATION_ASSOC_READY, MT_STATION_ASSOC_SENT, MT_STATION_ASSOCIATED, MT_STATION_REFUSED
};

typedef struct mt_station_join {
    uint8_t local[6], bssid[6], ssid[32], rates[8];
    uint8_t ssid_bytes, rate_count, rate_table, dtim;
    uint16_t beacon_interval, aid, status, response_bytes;
    uint16_t request_bytes;
    uint32_t phase, channel;
    uint8_t request[MT_STATION_REQUEST_BYTES], response[MT_STATION_RESPONSE_BYTES];
} mt_station_join;

/* WPA2-Personal with CCMP is an explicit selection by the caller. The beacon
 * is the complete fixed fields and IEs, without the 24-byte 802.11 header.
 * This exchange cannot authorize the WPA2 port or install keys. */
MT_API int mt_station_join_prepare(mt_station_join *,const uint8_t local[6],const uint8_t bssid[6],
    const uint8_t *ssid,uint32_t ssid_bytes,uint32_t channel,const uint8_t *beacon,uint32_t beacon_bytes);
MT_API uint32_t mt_station_join_request(const mt_station_join *,uint16_t sequence,uint8_t *,uint32_t);
MT_API void mt_station_join_sent(mt_station_join *,const uint8_t *,uint32_t);
/* Accept only the intended reply from the selected AP, at the expected stage.
 * Returns nonzero for a response owned by the station, including an AP refusal. */
MT_API int mt_station_join_observe(mt_station_join *,const uint8_t *record,uint32_t bytes);
#endif
