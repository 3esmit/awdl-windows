/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#pragma once
#include <net/virtualaddress.h>
#include "../station_join.h"

static __forceinline BOOLEAN MtCxPostedTx(const NET_RING *fragments,const NET_PACKET *packet)
{
    return !packet->Ignore && packet->FragmentCount && packet->FragmentIndex==fragments->BeginIndex &&
        packet->FragmentCount<=NetRingGetRangeCount(fragments,fragments->BeginIndex,fragments->EndIndex);
}

static __forceinline BOOLEAN MtCxEapolFrame(const UINT8 *data,UINT32 length)
{
    return length>=18 && data[12]==0x88 && data[13]==0x8e;
}

static __forceinline UINT32 MtCxCopyTx(const NET_EXTENSION *address,const NET_RING *fragments,
    const NET_PACKET *packet,UINT8 *data,BOOLEAN data_allowed)
{
    UINT32 length=0,index=packet->FragmentIndex;
    for (UINT32 i=0;i<packet->FragmentCount;++i) {
        const NET_FRAGMENT *fragment=NetRingGetFragmentAtIndex(fragments,index);
        if (fragment->Offset>fragment->Capacity || fragment->ValidLength>fragment->Capacity-fragment->Offset ||
            fragment->ValidLength>MT_STATION_ETH_BYTES-length) return 0;
        const UINT8 *source=NetExtensionGetFragmentVirtualAddress(address,index)->VirtualAddress;
        if (!source) return 0;
        RtlCopyMemory(data+length,source+fragment->Offset,fragment->ValidLength);
        length+=(UINT32)fragment->ValidLength;
        index=NetRingIncrementIndex(fragments,index);
    }
    if (!MtCxEapolFrame(data,length) &&
        (!data_allowed || length<=14 || !mt_station_network_type(data+12))) return 0;
    return length;
}

static __forceinline BOOLEAN MtCxCopyRx(const NET_EXTENSION *address,NET_RING *packets,NET_RING *fragments,
    const UINT8 *data,UINT32 length)
{
    const UINT32 index=fragments->BeginIndex;
    NET_PACKET *packet=NetRingGetPacketAtIndex(packets,packets->BeginIndex);
    NET_FRAGMENT *fragment=NetRingGetFragmentAtIndex(fragments,index);
    void *target=NetExtensionGetFragmentVirtualAddress(address,index)->VirtualAddress;
    if (!target || fragment->Capacity<=length) return FALSE;
    RtlCopyMemory(target,data,length);
    fragment->Offset=0;
    fragment->ValidLength=length;
    packet->Ignore=0;
    packet->FragmentIndex=index;
    packet->FragmentCount=1;
    packet->Layout.Layer2Type=NetPacketLayer2TypeEthernet;
    packet->Layout.Layer2HeaderLength=14;
    packet->Layout.Layer3Type=NetPacketLayer3TypeUnspecified;
    packet->Layout.Layer3HeaderLength=0;
    packet->Layout.Layer4Type=NetPacketLayer4TypeUnspecified;
    packet->Layout.Layer4HeaderLength=0;
    fragments->BeginIndex=NetRingIncrementIndex(fragments,index);
    packets->BeginIndex=NetRingIncrementIndex(packets,packets->BeginIndex);
    return TRUE;
}
