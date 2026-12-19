/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "../device.h"
#include <netadaptercx.h>
#include <netiodef.h>
#include <wificx.h>
#include <TLVGeneratorParser.hpp>
#include "wdi_connect.h"

static BOOLEAN permits_psk(const WDI_CONNECT_PARAMETERS_CONTAINER *cfg)
{
    BOOLEAN auth=FALSE,unicast=FALSE,multicast=FALSE;
    BOOLEAN akm=!cfg->Optional.RsnaAkmSuites_IsPresent;
    BOOLEAN pair=!cfg->Optional.RsnaAkmCipherSuites_IsPresent;
    for (UINT32 i=0;i<cfg->AuthenticationAlgorithms.ElementCount;++i)
        if (cfg->AuthenticationAlgorithms.pElements[i]==WDI_AUTH_ALGO_RSNA_PSK) auth=TRUE;
    for (UINT32 i=0;i<cfg->UnicastCipherAlgorithms.ElementCount;++i)
        if (cfg->UnicastCipherAlgorithms.pElements[i]==WDI_CIPHER_ALGO_CCMP) unicast=TRUE;
    for (UINT32 i=0;i<cfg->MulticastCipherAlgorithms.ElementCount;++i)
        if (cfg->MulticastCipherAlgorithms.pElements[i]==WDI_CIPHER_ALGO_CCMP) multicast=TRUE;
    if (!auth || !unicast || !multicast) return FALSE;
    if (cfg->Optional.RsnaAkmSuites_IsPresent) {
        for (UINT32 i=0;i<cfg->RsnaAkmSuites.ElementCount;++i)
            if (cfg->RsnaAkmSuites.pElements[i]==rsna_akm_psk) akm=TRUE;
    }
    if (cfg->Optional.RsnaAkmCipherSuites_IsPresent) {
        for (UINT32 i=0;i<cfg->RsnaAkmCipherSuites.ElementCount;++i) {
            const RSNA_AKM_CIPHER_PAIR *suite=&cfg->RsnaAkmCipherSuites.pElements[i];
            if (suite->akm==rsna_akm_psk && suite->cipher==rsna_cipher_ccmp_128) pair=TRUE;
        }
    }
    return akm && pair;
}
static BOOLEAN contains_address(const WDI_ADDRESS_LIST_CONTAINER *list,const WDI_MAC_ADDRESS *address)
{
    for (UINT32 i=0;i<list->ElementCount;++i) {
        if (RtlCompareMemory(list->pElements[i].Address,address->Address,6)==6) return TRUE;
    }
    return FALSE;
}
static NTSTATUS select_parsed(MT_WDI_CONNECT *selected,uint32_t channel,const WDI_TASK_CONNECT_PARAMETERS *req)
{
    const WDI_CONNECT_PARAMETERS_CONTAINER *cfg=&req->ConnectParameters;
    const WDI_CONNECTION_SETTINGS_CONTAINER *settings=&cfg->ConnectionSettings;
    const WDI_SSID *ssid;
    BOOLEAN ofdm=!cfg->Optional.ActivePhyTypeList_IsPresent;
    if (settings->RoamRequest || settings->HiddenNetwork || settings->MFPEnabled ||
        settings->HostFIPSModeEnabled || settings->IsFIPSConnection || settings->BSSTransitionSupported ||
        settings->MSCSSupported || settings->DSCPToUPMappingSupported || cfg->Optional.HESSIDInfo_IsPresent ||
        cfg->Optional.OWEDHIE_IsPresent || cfg->Optional.AssociationRequestVendorIE_IsPresent ||
        cfg->SSIDList.ElementCount!=1 || !permits_psk(cfg)) return STATUS_NOT_SUPPORTED;
    for (UINT32 i=0;cfg->Optional.ActivePhyTypeList_IsPresent && i<cfg->ActivePhyTypeList.ElementCount;++i)
        if (cfg->ActivePhyTypeList.pElements[i]==WDI_PHY_TYPE_OFDM) ofdm=TRUE;
    if (!ofdm) return STATUS_NOT_SUPPORTED;
    for (UINT32 i=0;cfg->Optional.UnavailableBandList_IsPresent && i<cfg->UnavailableBandList.ElementCount;++i)
        if (cfg->UnavailableBandList.pElements[i]==WDI_BAND_ID_5000) return STATUS_NOT_SUPPORTED;
    ssid=&cfg->SSIDList.pElements[0];
    if (!ssid->ElementCount || ssid->ElementCount>sizeof(selected->ssid)) return STATUS_INVALID_PARAMETER;
    selected->ssid_bytes=ssid->ElementCount;
    RtlCopyMemory(selected->ssid,ssid->pElements,selected->ssid_bytes);
    for (UINT32 i=0;i<req->PreferredBSSEntryList.ElementCount;++i) {
        const WDI_CONNECT_BSS_ENTRY_CONTAINER *bss=&req->PreferredBSSEntryList.pElements[i];
        MT_WDI_CANDIDATE *candidate;
        UINT32 index;
        if (bss->ChannelInfo.BandId!=WDI_BAND_ID_5000 || bss->ChannelInfo.ChannelNumber!=channel ||
            !bss->Optional.BeaconFrame_IsPresent || bss->BeaconFrame.ElementCount<12 ||
            bss->BeaconFrame.ElementCount>MT_STATION_RESPONSE_BYTES ||
            bss->Optional.PMKID_IsPresent || bss->Optional.FTInitialAssocParameters_IsPresent ||
            bss->Optional.FTReAssocParameters_IsPresent || bss->Optional.AssociationRequestVendorIE_IsPresent ||
            (cfg->Optional.AllowedBSSIDs_IsPresent && !contains_address(&cfg->AllowedBSSIDs,&bss->BSSID)) ||
            (cfg->Optional.DisallowedBSSIDs_IsPresent && contains_address(&cfg->DisallowedBSSIDs,&bss->BSSID)))
            continue;
        for (index=0;index<selected->count;++index)
            if (RtlCompareMemory(selected->candidates[index].bssid,bss->BSSID.Address,6)==6) break;
        if (index<selected->count) continue;
        if (selected->count==MT_WDI_MAX_CANDIDATES) return STATUS_NOT_SUPPORTED;
        candidate=&selected->candidates[selected->count++];
        RtlCopyMemory(candidate->bssid,bss->BSSID.Address,6);
        candidate->beacon_bytes=(uint16_t)bss->BeaconFrame.ElementCount;
        RtlCopyMemory(candidate->beacon,bss->BeaconFrame.pElements,candidate->beacon_bytes);
    }
    return selected->count ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}
NTSTATUS MtWdiSelectCandidates(MT_WDI_CONNECT *selected,uint32_t peer_version,uint32_t channel,
    const uint8_t *tlvs,uint32_t bytes)
{
    TLV_CONTEXT tlv_context={0,peer_version};
    WDI_TASK_CONNECT_PARAMETERS parsed={0};
    NDIS_STATUS status;
    NTSTATUS result;
    selected->count=0;
    if (!tlvs || !bytes || bytes>32768 || peer_version<WDI_VERSION_1_0) return STATUS_INVALID_PARAMETER;
    status=ParseWdiTaskConnectToIhv(bytes,tlvs,&tlv_context,&parsed);
    if (status!=NDIS_STATUS_SUCCESS)
        return status==NDIS_STATUS_RESOURCES ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_PARAMETER;
    result=select_parsed(selected,channel,&parsed);
    CleanupParsedWdiTaskConnectToIhv(&parsed);
    if (!NT_SUCCESS(result)) selected->count=0;
    return result;
}

NTSTATUS MtWdiAssociationResult(const mt_station_join *join,const MT_WDI_CANDIDATE *candidate,
    uint32_t peer_version,WDI_ASSOC_STATUS result,uint8_t **output,ULONG *bytes)
{
    TLV_CONTEXT tlv_context={0,peer_version};
    WDI_INDICATION_ASSOCIATION_RESULT_LIST list={0};
    WDI_ASSOCIATION_RESULT_CONTAINER entry={0};
    WDI_ASSOCIATION_RESULT_PARAMETERS *parameters=&entry.AssociationResultParameters;
    WDI_PHY_TYPE phy=WDI_PHY_TYPE_OFDM;
    NDIS_STATUS generated;
    if (result==WDI_ASSOC_STATUS_SUCCESS &&
        (!join || join->phase!=MT_STATION_ASSOCIATED || !join->request_bytes || !join->response_bytes))
        return STATUS_INVALID_DEVICE_STATE;
    RtlCopyMemory(entry.BSSID.Address,candidate->bssid,6);
    parameters->AssociationStatus=result;
    parameters->StatusCode=join ? join->status : 0;
    parameters->BandID=WDI_BAND_ID_5000;
    parameters->DSInfo=WDI_DS_UNKNOWN;
    parameters->PortAuthorized=FALSE;
    if (result==WDI_ASSOC_STATUS_SUCCESS) {
        parameters->AuthAlgorithm=WDI_AUTH_ALGO_RSNA_PSK;
        parameters->UnicastCipherAlgorithm=WDI_CIPHER_ALGO_CCMP;
        parameters->MulticastDataCipherAlgorithm=WDI_CIPHER_ALGO_CCMP;
        parameters->MulticastMgmtCipherAlgorithm=WDI_CIPHER_ALGO_NONE;
    }
    if (join && join->request_bytes) {
        entry.Optional.AssociationRequestFrame_IsPresent=TRUE;
        entry.AssociationRequestFrame.ElementCount=join->request_bytes;
        entry.AssociationRequestFrame.pElements=(uint8_t *)join->request;
    }
    if (join && join->response_bytes) {
        WDI_BYTE_BLOB *frame;
        if (result==WDI_ASSOC_STATUS_AUTH_FAILED_BY_PEER) {
            entry.Optional.AuthenticationResponseFrame_IsPresent=TRUE;
            frame=&entry.AuthenticationResponseFrame;
        } else {
            entry.Optional.AssociationResponseFrame_IsPresent=TRUE;
            frame=&entry.AssociationResponseFrame;
        }
        frame->ElementCount=join->response_bytes;
        frame->pElements=(uint8_t *)join->response;
    }
    entry.Optional.BeaconProbeResponse_IsPresent=TRUE;
    entry.BeaconProbeResponse.ElementCount=candidate->beacon_bytes;
    entry.BeaconProbeResponse.pElements=(uint8_t *)candidate->beacon;
    entry.ActivePhyTypeList.ElementCount=1;
    entry.ActivePhyTypeList.pElements=&phy;
    list.AssociationResults.ElementCount=1;
    list.AssociationResults.pElements=&entry;
    generated=GenerateWdiIndicationAssociationResultFromIhv(&list,sizeof(WDI_MESSAGE_HEADER),
        &tlv_context,bytes,output);
    if (generated==NDIS_STATUS_SUCCESS) return STATUS_SUCCESS;
    return generated==NDIS_STATUS_RESOURCES ? STATUS_INSUFFICIENT_RESOURCES : STATUS_DATA_ERROR;
}
VOID MtWdiFreeResult(uint8_t *output)
{
    FreeGenerated(output);
}

NTSTATUS MtWdiValidateReset(uint32_t peer_version,const uint8_t *tlvs,uint32_t bytes)
{
    TLV_CONTEXT tlv_context={0,peer_version};
    WDI_TASK_DOT11_RESET_PARAMETERS reset={0};
    NDIS_STATUS status;
    NTSTATUS result=STATUS_SUCCESS;
    if (bytes>4096) return STATUS_INVALID_PARAMETER;
    status=ParseWdiTaskDot11ResetToIhv(bytes,tlvs,&tlv_context,&reset);
    if (status!=NDIS_STATUS_SUCCESS)
        return status==NDIS_STATUS_RESOURCES ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_PARAMETER;
    if (reset.Optional.ResetMACAddress_IsPresent || reset.Optional.ResetMloLinkMACAddresses_IsPresent)
        result=STATUS_NOT_SUPPORTED;
    CleanupParsedWdiTaskDot11ResetToIhv(&reset);
    return result;
}

NTSTATUS MtWdiDisconnectPeer(MT_WDI_DISCONNECT *peer,uint32_t peer_version,
    const uint8_t *tlvs,uint32_t bytes)
{
    TLV_CONTEXT context={0,peer_version};
    WDI_TASK_DISCONNECT_PARAMETERS parsed={0};
    const WDI_MAC_ADDRESS zero={0};
    NDIS_STATUS status;
    NTSTATUS result=STATUS_INVALID_PARAMETER;
    if (!tlvs || !bytes || bytes>4096) return result;
    status=ParseWdiTaskDisconnectToIhv(bytes,tlvs,&context,&parsed);
    if (status!=NDIS_STATUS_SUCCESS)
        return status==NDIS_STATUS_RESOURCES ? STATUS_INSUFFICIENT_RESOURCES : result;
    if (!(parsed.DisconnectParameters.MacAddress.Address[0]&1u) &&
        RtlCompareMemory(&zero,&parsed.DisconnectParameters.MacAddress,sizeof(zero))!=sizeof(zero)) {
        peer->bssid=parsed.DisconnectParameters.MacAddress;
        peer->reason=parsed.DisconnectParameters.Disassociation80211Reason;
        if (!peer->reason) peer->reason=8; /* Station leaving the BSS. */
        result=STATUS_SUCCESS;
    }
    CleanupParsedWdiTaskDisconnectToIhv(&parsed);
    return result;
}

NTSTATUS MtWdiDisassociation(const WDI_MAC_ADDRESS *peer,uint32_t peer_version,uint8_t **output,ULONG *bytes)
{
    TLV_CONTEXT context={0,peer_version};
    WDI_INDICATION_DISASSOCIATION_PARAMETERS indication={0};
    NDIS_STATUS status;
    indication.DisconnectIndicationParameters.MacAddress=*peer;
    indication.DisconnectIndicationParameters.DisassociationWABIReason=WDI_ASSOC_STATUS_DISASSOCIATED_BY_HOST;
    status=GenerateWdiIndicationDisassociationFromIhv(&indication,sizeof(WDI_MESSAGE_HEADER),&context,bytes,output);
    if (status==NDIS_STATUS_SUCCESS) return STATUS_SUCCESS;
    return status==NDIS_STATUS_RESOURCES ? STATUS_INSUFFICIENT_RESOURCES : STATUS_DATA_ERROR;
}
