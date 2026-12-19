/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef MT7925_STATION_KEYS_H
#define MT7925_STATION_KEYS_H
#include "core.h"

#define MT_STATION_KEY_TAG 0x27u
#define MT_STATION_KEY_REQUEST_BYTES 76u
#define MT_STATION_CCMP_BYTES 16u
#define MT_STATION_PN_MAX 0xffffffffffffULL
#define MT_STATION_TIDS 16u
#define MT_STATION_NON_QOS MT_STATION_TIDS
#define MT_STATION_RX_QUEUES (MT_STATION_TIDS+1u)

enum mt_station_key_kind { MT_STATION_PAIRWISE, MT_STATION_GROUP, MT_STATION_KEY_ROLES };

typedef struct mt_station_key_change {
    uint64_t receive_pn;
    uint8_t key[MT_STATION_CCMP_BYTES];
    uint8_t kind,id;
} mt_station_key_change;

typedef struct mt_station_key {
    uint64_t receive_pn[MT_STATION_RX_QUEUES];
    uint8_t key[MT_STATION_CCMP_BYTES];
    uint8_t installed,id;
} mt_station_key;

/* Windows supplies the keys. This code sets firmware records and tracks
 * receive counters; it does not perform the WPA2 exchange or cipher. */
MT_API int mt_station_key_valid(const mt_station_key_change *);
void mt_station_key_request(uint8_t *,const uint8_t bssid[6],uint8_t kind,uint8_t id,const uint8_t *key);
int mt_station_key_matches(const mt_station_key *,const mt_station_key_change *);
void mt_station_key_advance_floor(mt_station_key *,uint64_t);
void mt_station_key_installed(mt_station_key *,const mt_station_key_change *);
MT_API int mt_station_key_accept_pn(mt_station_key *,uint8_t key_id,uint32_t tid,uint64_t pn);
#endif
