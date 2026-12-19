/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#pragma once
#include "../station_join.h"

#define MT_WDI_MAX_CANDIDATES 8u

typedef struct MT_WDI_CANDIDATE {
    uint8_t bssid[6];
    uint16_t beacon_bytes;
    uint8_t beacon[MT_STATION_RESPONSE_BYTES];
} MT_WDI_CANDIDATE;

typedef struct MT_WDI_CONNECT {
    uint32_t count, ssid_bytes;
    uint8_t ssid[32];
    MT_WDI_CANDIDATE candidates[MT_WDI_MAX_CANDIDATES];
} MT_WDI_CONNECT;

typedef struct MT_WDI_DISCONNECT {
    WDI_MAC_ADDRESS bssid;
    uint16_t reason;
} MT_WDI_DISCONNECT;

NTSTATUS MtWdiSelectCandidates(MT_WDI_CONNECT *,uint32_t peer_version,uint32_t channel,
    const uint8_t *tlvs,uint32_t bytes);
NTSTATUS MtWdiAssociationResult(const mt_station_join *,const MT_WDI_CANDIDATE *,uint32_t peer_version,
    WDI_ASSOC_STATUS,uint8_t **output,ULONG *bytes);
VOID MtWdiFreeResult(uint8_t *);
NTSTATUS MtWdiValidateReset(uint32_t peer_version,const uint8_t *tlvs,uint32_t bytes);
NTSTATUS MtWdiDisconnectPeer(MT_WDI_DISCONNECT *,uint32_t peer_version,
    const uint8_t *tlvs,uint32_t bytes);
NTSTATUS MtWdiDisassociation(const WDI_MAC_ADDRESS *,uint32_t peer_version,uint8_t **output,ULONG *bytes);
