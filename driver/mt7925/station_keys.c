/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "station_keys.h"
#include "raw_tx.h"

int mt_station_key_valid(const mt_station_key_change *key) {
    return key && key->receive_pn<=MT_STATION_PN_MAX &&
        ((key->kind==MT_STATION_PAIRWISE && key->id==0) ||
         (key->kind==MT_STATION_GROUP && key->id<4));
}

void mt_station_key_request(uint8_t *request,const uint8_t bssid[6],uint8_t kind,uint8_t id,
    const uint8_t *key) {
    const uint8_t pairwise=kind==MT_STATION_PAIRWISE;
    const uint8_t wcid=pairwise ? MT_STATION_PEER_WCID : MT_STATION_GROUP_WCID;
    /* STA_REC_KEY_V3 on the associated BSS. Leave firmware RSC reserved
     * here: the receiver will enforce Windows' per-key floor itself. */
    for (uint32_t i=0;i<MT_STATION_KEY_REQUEST_BYTES;++i) request[i]=0;
    request[0]=MT_STATION_OMAC;
    request[1]=wcid;
    request[2]=1;
    request[4]=1;
    request[5]=pairwise ? MT_STATION_OMAC : 0x0e; /* Firmware's group entry. */
    request[8]=MT_STATION_KEY_TAG;
    request[10]=MT_STATION_KEY_REQUEST_BYTES-8;
    request[12]=key!=0;
    request[13]=request[14]=pairwise;
    for (uint32_t i=0;i<6;++i) request[16+i]=bssid[i];
    request[22]=MT_STATION_OMAC;
    request[26]=wcid;
    request[27]=1; /* Firmware ABI field used for MLO only. */
    if (key) {
        request[23]=4; /* Connac3 CCMP-128. */
        request[24]=id;
        request[25]=MT_STATION_CCMP_BYTES;
        for (uint32_t i=0;i<MT_STATION_CCMP_BYTES;++i) request[28+i]=key[i];
    }
}

int mt_station_key_matches(const mt_station_key *slot,const mt_station_key_change *key) {
    uint32_t difference=0;
    for (uint32_t i=0;i<MT_STATION_CCMP_BYTES;++i) difference|=slot->key[i]^key->key[i];
    return slot->installed && difference==0;
}

void mt_station_key_advance_floor(mt_station_key *slot,uint64_t pn) {
    for (uint32_t i=0;i<MT_STATION_RX_QUEUES;++i)
        if (slot->receive_pn[i]<pn) slot->receive_pn[i]=pn;
}

void mt_station_key_installed(mt_station_key *slot,const mt_station_key_change *key) {
    mt_secure_zero(slot,sizeof(*slot));
    slot->id=key->id;
    for (uint32_t i=0;i<MT_STATION_CCMP_BYTES;++i) slot->key[i]=key->key[i];
    mt_station_key_advance_floor(slot,key->receive_pn);
    slot->installed=1;
}

int mt_station_key_accept_pn(mt_station_key *slot,uint8_t key_id,uint32_t tid,uint64_t pn) {
    if (!slot || !slot->installed || slot->id!=key_id || tid>=MT_STATION_RX_QUEUES ||
        pn>MT_STATION_PN_MAX || pn<=slot->receive_pn[tid]) return 0;
    slot->receive_pn[tid]=pn;
    return 1;
}
