/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "../driver/mt7925/device.h"
#include <netadaptercx.h>
#include <netiodef.h>
#include <wificx.h>
#include <TLVGeneratorParser.hpp>
#include <assert.h>
#include <stdio.h>
#include "../driver/mt7925/managed/wdi_connect.h"
#include "../driver/mt7925/managed/wdi_keys.h"
#include "../driver/mt7925/managed/wdi_radio.h"
#include "../driver/mt7925/managed/wificx_packet_ring.h"

static const TLV_CONTEXT codec={0,WDI_VERSION_2_0_10};

static void expect_candidates(WDI_TASK_CONNECT_PARAMETERS *request,NTSTATUS expected_status,
    uint32_t count,const uint8_t *order)
{
    MT_WDI_CONNECT selected={0};
    UINT8 *bytes=NULL;
    ULONG length=0;
    assert(GenerateWdiTaskConnectToIhv(request,0,&codec,&length,&bytes)==NDIS_STATUS_SUCCESS);
    assert(MtWdiSelectCandidates(&selected,codec.PeerVersion,149,bytes,length)==expected_status);
    assert(selected.count==count);
    if (count) {
        assert(selected.ssid_bytes==4 && RtlCompareMemory(selected.ssid,"Test",4)==4);
        for (uint32_t i=0;i<count;++i) {
            assert(selected.candidates[i].bssid[5]==order[i]);
            assert(selected.candidates[i].beacon_bytes==14 && selected.candidates[i].beacon[8]==100);
        }
        assert(MtWdiSelectCandidates(&selected,codec.PeerVersion,149,bytes,length-1)==STATUS_INVALID_PARAMETER);
        assert(selected.count==0);
    }
    FreeGenerated(bytes);
}

static void connect_requests(void)
{
    UINT8 name[]={'T','e','s','t'};
    UINT8 beacon[]={0,0,0,0,0,0,0,0,100,0,17,0,0,0};
    const uint8_t order[]={2,3};
    WDI_SSID ssid={0};
    WDI_AUTH_ALGORITHM auth=WDI_AUTH_ALGO_RSNA_PSK;
    WDI_CIPHER_ALGORITHM group=WDI_CIPHER_ALGO_CCMP, pairwise=WDI_CIPHER_ALGO_CCMP;
    WDI_MAC_ADDRESS allowed[]={{{2,0,0,0,0,1}},{{2,0,0,0,0,2}},{{2,0,0,0,0,3}},{{2,0,0,0,0,4}}};
    WDI_CONNECT_BSS_ENTRY_CONTAINER entries[6]={0};
    WDI_TASK_CONNECT_PARAMETERS request={0};
    WDI_CONNECT_PARAMETERS_CONTAINER *parameters=&request.ConnectParameters;
    ssid.ElementCount=sizeof(name);
    ssid.pElements=name;
    parameters->SSIDList.ElementCount=1;
    parameters->SSIDList.pElements=&ssid;
    parameters->AuthenticationAlgorithms.ElementCount=1;
    parameters->AuthenticationAlgorithms.pElements=&auth;
    parameters->MulticastCipherAlgorithms.ElementCount=1;
    parameters->MulticastCipherAlgorithms.pElements=&group;
    parameters->UnicastCipherAlgorithms.ElementCount=1;
    parameters->UnicastCipherAlgorithms.pElements=&pairwise;
    parameters->Optional.AllowedBSSIDs_IsPresent=TRUE;
    parameters->AllowedBSSIDs.ElementCount=RTL_NUMBER_OF(allowed);
    parameters->AllowedBSSIDs.pElements=allowed;
    parameters->Optional.DisallowedBSSIDs_IsPresent=TRUE;
    parameters->DisallowedBSSIDs.ElementCount=1;
    parameters->DisallowedBSSIDs.pElements=&allowed[3];
    request.PreferredBSSEntryList.ElementCount=RTL_NUMBER_OF(entries);
    request.PreferredBSSEntryList.pElements=entries;
    for (UINT32 i=0;i<RTL_NUMBER_OF(entries);++i) {
        entries[i].BSSID.Address[0]=2;
        entries[i].BSSID.Address[5]=(UINT8)(i+1);
        entries[i].ChannelInfo.BandId=WDI_BAND_ID_5000;
        entries[i].ChannelInfo.ChannelNumber=i ? 149 : 44;
        entries[i].Optional.BeaconFrame_IsPresent=TRUE;
        entries[i].BeaconFrame.ElementCount=sizeof(beacon);
        entries[i].BeaconFrame.pElements=beacon;
    }
    entries[5]=entries[1];
    expect_candidates(&request,STATUS_SUCCESS,2,order);
    group=WDI_CIPHER_ALGO_TKIP;
    expect_candidates(&request,STATUS_NOT_SUPPORTED,0,NULL);
    group=WDI_CIPHER_ALGO_CCMP;
    parameters->ConnectionSettings.MFPEnabled=TRUE;
    expect_candidates(&request,STATUS_NOT_SUPPORTED,0,NULL);
    parameters->ConnectionSettings.MFPEnabled=FALSE;
    auth=WDI_AUTH_ALGO_WPA_PSK;
    expect_candidates(&request,STATUS_NOT_SUPPORTED,0,NULL);
}

static void association_notice(WDI_ASSOC_STATUS result)
{
    MT_WDI_CANDIDATE candidate={{2,0,0,0,0,3},14,{0}};
    mt_station_join join={0};
    WDI_INDICATION_ASSOCIATION_RESULT_LIST decoded={0};
    const WDI_ASSOCIATION_RESULT_CONTAINER *entry;
    UINT8 *bytes=NULL;
    ULONG length=0;
    const BOOLEAN refused=result==WDI_ASSOC_STATUS_AUTH_FAILED_BY_PEER;
    assert(MtWdiAssociationResult(&join,&candidate,codec.PeerVersion,WDI_ASSOC_STATUS_SUCCESS,
        &bytes,&length)==STATUS_INVALID_DEVICE_STATE);
    if (!refused) {
        join.phase=MT_STATION_ASSOCIATED;
        join.request_bytes=12;
        join.request[4]=0x11;
    } else {
        join.phase=MT_STATION_REFUSED;
        join.status=17;
    }
    join.response_bytes=6;
    join.response[2]=0x22;
    assert(MtWdiAssociationResult(&join,&candidate,codec.PeerVersion,result,&bytes,&length)==STATUS_SUCCESS);
    assert(length>sizeof(WDI_MESSAGE_HEADER));
    assert(ParseWdiIndicationAssociationResultFromIhv(length-sizeof(WDI_MESSAGE_HEADER),
        bytes+sizeof(WDI_MESSAGE_HEADER),&codec,&decoded)==NDIS_STATUS_SUCCESS);
    assert(decoded.AssociationResults.ElementCount==1);
    entry=&decoded.AssociationResults.pElements[0];
    assert(RtlCompareMemory(entry->BSSID.Address,candidate.bssid,6)==6);
    assert(entry->AssociationResultParameters.AssociationStatus==result);
    assert(entry->AssociationResultParameters.StatusCode==join.status);
    assert(!entry->AssociationResultParameters.PortAuthorized);
    assert(entry->Optional.BeaconProbeResponse_IsPresent && entry->BeaconProbeResponse.ElementCount==14);
    if (refused) {
        assert(!entry->Optional.AssociationResponseFrame_IsPresent);
        assert(entry->Optional.AuthenticationResponseFrame_IsPresent);
        assert(entry->AuthenticationResponseFrame.ElementCount==6 && entry->AuthenticationResponseFrame.pElements[2]==0x22);
    } else {
        assert(entry->AssociationResultParameters.AuthAlgorithm==WDI_AUTH_ALGO_RSNA_PSK);
        assert(entry->AssociationResultParameters.UnicastCipherAlgorithm==WDI_CIPHER_ALGO_CCMP);
        assert(entry->AssociationResultParameters.MulticastDataCipherAlgorithm==WDI_CIPHER_ALGO_CCMP);
        assert(entry->Optional.AssociationRequestFrame_IsPresent && entry->AssociationRequestFrame.ElementCount==12);
        assert(entry->AssociationRequestFrame.pElements[4]==0x11);
        assert(entry->Optional.AssociationResponseFrame_IsPresent && entry->AssociationResponseFrame.ElementCount==6);
        assert(entry->AssociationResponseFrame.pElements[2]==0x22);
    }
    CleanupParsedWdiIndicationAssociationResultFromIhv(&decoded);
    MtWdiFreeResult(bytes);
}

static void reset_requests(void)
{
    WDI_TASK_DOT11_RESET_PARAMETERS reset={0};
    UINT8 *bytes=NULL;
    ULONG length=0;
    assert(GenerateWdiTaskDot11ResetToIhv(&reset,0,&codec,&length,&bytes)==NDIS_STATUS_SUCCESS);
    assert(MtWdiValidateReset(codec.PeerVersion,bytes,length)==STATUS_SUCCESS);
    FreeGenerated(bytes);
    reset.Optional.ResetMACAddress_IsPresent=TRUE;
    reset.ResetMACAddress.Address[0]=2;
    assert(GenerateWdiTaskDot11ResetToIhv(&reset,0,&codec,&length,&bytes)==NDIS_STATUS_SUCCESS);
    assert(MtWdiValidateReset(codec.PeerVersion,bytes,length)==STATUS_NOT_SUPPORTED);
    FreeGenerated(bytes);
}

static void disconnect_requests(void)
{
    const WDI_MAC_ADDRESS bssid={{2,0,0,0,0,9}};
    WDI_TASK_DISCONNECT_PARAMETERS request={0};
    MT_WDI_DISCONNECT peer={0};
    WDI_INDICATION_DISASSOCIATION_PARAMETERS notice={0};
    UINT8 *bytes=NULL;
    ULONG length=0;
    request.DisconnectParameters.MacAddress=bssid;
    request.DisconnectParameters.Disassociation80211Reason=36;
    assert(GenerateWdiTaskDisconnectToIhv(&request,0,&codec,&length,&bytes)==NDIS_STATUS_SUCCESS);
    assert(MtWdiDisconnectPeer(&peer,codec.PeerVersion,bytes,length)==STATUS_SUCCESS);
    assert(peer.reason==36);
    assert(RtlCompareMemory(peer.bssid.Address,bssid.Address,6)==6);
    assert(MtWdiDisconnectPeer(&peer,codec.PeerVersion,bytes,length-1)==STATUS_INVALID_PARAMETER);
    FreeGenerated(bytes);
    request.DisconnectParameters.MacAddress.Address[0]=255;
    assert(GenerateWdiTaskDisconnectToIhv(&request,0,&codec,&length,&bytes)==NDIS_STATUS_SUCCESS);
    assert(MtWdiDisconnectPeer(&peer,codec.PeerVersion,bytes,length)==STATUS_INVALID_PARAMETER);
    FreeGenerated(bytes);
    assert(MtWdiDisassociation(&bssid,codec.PeerVersion,&bytes,&length)==STATUS_SUCCESS);
    assert(length>sizeof(WDI_MESSAGE_HEADER));
    assert(ParseWdiIndicationDisassociationFromIhv(length-sizeof(WDI_MESSAGE_HEADER),
        bytes+sizeof(WDI_MESSAGE_HEADER),&codec,&notice)==NDIS_STATUS_SUCCESS);
    assert(RtlCompareMemory(notice.DisconnectIndicationParameters.MacAddress.Address,bssid.Address,6)==6);
    assert(notice.DisconnectIndicationParameters.DisassociationWABIReason==WDI_ASSOC_STATUS_DISASSOCIATED_BY_HOST);
    CleanupParsedWdiIndicationDisassociationFromIhv(&notice);
    MtWdiFreeResult(bytes);
}

static void expect_key_add(WDI_SET_ADD_CIPHER_KEYS_PARAMETERS *request,const UINT8 bssid[6],
    NTSTATUS expected,UINT32 count)
{
    MT_WDI_KEYS parsed={0},empty={0};
    UINT8 *buffer=NULL;
    ULONG length=0;
    assert(GenerateWdiSetAddCipherKeysToIhv(request,0,&codec,&length,&buffer)==NDIS_STATUS_SUCCESS);
    assert(MtWdiCipherKeys(&parsed,bssid,codec.PeerVersion,TRUE,buffer,length)==expected);
    assert(parsed.count==count);
    if (count==2) {
        assert(parsed.keys[0].kind==MT_STATION_PAIRWISE && parsed.keys[0].receive_pn==0);
        assert(parsed.keys[1].kind==MT_STATION_GROUP && parsed.keys[1].id==2);
        assert(parsed.keys[1].receive_pn==0x010203040506ULL);
        assert(parsed.keys[0].key[0]==1 && parsed.keys[1].key[0]==2);
        assert(MtWdiCipherKeys(&parsed,bssid,codec.PeerVersion,TRUE,buffer,length-1)==STATUS_INVALID_PARAMETER);
    }
    assert(RtlCompareMemory(&parsed,&empty,sizeof(parsed))==sizeof(parsed));
    FreeGenerated(buffer);
}

static void radio_state(void)
{
    WDI_SET_RADIO_STATE_PARAMETERS request={0};
    for (UINT8 value=0;value<=1;++value) {
        UINT8 *input=NULL;
        ULONG length=0;
        BOOLEAN enabled=value==0;
        UINT8 notice[MT_WDI_RADIO_NOTICE_BYTES];
        WDI_INDICATION_RADIO_STATUS_PARAMETERS decoded={0};
        request.SoftwareRadioState=value;
        assert(GenerateWdiTaskSetRadioStateToIhv(&request,0,&codec,&length,&input)==NDIS_STATUS_SUCCESS);
        assert(MtWdiRadioRequest(input,length,&enabled) && enabled==value);
        assert(!MtWdiRadioRequest(input,length-1,&enabled));
        input[4]=2;
        assert(!MtWdiRadioRequest(input,length,&enabled));
        FreeGenerated(input);
        MtWdiRadioNotice(notice,enabled);
        assert(ParseWdiIndicationRadioStatusFromIhv(sizeof(notice),notice,&codec,&decoded)==NDIS_STATUS_SUCCESS);
        assert(decoded.RadioState.HardwareState && decoded.RadioState.SoftwareState==value);
        CleanupParsedWdiIndicationRadioStatusFromIhv(&decoded);
    }
}

static void cipher_keys(void)
{
    UINT8 materials[2][MT_STATION_CCMP_BYTES]={{1},{2}};
    const UINT8 bssid[]={2,0,0,0,0,9};
    const UINT8 counter[]={6,5,4,3,2,1};
    WDI_SET_ADD_CIPHER_KEYS_CONTAINER entries[2]={0};
    WDI_SET_ADD_CIPHER_KEYS_PARAMETERS add={0};
    WDI_SET_DELETE_CIPHER_KEYS_CONTAINER entry={0};
    WDI_SET_DELETE_CIPHER_KEYS_PARAMETERS remove={0};
    MT_WDI_KEYS parsed={0};
    UINT8 *buffer=NULL;
    ULONG length=0;
    for (UINT32 i=0;i<RTL_NUMBER_OF(entries);++i) {
        entries[i].Optional.CCMPKey_IsPresent=TRUE;
        entries[i].Optional.ReceiveSequenceCount_IsPresent=TRUE;
        entries[i].CCMPKey.ElementCount=MT_STATION_CCMP_BYTES;
        entries[i].CCMPKey.pElements=materials[i];
        entries[i].CipherKeyTypeInfo.CipherAlgorithm=WDI_CIPHER_ALGO_CCMP;
    }
    entries[0].Optional.PeerMacAddress_IsPresent=TRUE;
    RtlCopyMemory(entries[0].PeerMacAddress.Address,bssid,6);
    entries[0].CipherKeyTypeInfo.Direction=WDI_CIPHER_KEY_DIRECTION_BOTH;
    entries[0].CipherKeyTypeInfo.KeyType=WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY;
    entries[1].Optional.CipherKeyID_IsPresent=TRUE;
    entries[1].CipherKeyID.CipherKeyID=2;
    entries[1].CipherKeyTypeInfo.Direction=WDI_CIPHER_KEY_DIRECTION_INBOUND;
    entries[1].CipherKeyTypeInfo.KeyType=WDI_CIPHER_KEY_TYPE_GROUP_KEY;
    RtlCopyMemory(entries[1].ReceiveSequenceCount.ReceiveSequenceCount,counter,sizeof(counter));
    add.SetCipherKey.ElementCount=RTL_NUMBER_OF(entries);
    add.SetCipherKey.pElements=entries;
    expect_key_add(&add,bssid,STATUS_SUCCESS,2);
    entries[0].PeerMacAddress.Address[5]^=1;
    expect_key_add(&add,bssid,STATUS_NOT_SUPPORTED,0);
    entries[0].PeerMacAddress.Address[5]^=1;
    entries[1].Optional.ReceiveSequenceCount_IsPresent=FALSE;
    expect_key_add(&add,bssid,STATUS_NOT_SUPPORTED,0);
    entries[1].Optional.ReceiveSequenceCount_IsPresent=TRUE;
    entries[1].CipherKeyTypeInfo.Direction=WDI_CIPHER_KEY_DIRECTION_OUTBOUND;
    expect_key_add(&add,bssid,STATUS_NOT_SUPPORTED,0);
    entries[1].CipherKeyTypeInfo.Direction=WDI_CIPHER_KEY_DIRECTION_INBOUND;
    entries[1].CCMPKey.ElementCount=15;
    expect_key_add(&add,bssid,STATUS_NOT_SUPPORTED,0);
    entry.Optional.CipherKeyID_IsPresent=TRUE;
    entry.CipherKeyID=entries[1].CipherKeyID;
    entry.CipherKeyTypeInfo=entries[1].CipherKeyTypeInfo;
    remove.CipherKeyInfo.ElementCount=1;
    remove.CipherKeyInfo.pElements=&entry;
    assert(GenerateWdiSetDeleteCipherKeysToIhv(&remove,0,&codec,&length,&buffer)==NDIS_STATUS_SUCCESS);
    assert(MtWdiCipherKeys(&parsed,bssid,codec.PeerVersion,FALSE,buffer,length)==STATUS_SUCCESS);
    assert(parsed.count==1 && parsed.keys[0].kind==MT_STATION_GROUP && parsed.keys[0].id==2);
    FreeGenerated(buffer);
    entries[1]=entries[0];
    expect_key_add(&add,bssid,STATUS_NOT_SUPPORTED,0);
}

static void packet_rings(void)
{
    DECLSPEC_CACHEALIGN UINT8 fragment_space[sizeof(NET_RING)+4*sizeof(NET_FRAGMENT)]={0};
    DECLSPEC_CACHEALIGN UINT8 packet_space[sizeof(NET_RING)+4*sizeof(NET_PACKET)]={0};
    NET_RING *fragments=(NET_RING *)fragment_space,*packets=(NET_RING *)packet_space;
    NET_PACKET tx={0};
    NET_FRAGMENT_VIRTUAL_ADDRESS views[4]={0};
    NET_EXTENSION extension={0};
    UINT8 ethernet[21]={0};
    UINT8 first[16]={0},second[16]={0},received[24]={0},copy[MT_STATION_ETH_BYTES]={0};
    NET_FRAGMENT *fragment;
    NET_PACKET *rx;
    ethernet[12]=0x88;ethernet[13]=0x8e;ethernet[14]=2;ethernet[15]=3;ethernet[17]=3;
    RtlCopyMemory(first+2,ethernet,12);RtlCopyMemory(second+1,ethernet+12,9);
    views[3].VirtualAddress=first;views[0].VirtualAddress=second;views[1].VirtualAddress=received;
    extension.Reserved[0]=views;
    extension.Reserved[1]=(void *)sizeof(views[0]);
    extension.Enabled=TRUE;
    fragments->ElementStride=sizeof(NET_FRAGMENT);
    fragments->NumberOfElements=packets->NumberOfElements=4;
    fragments->ElementIndexMask=packets->ElementIndexMask=3;
    fragments->BeginIndex=3;fragments->EndIndex=1;
    tx.FragmentIndex=3;tx.FragmentCount=2;
    fragment=NetRingGetFragmentAtIndex(fragments,3);
    fragment->Capacity=sizeof(first);fragment->ValidLength=12;fragment->Offset=2;
    fragment=NetRingGetFragmentAtIndex(fragments,0);
    fragment->Capacity=sizeof(second);fragment->ValidLength=9;fragment->Offset=1;
    assert(MtCxPostedTx(fragments,&tx));
    assert(MtCxCopyTx(&extension,fragments,&tx,copy,FALSE)==sizeof(ethernet));
    assert(RtlCompareMemory(copy,ethernet,sizeof(ethernet))==sizeof(ethernet));
    tx.Ignore=1;
    assert(!MtCxPostedTx(fragments,&tx));
    tx.Ignore=0;
    tx.FragmentCount=3;
    assert(!MtCxPostedTx(fragments,&tx));
    tx.FragmentCount=2;
    fragment->ValidLength=16;
    assert(!MtCxCopyTx(&extension,fragments,&tx,copy,TRUE));
    fragment->ValidLength=9;
    second[1]=8;second[2]=0;
    assert(!MtCxCopyTx(&extension,fragments,&tx,copy,FALSE));
    assert(MtCxCopyTx(&extension,fragments,&tx,copy,TRUE)==sizeof(ethernet));
    assert(!MtCxEapolFrame(copy,sizeof(ethernet)));
    second[1]=0x81;second[2]=0;
    assert(!MtCxCopyTx(&extension,fragments,&tx,copy,TRUE));

    packets->ElementStride=sizeof(NET_PACKET);packets->BeginIndex=3;packets->EndIndex=0;
    fragments->BeginIndex=1;fragments->EndIndex=2;
    fragment=NetRingGetFragmentAtIndex(fragments,1);
    fragment->Capacity=sizeof(ethernet);
    assert(!MtCxCopyRx(&extension,packets,fragments,ethernet,sizeof(ethernet)));
    assert(packets->BeginIndex==3 && fragments->BeginIndex==1);
    fragment->Capacity=sizeof(received);
    rx=NetRingGetPacketAtIndex(packets,3);
    rx->Layout.Reserved0=7;
    assert(MtCxCopyRx(&extension,packets,fragments,ethernet,sizeof(ethernet)));
    assert(rx->Layout.Reserved0==7 && rx->Layout.Layer2Type==NetPacketLayer2TypeEthernet);
    assert(rx->Layout.Layer2HeaderLength==14 && rx->FragmentIndex==1 && rx->FragmentCount==1);
    assert(fragment->ValidLength==sizeof(ethernet) && fragment->Offset==0);
    assert(packets->BeginIndex==0 && fragments->BeginIndex==2);
    assert(RtlCompareMemory(received,ethernet,sizeof(ethernet))==sizeof(ethernet));
}

int main(void)
{
    connect_requests();
    association_notice(WDI_ASSOC_STATUS_SUCCESS);
    association_notice(WDI_ASSOC_STATUS_AUTH_FAILED_BY_PEER);
    reset_requests();
    disconnect_requests();
    radio_state();
    cipher_keys();
    packet_rings();
    puts("WiFiCx Connect, association, reset, disconnect, radio state, cipher-key and packet ring tests passed.");
    return 0;
}
