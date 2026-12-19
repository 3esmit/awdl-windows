/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "../device.h"
#include <netadaptercx.h>
#include <netiodef.h>
#include <wificx.h>
#include <net/wifi/exemptionaction.h>
#include "wificx_packets.h"
#include "wificx_packet_ring.h"

#define MT_CX_PACKET_COUNT 4u

typedef struct MT_CX_FRAME {
    UINT32 length;
    enum mt_eapol_protection protection;
    UINT64 data_generation;
    UINT8 data[MT_STATION_ETH_BYTES];
} MT_CX_FRAME;

typedef struct MT_CX_FRAME_QUEUE {
    MT_CX_FRAME frames[MT_CX_PACKET_COUNT];
    UINT32 first,count;
} MT_CX_FRAME_QUEUE;

typedef struct MT_CX_PACKETS {
    WDFSPINLOCK lock;
    WDFTIMER timer;
    WDFWORKITEM work;
    NETADAPTER adapter;
    NETPACKETQUEUE tx_queue,rx_queue;
    BOOLEAN armed,ready_for_tx,associated,notify_rx,tx_blocked,work_queued,media_connected;
    ULONG tx_generation;
    UINT64 data_generation;
    MT_CX_FRAME_QUEUE tx,rx;
    UINT8 record[MT_DATA_RX_CAPACITY+22u];
} MT_CX_PACKETS;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MT_CX_PACKETS, MtGetPackets)

typedef struct MT_CX_ADAPTER_PACKETS {
    MT_CX_PACKETS *device;
} MT_CX_ADAPTER_PACKETS;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MT_CX_ADAPTER_PACKETS, MtGetAdapterPackets)

typedef struct MT_CX_PACKET_QUEUE {
    MT_CX_PACKETS *device;
    NET_EXTENSION address,exemption;
    BOOLEAN active;
} MT_CX_PACKET_QUEUE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MT_CX_PACKET_QUEUE, MtGetPacketQueue)

static EVT_WDF_WORKITEM MtCxPacketWork;
static EVT_WDF_TIMER MtCxPacketTimer;
static EVT_WDF_OBJECT_CONTEXT_CLEANUP MtCxAdapterCleanup;
static EVT_PACKET_QUEUE_START MtCxStartQueue;
static EVT_PACKET_QUEUE_ADVANCE MtCxTxAdvance;
static EVT_PACKET_QUEUE_ADVANCE MtCxRxAdvance;
static EVT_PACKET_QUEUE_CANCEL MtCxCancelTx;
static EVT_PACKET_QUEUE_CANCEL MtCxCancelRx;
static EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED MtCxTxNotification;
static EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED MtCxRxNotification;

static MT_CX_FRAME *MtCxNextFrame(MT_CX_FRAME_QUEUE *queue)
{
    return &queue->frames[(queue->first+queue->count)%MT_CX_PACKET_COUNT];
}

static VOID MtCxPopFrame(MT_CX_FRAME_QUEUE *queue)
{
    queue->first=(queue->first+1)%MT_CX_PACKET_COUNT;
    --queue->count;
}

/* Call from the passive packet worker, or after that worker has been
 * flushed. Network callbacks can run inside NetAdapterSetLinkState. */
static VOID MtCxPublishMedia(MT_CX_PACKETS *packets)
{
    NETADAPTER adapter=NULL;
    BOOLEAN connected;
    WdfSpinLockAcquire(packets->lock);
    connected=packets->associated && packets->data_generation!=0;
    if (packets->adapter && packets->media_connected!=connected) {
        adapter=packets->adapter;
        packets->media_connected=connected;
        WdfObjectReference(adapter);
    }
    WdfSpinLockRelease(packets->lock);
    if (adapter) {
        NET_ADAPTER_LINK_STATE state;
        if (connected)
            NET_ADAPTER_LINK_STATE_INIT(&state,NET_ADAPTER_LINK_SPEED_UNKNOWN,MediaConnectStateConnected,
                MediaDuplexStateHalf,NetAdapterPauseFunctionTypeUnsupported,NetAdapterAutoNegotiationFlagNone);
        else NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&state);
        NetAdapterSetLinkState(adapter,&state);
        WdfObjectDereference(adapter);
    }
}

static VOID MtCxNotifyRx(MT_CX_PACKETS *packets)
{
    NETPACKETQUEUE queue=NULL;
    WdfSpinLockAcquire(packets->lock);
    if (packets->associated && packets->rx.count && packets->notify_rx && packets->rx_queue) {
        queue=packets->rx_queue;
        packets->notify_rx=FALSE;
        WdfObjectReference(queue);
    }
    WdfSpinLockRelease(packets->lock);
    if (queue) {
        NetRxQueueNotifyMoreReceivedPacketsAvailable(queue);
        WdfObjectDereference(queue);
    }
}

static VOID MtCxNotifyTx(MT_CX_PACKETS *packets)
{
    NETPACKETQUEUE queue=NULL;
    WdfSpinLockAcquire(packets->lock);
    if (packets->tx_blocked && packets->tx_queue && packets->tx.count<MT_CX_PACKET_COUNT) {
        queue=packets->tx_queue;
        packets->tx_queue=NULL;
        packets->tx_blocked=FALSE;
        WdfObjectReference(queue);
    }
    WdfSpinLockRelease(packets->lock);
    if (queue) {
        NetTxQueueNotifyMoreCompletedPacketsAvailable(queue);
        WdfObjectDereference(queue);
    }
}

static VOID MtCxStageReceive(MT_CX_PACKETS *packets,const uint8_t *data,uint32_t bytes,BOOLEAN network)
{
    WdfSpinLockAcquire(packets->lock);
    if (packets->armed && (!network || packets->data_generation) &&
        packets->rx.count<MT_CX_PACKET_COUNT && bytes<=MT_STATION_ETH_BYTES) {
        MT_CX_FRAME *frame=MtCxNextFrame(&packets->rx);
        RtlCopyMemory(frame->data,data,bytes);
        frame->length=bytes;
        frame->data_generation=network ? packets->data_generation : 0;
        ++packets->rx.count;
    }
    WdfSpinLockRelease(packets->lock);
    /* Called with the radio's lifecycle lock held. Let the passive worker
     * notify NetAdapterCx outside that lock. */
}

static void MtCxEapolReceived(void *context,const uint8_t *data,uint32_t bytes)
{
    MtCxStageReceive(context,data,bytes,FALSE);
}

static void MtCxNetworkReceived(void *context,const uint8_t *data,uint32_t bytes)
{
    MtCxStageReceive(context,data,bytes,TRUE);
}

static void MtCxDataPortChanged(void *context,uint64_t generation)
{
    MT_CX_PACKETS *packets=context;
    WdfSpinLockAcquire(packets->lock);
    packets->data_generation=packets->armed ? generation : 0;
    WdfSpinLockRelease(packets->lock);
}

NTSTATUS MtCxPacketsInitialize(WDFDEVICE device)
{
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_WORKITEM_CONFIG work;
    WDF_TIMER_CONFIG timer;
    MT_CX_PACKETS *packets;
    NTSTATUS status;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs,MT_CX_PACKETS);
    status=WdfObjectAllocateContext(device,&attrs,(PVOID *)&packets);
    if (!NT_SUCCESS(status)) return status;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject=device;
    status=WdfSpinLockCreate(&attrs,&packets->lock);
    if (!NT_SUCCESS(status)) return status;
    WDF_WORKITEM_CONFIG_INIT(&work,MtCxPacketWork);
    work.AutomaticSerialization=FALSE;
    status=WdfWorkItemCreate(&work,&attrs,&packets->work);
    if (!NT_SUCCESS(status)) return status;
    WDF_TIMER_CONFIG_INIT_PERIODIC(&timer,MtCxPacketTimer,10);
    timer.AutomaticSerialization=FALSE;
    return WdfTimerCreate(&timer,&attrs,&packets->timer);
}

NTSTATUS MtCxPacketsBindAdapter(WDFDEVICE device,NETADAPTER adapter)
{
    WDF_OBJECT_ATTRIBUTES attrs;
    MT_CX_ADAPTER_PACKETS *context;
    NTSTATUS status;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs,MT_CX_ADAPTER_PACKETS);
    attrs.EvtCleanupCallback=MtCxAdapterCleanup;
    status=WdfObjectAllocateContext(adapter,&attrs,(PVOID *)&context);
    if (NT_SUCCESS(status)) context->device=MtGetPackets(device);
    return status;
}

VOID MtCxPacketsAdapterReady(WDFDEVICE device,NETADAPTER adapter)
{
    MT_CX_PACKETS *packets=MtGetPackets(device);
    WdfSpinLockAcquire(packets->lock);
    packets->adapter=adapter;
    packets->media_connected=FALSE;
    WdfSpinLockRelease(packets->lock);
}

static VOID MtCxAdapterCleanup(WDFOBJECT adapter)
{
    MT_CX_PACKETS *packets=MtGetAdapterPackets(adapter)->device;
    if (!packets) return;
    WdfSpinLockAcquire(packets->lock);
    if (packets->adapter==adapter) {
        packets->adapter=NULL;
        packets->media_connected=FALSE;
    }
    WdfSpinLockRelease(packets->lock);
}

VOID MtCxPacketsArm(WDFDEVICE device,mt_radio_session *radio)
{
    MT_CX_PACKETS *packets=MtGetPackets(device);
    mt_radio_station_set_eapol_receiver(radio,MtCxEapolReceived,packets);
    mt_radio_station_set_data_receiver(radio,MtCxNetworkReceived,MtCxDataPortChanged,packets);
    WdfSpinLockAcquire(packets->lock);
    packets->armed=TRUE;
    WdfSpinLockRelease(packets->lock);
}

VOID MtCxPacketsAssociated(WDFDEVICE device)
{
    MT_CX_PACKETS *packets=MtGetPackets(device);
    WdfSpinLockAcquire(packets->lock);
    packets->associated=packets->armed;
    WdfSpinLockRelease(packets->lock);
    (void)WdfTimerStart(packets->timer,WDF_REL_TIMEOUT_IN_MS(10));
    MtCxNotifyRx(packets);
}

VOID MtCxPacketsPrepareAssociation(WDFDEVICE device)
{
    MT_CX_PACKETS *packets=MtGetPackets(device);
    WdfSpinLockAcquire(packets->lock);
    /* Windows can post EAPOL while processing the indication. Hold the
     * staged data until the indication has returned. */
    packets->ready_for_tx=packets->armed;
    WdfSpinLockRelease(packets->lock);
}

VOID MtCxPacketsStop(WDFDEVICE device)
{
    MT_CX_PACKETS *packets=MtGetPackets(device);
    if (!packets || !packets->timer) return;
    WdfSpinLockAcquire(packets->lock);
    packets->armed=packets->ready_for_tx=packets->associated=FALSE;
    packets->data_generation=0;
    packets->tx.count=packets->rx.count=0;
    ++packets->tx_generation;
    WdfSpinLockRelease(packets->lock);
    (void)WdfTimerStop(packets->timer,TRUE);
    WdfWorkItemFlush(packets->work);
    MtCxPublishMedia(packets);
    MtCxNotifyTx(packets);
}

static VOID MtCxPacketTimer(WDFTIMER timer)
{
    MT_CX_PACKETS *packets=MtGetPackets((WDFDEVICE)WdfTimerGetParentObject(timer));
    WdfSpinLockAcquire(packets->lock);
    if (packets->associated && !packets->work_queued) {
        packets->work_queued=TRUE;
        WdfWorkItemEnqueue(packets->work);
    }
    WdfSpinLockRelease(packets->lock);
}

static VOID MtCxPacketWork(WDFWORKITEM work)
{
    WDFDEVICE device=(WDFDEVICE)WdfWorkItemGetParentObject(work);
    MT_CX_PACKETS *packets=MtGetPackets(device);
    MT_DEVICE *ctx=MtGetDevice(device);
    mt_radio_session *radio=&ctx->radio.session;
    MT_CX_FRAME tx;
    ULONG generation;
    int result=MT_PENDING;

    WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
    MtExpireStationAuthorization(ctx);
    WdfSpinLockAcquire(packets->lock);
    if (!packets->associated || !ctx->powered || ctx->removed || ctx->failed || !radio->station_bound) {
        WdfSpinLockRelease(packets->lock);
        WdfWaitLockRelease(ctx->lifecycle_lock);
        MtCxPublishMedia(packets);
        WdfSpinLockAcquire(packets->lock);
        packets->work_queued=FALSE;
        WdfSpinLockRelease(packets->lock);
        return;
    }
    tx.length=0;
    tx.protection=MT_EAPOL_REQUIRE_CCMP;
    tx.data_generation=0;
    generation=packets->tx_generation;
    if (packets->tx.count) {
        const MT_CX_FRAME *frame=&packets->tx.frames[packets->tx.first];
        tx.length=frame->length;
        tx.protection=frame->protection;
        tx.data_generation=frame->data_generation;
        RtlCopyMemory(tx.data,frame->data,tx.length);
    }
    WdfSpinLockRelease(packets->lock);

    ctx->writes_enabled=TRUE;
    if (radio->channel.monitor) {
        uint32_t consumed;
        (void)mt_radio_service(radio,16,&consumed);
    } else {
        for (unsigned i=0;i<8;++i) {
            uint32_t tail=radio->runtime->data_rx.tail;
            (void)mt_radio_station_poll(radio,ctx->radio_scratch,sizeof(ctx->radio_scratch),
                packets->record,sizeof(packets->record));
            if (radio->runtime->data_rx.tail==tail || !radio->ready) break;
        }
    }
    if (tx.length) {
        if (!tx.data_generation) result=mt_radio_station_send_eapol(radio,tx.data,tx.length,tx.protection);
        else if (tx.data_generation==radio->station_generation)
            result=mt_radio_station_send_data(radio,tx.data,tx.length);
        else result=MT_INVALID;
    }
    ctx->writes_enabled=FALSE;
    WdfWaitLockRelease(ctx->lifecycle_lock);
    MtCxPublishMedia(packets);

    if (tx.length && result!=MT_FULL && result!=MT_PENDING) {
        WdfSpinLockAcquire(packets->lock);
        if (generation==packets->tx_generation && packets->tx.count) MtCxPopFrame(&packets->tx);
        WdfSpinLockRelease(packets->lock);
    }
    MtCxNotifyTx(packets);
    MtCxNotifyRx(packets);
    WdfSpinLockAcquire(packets->lock);
    packets->work_queued=FALSE;
    WdfSpinLockRelease(packets->lock);
}

static VOID MtCxStartQueue(NETPACKETQUEUE queue)
{
    MT_CX_PACKET_QUEUE *context=MtGetPacketQueue(queue);
    context->active=TRUE;
}

static VOID MtCxTxAdvance(NETPACKETQUEUE queue)
{
    MT_CX_PACKET_QUEUE *context=MtGetPacketQueue(queue);
    MT_CX_PACKETS *device=context->device;
    const NET_RING_COLLECTION *rings=NetTxQueueGetRingCollection(queue);
    NET_RING *packets=NetRingCollectionGetPacketRing(rings),*fragments=NetRingCollectionGetFragmentRing(rings);
    const UINT32 limit=64;
    for (UINT32 i=0;i<limit && packets->BeginIndex!=packets->EndIndex;++i) {
        const UINT32 index=packets->BeginIndex;
        const NET_PACKET *packet=NetRingGetPacketAtIndex(packets,index);
        if (MtCxPostedTx(fragments,packet)) {
            if (context->active && context->exemption.Enabled) {
                const UINT8 action=WifiExtensionGetExemptionAction(&context->exemption,index)->ExemptionAction;
                if (action==DOT11_EXEMPT_NO_EXEMPTION || action==DOT11_EXEMPT_ALWAYS ||
                    action==DOT11_EXEMPT_ON_KEY_MAPPING_KEY_UNAVAILABLE) {
                    WdfSpinLockAcquire(device->lock);
                    if (device->ready_for_tx && device->tx.count==MT_CX_PACKET_COUNT) {
                        device->tx_blocked=TRUE;
                        WdfSpinLockRelease(device->lock);
                        break;
                    }
                    if (device->ready_for_tx) {
                        MT_CX_FRAME *frame=MtCxNextFrame(&device->tx);
                        const BOOLEAN data_allowed=device->data_generation!=0 && action==DOT11_EXEMPT_NO_EXEMPTION;
                        frame->length=MtCxCopyTx(&context->address,fragments,packet,frame->data,data_allowed);
                        frame->data_generation=MtCxEapolFrame(frame->data,frame->length) ? 0 : device->data_generation;
                        frame->protection=action==DOT11_EXEMPT_ALWAYS ? MT_EAPOL_CLEAR :
                            action==DOT11_EXEMPT_ON_KEY_MAPPING_KEY_UNAVAILABLE ? MT_EAPOL_CLEAR_WHEN_UNKEYED :
                            MT_EAPOL_REQUIRE_CCMP;
                        if (frame->length) ++device->tx.count;
                    }
                    WdfSpinLockRelease(device->lock);
                }
            }
            fragments->BeginIndex=NetRingAdvanceIndex(fragments,packet->FragmentIndex,packet->FragmentCount);
        }
        packets->BeginIndex=NetRingIncrementIndex(packets,index);
    }
}

static VOID MtCxRxAdvance(NETPACKETQUEUE queue)
{
    MT_CX_PACKET_QUEUE *context=MtGetPacketQueue(queue);
    MT_CX_PACKETS *device=context->device;
    const NET_RING_COLLECTION *rings=NetRxQueueGetRingCollection(queue);
    NET_RING *packets=NetRingCollectionGetPacketRing(rings),*fragments=NetRingCollectionGetFragmentRing(rings);
    WdfSpinLockAcquire(device->lock);
    while (context->active && device->associated && device->rx.count &&
           packets->BeginIndex!=packets->EndIndex && fragments->BeginIndex!=fragments->EndIndex) {
        const MT_CX_FRAME *frame=&device->rx.frames[device->rx.first];
        if (!frame->data_generation || frame->data_generation==device->data_generation)
            (void)MtCxCopyRx(&context->address,packets,fragments,frame->data,frame->length);
        MtCxPopFrame(&device->rx);
    }
    WdfSpinLockRelease(device->lock);
}

static VOID MtCxReturnUnusedRx(const NET_RING_COLLECTION *rings)
{
    NET_RING *packets=NetRingCollectionGetPacketRing(rings),*fragments=NetRingCollectionGetFragmentRing(rings);
    while (packets->BeginIndex!=packets->EndIndex) {
        NetRingGetPacketAtIndex(packets,packets->BeginIndex)->Ignore=1;
        packets->BeginIndex=NetRingIncrementIndex(packets,packets->BeginIndex);
    }
    fragments->BeginIndex=fragments->EndIndex;
}

static VOID MtCxCancelTx(NETPACKETQUEUE queue)
{
    MT_CX_PACKET_QUEUE *context=MtGetPacketQueue(queue);
    MT_CX_PACKETS *packets=context->device;
    context->active=FALSE;
    WdfSpinLockAcquire(packets->lock);
    packets->tx.count=0;
    packets->tx_queue=NULL;
    packets->tx_blocked=FALSE;
    ++packets->tx_generation;
    WdfSpinLockRelease(packets->lock);
    const NET_RING_COLLECTION *rings=NetTxQueueGetRingCollection(queue);
    NET_RING *ring=NetRingCollectionGetPacketRing(rings);
    ring->BeginIndex=ring->EndIndex;
    ring=NetRingCollectionGetFragmentRing(rings);
    ring->BeginIndex=ring->EndIndex;
}

static VOID MtCxCancelRx(NETPACKETQUEUE queue)
{
    MT_CX_PACKET_QUEUE *context=MtGetPacketQueue(queue);
    MT_CX_PACKETS *packets=context->device;
    context->active=FALSE;
    WdfSpinLockAcquire(packets->lock);
    packets->rx_queue=NULL;
    packets->notify_rx=FALSE;
    packets->rx.count=0;
    WdfSpinLockRelease(packets->lock);
    MtCxReturnUnusedRx(NetRxQueueGetRingCollection(queue));
}

static VOID MtCxTxNotification(NETPACKETQUEUE queue,BOOLEAN enabled)
{
    MT_CX_PACKET_QUEUE *context=MtGetPacketQueue(queue);
    MT_CX_PACKETS *packets=context->device;
    WdfSpinLockAcquire(packets->lock);
    packets->tx_queue=context->active && enabled ? queue : NULL;
    WdfSpinLockRelease(packets->lock);
    if (enabled) MtCxNotifyTx(packets);
}

static VOID MtCxRxNotification(NETPACKETQUEUE queue,BOOLEAN enabled)
{
    MT_CX_PACKET_QUEUE *context=MtGetPacketQueue(queue);
    MT_CX_PACKETS *packets=context->device;
    WdfSpinLockAcquire(packets->lock);
    packets->rx_queue=context->active && enabled ? queue : NULL;
    packets->notify_rx=context->active && enabled;
    WdfSpinLockRelease(packets->lock);
    if (enabled) MtCxNotifyRx(packets);
}

NTSTATUS MtCxCreateTxQueue(NETADAPTER adapter,NETTXQUEUE_INIT *init)
{
    NET_PACKET_QUEUE_CONFIG config;
    NET_EXTENSION_QUERY query;
    NETPACKETQUEUE queue;
    WDF_OBJECT_ATTRIBUTES attrs;
    MT_CX_PACKET_QUEUE *context;
    NTSTATUS status;
    NET_PACKET_QUEUE_CONFIG_INIT(&config,MtCxTxAdvance,MtCxTxNotification,MtCxCancelTx);
    config.EvtStart=MtCxStartQueue;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs,MT_CX_PACKET_QUEUE);
    status=NetTxQueueCreate(init,&attrs,&config,&queue);
    if (!NT_SUCCESS(status)) return status;
    context=MtGetPacketQueue(queue);
    context->device=MtGetAdapterPackets(adapter)->device;
    NET_EXTENSION_QUERY_INIT(&query,NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
        NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1,NetExtensionTypeFragment);
    NetTxQueueGetExtension(queue,&query,&context->address);
    NET_EXTENSION_QUERY_INIT(&query,NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_NAME,
        NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_VERSION_1,NetExtensionTypePacket);
    NetTxQueueGetExtension(queue,&query,&context->exemption);
    return context->address.Enabled && context->exemption.Enabled ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

NTSTATUS MtCxCreateRxQueue(NETADAPTER adapter,NETRXQUEUE_INIT *init)
{
    NET_PACKET_QUEUE_CONFIG config;
    NET_EXTENSION_QUERY query;
    NETPACKETQUEUE queue;
    WDF_OBJECT_ATTRIBUTES attrs;
    MT_CX_PACKET_QUEUE *context;
    NTSTATUS status;
    NET_PACKET_QUEUE_CONFIG_INIT(&config,MtCxRxAdvance,MtCxRxNotification,MtCxCancelRx);
    config.EvtStart=MtCxStartQueue;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs,MT_CX_PACKET_QUEUE);
    status=NetRxQueueCreate(init,&attrs,&config,&queue);
    if (!NT_SUCCESS(status)) return status;
    context=MtGetPacketQueue(queue);
    context->device=MtGetAdapterPackets(adapter)->device;
    NET_EXTENSION_QUERY_INIT(&query,NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
        NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1,NetExtensionTypeFragment);
    NetRxQueueGetExtension(queue,&query,&context->address);
    return context->address.Enabled ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}
