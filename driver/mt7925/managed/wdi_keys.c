/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "../device.h"
#include <netadaptercx.h>
#include <netiodef.h>
#include <wificx.h>
#include <TLVGeneratorParser.hpp>
#include "wdi_keys.h"

static BOOLEAN MtWdiIdentifyKey(mt_station_key_change *key,const uint8_t *bssid,
    const WDI_CIPHER_KEY_TYPE_INFO_CONTAINER *type,const WDI_MAC_ADDRESS *peer,
    const WDI_CIPHER_KEY_ID_CONTAINER *id)
{
    if (type->CipherAlgorithm!=WDI_CIPHER_ALGO_CCMP || type->Static ||
        (peer && RtlCompareMemory(peer->Address,bssid,6)!=6)) return FALSE;
    if (type->KeyType==WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY) {
        if (!peer || (id && id->CipherKeyID!=0) || type->Direction!=WDI_CIPHER_KEY_DIRECTION_BOTH)
            return FALSE;
        key->kind=MT_STATION_PAIRWISE;
        key->id=0;
    } else if (type->KeyType==WDI_CIPHER_KEY_TYPE_GROUP_KEY) {
        if (!id || id->CipherKeyID>=4 || type->Direction!=WDI_CIPHER_KEY_DIRECTION_INBOUND)
            return FALSE;
        key->kind=MT_STATION_GROUP;
        key->id=(UINT8)id->CipherKeyID;
    } else return FALSE;
    return TRUE;
}

static BOOLEAN MtWdiDecodeAdd(MT_WDI_KEYS *keys,const uint8_t *bssid,
    const WDI_SET_ADD_CIPHER_KEYS_PARAMETERS *parsed)
{
    UINT32 seen=0;
    if (!parsed->SetCipherKey.ElementCount || parsed->SetCipherKey.ElementCount>MT_STATION_KEY_ROLES) return FALSE;
    for (UINT32 i=0;i<parsed->SetCipherKey.ElementCount;++i) {
        const WDI_SET_ADD_CIPHER_KEYS_CONTAINER *entry=&parsed->SetCipherKey.pElements[i];
        mt_station_key_change *key=&keys->keys[i];
        if (entry->Optional.LinkId_IsPresent || entry->Optional.GCMPKey_IsPresent ||
            entry->Optional.GCMP_256Key_IsPresent || entry->Optional.TKIPInfo_IsPresent ||
            entry->Optional.BIPKey_IsPresent || entry->Optional.BIP_GMAC_256Key_IsPresent ||
            entry->Optional.WEPKey_IsPresent || entry->Optional.IHVKey_IsPresent ||
            !entry->Optional.CCMPKey_IsPresent || !entry->Optional.ReceiveSequenceCount_IsPresent ||
            entry->CCMPKey.ElementCount!=MT_STATION_CCMP_BYTES ||
            !MtWdiIdentifyKey(key,bssid,&entry->CipherKeyTypeInfo,
                entry->Optional.PeerMacAddress_IsPresent ? &entry->PeerMacAddress : NULL,
                entry->Optional.CipherKeyID_IsPresent ? &entry->CipherKeyID : NULL) ||
            (seen&(1u<<key->kind))) return FALSE;
        seen|=1u<<key->kind;
        for (UINT32 n=0;n<sizeof(entry->ReceiveSequenceCount.ReceiveSequenceCount);++n)
            key->receive_pn|=(UINT64)entry->ReceiveSequenceCount.ReceiveSequenceCount[n]<<(8*n);
        RtlCopyMemory(key->key,entry->CCMPKey.pElements,sizeof(key->key));
    }
    keys->count=parsed->SetCipherKey.ElementCount;
    return TRUE;
}

static BOOLEAN MtWdiDecodeDelete(MT_WDI_KEYS *keys,const uint8_t *bssid,
    const WDI_SET_DELETE_CIPHER_KEYS_PARAMETERS *parsed)
{
    UINT32 seen=0;
    if (!parsed->CipherKeyInfo.ElementCount || parsed->CipherKeyInfo.ElementCount>MT_STATION_KEY_ROLES) return FALSE;
    for (UINT32 i=0;i<parsed->CipherKeyInfo.ElementCount;++i) {
        const WDI_SET_DELETE_CIPHER_KEYS_CONTAINER *entry=&parsed->CipherKeyInfo.pElements[i];
        mt_station_key_change *key=&keys->keys[i];
        if (entry->Optional.LinkId_IsPresent ||
            !MtWdiIdentifyKey(key,bssid,&entry->CipherKeyTypeInfo,
                entry->Optional.PeerMacAddress_IsPresent ? &entry->PeerMacAddress : NULL,
                entry->Optional.CipherKeyID_IsPresent ? &entry->CipherKeyID : NULL) ||
            (seen&(1u<<key->kind))) return FALSE;
        seen|=1u<<key->kind;
    }
    keys->count=parsed->CipherKeyInfo.ElementCount;
    return TRUE;
}

NTSTATUS MtWdiCipherKeys(MT_WDI_KEYS *keys,const uint8_t bssid[6],UINT32 peer_version,
    BOOLEAN install,const uint8_t *tlvs,UINT32 bytes)
{
    TLV_CONTEXT context={0,peer_version};
    NDIS_STATUS status;
    BOOLEAN supported=FALSE;
    RtlSecureZeroMemory(keys,sizeof(*keys));
    if (!tlvs || !bytes || bytes>1024 || peer_version<WDI_VERSION_1_0) return STATUS_INVALID_PARAMETER;
    if (install) {
        WDI_SET_ADD_CIPHER_KEYS_PARAMETERS parsed={0};
        status=ParseWdiSetAddCipherKeysToIhv(bytes,tlvs,&context,&parsed);
        if (status==NDIS_STATUS_SUCCESS) supported=MtWdiDecodeAdd(keys,bssid,&parsed);
        CleanupParsedWdiSetAddCipherKeysToIhv(&parsed);
    } else {
        WDI_SET_DELETE_CIPHER_KEYS_PARAMETERS parsed={0};
        status=ParseWdiSetDeleteCipherKeysToIhv(bytes,tlvs,&context,&parsed);
        if (status==NDIS_STATUS_SUCCESS) supported=MtWdiDecodeDelete(keys,bssid,&parsed);
        CleanupParsedWdiSetDeleteCipherKeysToIhv(&parsed);
    }
    if (supported) return STATUS_SUCCESS;
    RtlSecureZeroMemory(keys,sizeof(*keys));
    if (status==NDIS_STATUS_RESOURCES) return STATUS_INSUFFICIENT_RESOURCES;
    return status==NDIS_STATUS_SUCCESS ? STATUS_NOT_SUPPORTED : STATUS_INVALID_PARAMETER;
}
