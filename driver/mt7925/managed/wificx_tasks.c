/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "../device.h"
#include <netadaptercx.h>
#include <netiodef.h>
#include <wificx.h>
#include "managed_station.h"
#include "scan.h"
#include "wdi_connect.h"
#include "wdi_keys.h"
#include "wdi_radio.h"
#include "wificx_tasks.h"
#include "wificx_packets.h"

C_ASSERT(MT_SCAN_BSSID == WDI_TLV_BSSID);
C_ASSERT(MT_SCAN_SSID == WDI_TLV_SSID);
C_ASSERT(MT_SCAN_VENDOR_IE == WDI_TLV_VENDOR_SPECIFIC_IE);
C_ASSERT(MT_SCAN_MODE == WDI_TLV_SCAN_MODE);
C_ASSERT(MT_SCAN_DWELL == WDI_TLV_SCAN_DWELL_TIME);
C_ASSERT(MT_SCAN_BAND_CHANNEL == WDI_TLV_BAND_CHANNEL);
C_ASSERT(MT_SCAN_BAND_ID == WDI_TLV_BANDID);
C_ASSERT(MT_SCAN_CHANNELS == WDI_TLV_CHANNEL_INFO_LIST);
C_ASSERT(MT_SCAN_ENTRY == WDI_TLV_BSS_ENTRY);
C_ASSERT(MT_SCAN_BEACON == WDI_TLV_BEACON_FRAME);
C_ASSERT(MT_SCAN_SIGNAL == WDI_TLV_BSS_ENTRY_SIGNAL_INFO);
C_ASSERT(MT_SCAN_CHANNEL == WDI_TLV_BSS_ENTRY_CHANNEL_INFO);
C_ASSERT(MT_SCAN_CANCEL == WDI_TLV_CANCEL_PARAMETERS);
C_ASSERT(MT_SCAN_5GHZ == (unsigned)WDI_BAND_ID_5000);

typedef struct MT_CX_TASKS {
    WDFSPINLOCK lock;
    WDFWORKITEM work;
    WDFMEMORY bss_buffer, completion, radio_status;
    WIFIREQUEST pending;
    WDI_MESSAGE_HEADER task;
    WDI_PORT_ID port;
    UINT16 operation;
    BOOLEAN radio_ready, port_ready, busy, cancelled, finishing;
    BOOLEAN requested_radio_on;
    mt_scan_filter filter;
    mt_scan_results results;
    MT_WDI_CONNECT connect;
    UINT32 peer_version;
    uint8_t record[MT_DATA_RX_CAPACITY+22u];
} MT_CX_TASKS;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MT_CX_TASKS, MtGetTasks)
static EVT_WDF_WORKITEM MtCxWork;

NTSTATUS MtCxTaskInitialize(WDFDEVICE device)
{
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_WORKITEM_CONFIG config;
    MT_CX_TASKS *scan;
    NTSTATUS status;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MT_CX_TASKS);
    status = WdfObjectAllocateContext(device, &attrs, (PVOID *)&scan);
    if (!NT_SUCCESS(status)) return status;

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfSpinLockCreate(&attrs, &scan->lock);
    if (!NT_SUCCESS(status)) return status;
    WDF_WORKITEM_CONFIG_INIT(&config, MtCxWork);
    config.AutomaticSerialization = FALSE;
    status = WdfWorkItemCreate(&config, &attrs, &scan->work);
    if (!NT_SUCCESS(status)) return status;
    status = WdfMemoryCreate(&attrs, NonPagedPoolNx, 'b7tM',
        sizeof(WDI_MESSAGE_HEADER)+MT_SCAN_MAX_TLVS, &scan->bss_buffer, NULL);
    if (!NT_SUCCESS(status)) return status;
    status=WdfMemoryCreate(&attrs, NonPagedPoolNx, 'c7tM', sizeof(WDI_MESSAGE_HEADER), &scan->completion, NULL);
    if (!NT_SUCCESS(status)) return status;
    return WdfMemoryCreate(&attrs,NonPagedPoolNx,'r7tM',
        sizeof(WDI_MESSAGE_HEADER)+MT_WDI_RADIO_NOTICE_BYTES,&scan->radio_status,NULL);
}

VOID MtCxEnablePort(WDFDEVICE device, WDI_PORT_ID port)
{
    MT_CX_TASKS *scan = MtGetTasks(device);
    WdfSpinLockAcquire(scan->lock);
    scan->port = port;
    scan->port_ready = TRUE;
    WdfSpinLockRelease(scan->lock);
}

VOID MtCxEnableRadio(WDFDEVICE device)
{
    MT_CX_TASKS *scan = MtGetTasks(device);
    WdfSpinLockAcquire(scan->lock);
    scan->radio_ready = TRUE; /* D0 admits radio commands even when software disabled RF. */
    WdfSpinLockRelease(scan->lock);
}

static VOID MtCxStopRadio(WDFDEVICE device,BOOLEAN forget_port)
{
    MT_CX_TASKS *scan = MtGetTasks(device);
    if (!scan || !scan->work) return;
    WdfSpinLockAcquire(scan->lock);
    scan->radio_ready = FALSE;
    if (forget_port) scan->port_ready = FALSE;
    scan->cancelled = TRUE;
    WdfSpinLockRelease(scan->lock);
    WdfWorkItemFlush(scan->work);
    MtCxPacketsStop(device);
}

VOID MtCxSuspendRadio(WDFDEVICE device)
{
    MtCxStopRadio(device,FALSE);
}

VOID MtCxQuiesceTasks(WDFDEVICE device)
{
    MtCxStopRadio(device,TRUE);
}

static uint32_t le16(const uint8_t *p) {return (uint32_t)p[0]|(uint32_t)p[1]<<8;}
static uint32_t le32(const uint8_t *p) {return le16(p)|le16(p+2)<<16;}

static VOID MtCxComplete(WIFIREQUEST request, NTSTATUS status, BOOLEAN started)
{
    UINT in_size, out_size;
    WDI_MESSAGE_HEADER *header;
    uint8_t *tlv;
    UINT bytes;
    if (!NT_SUCCESS(status)) {
        WifiRequestComplete(request, status, 0);
        return;
    }
    header = WifiRequestGetInOutBuffer(request, &in_size, &out_size);
    bytes = sizeof(*header)+(started ? 8u : 0u);
    if (!header || out_size<bytes) {
        WifiRequestSetBytesNeeded(request, bytes);
        WifiRequestComplete(request, STATUS_BUFFER_OVERFLOW, 0);
        return;
    }
    header->Reserved = 0;
    header->Status = STATUS_SUCCESS;
    if (started) {
        tlv = (uint8_t *)(header+1);
        RtlZeroMemory(tlv, 8);
        tlv[0] = WDI_TLV_STATUS;
        tlv[2] = sizeof(UINT32);
    }
    WifiRequestComplete(request, STATUS_SUCCESS, bytes);
}

VOID MtCxTaskCommand(WDFDEVICE device, WIFIREQUEST request)
{
    MT_CX_TASKS *scan = MtGetTasks(device);
    UINT in_size, out_size;
    UINT16 id = WifiRequestGetMessageId(request);
    const WDI_MESSAGE_HEADER *header = WifiRequestGetInOutBuffer(request, &in_size, &out_size);
    const uint8_t *tlvs;
    UINT bytes, required;
    mt_scan_filter filter={0};
    BOOLEAN can_admit,requested_radio_on=FALSE;
    NTSTATUS status = STATUS_INVALID_PARAMETER;

    if (!header || in_size<sizeof(*header)) {
        MtCxComplete(request, status, FALSE);
        return;
    }
    tlvs = (const uint8_t *)(header+1);
    bytes = in_size-sizeof(*header);
    if (id==WDI_TASK_SCAN) {
        enum mt_scan_result parsed = mt_scan_parse(&filter,MtCxRadioConfig.primary,tlvs,bytes);
        if (parsed!=MT_SCAN_OK) {
            MtCxComplete(request, parsed==MT_SCAN_UNSUPPORTED ? STATUS_NOT_SUPPORTED : status, FALSE);
            return;
        }
    } else if (id==WDI_ABORT_TASK) {
        if (bytes==14 && le16(tlvs)==MT_SCAN_CANCEL && le16(tlvs+2)==10) {
            uint32_t oid=le32(tlvs+4);
            if (out_size<sizeof(*header)) {
                WifiRequestSetBytesNeeded(request, sizeof(*header));
                MtCxComplete(request, STATUS_BUFFER_OVERFLOW, FALSE);
                return;
            }
            status = STATUS_NOT_FOUND;
            WdfSpinLockAcquire(scan->lock);
            if (scan->busy && !scan->finishing && scan->task.TransactionId==le32(tlvs+8) &&
                ((oid==OID_WDI_TASK_SCAN && scan->operation==WDI_TASK_SCAN) ||
                 (oid==OID_WDI_TASK_CONNECT && scan->operation==WDI_TASK_CONNECT)) &&
                scan->task.PortId==le16(tlvs+12)) {
                scan->cancelled = TRUE;
                status = STATUS_SUCCESS;
            }
            WdfSpinLockRelease(scan->lock);
        }
        MtCxComplete(request,status,FALSE);
        return;
    } else if (id==WDI_TASK_SET_RADIO_STATE) {
        if (!MtWdiRadioRequest(tlvs,bytes,&requested_radio_on)) {
            MtCxComplete(request,STATUS_INVALID_PARAMETER,FALSE);
            return;
        }
    } else if (id!=WDI_TASK_CONNECT && id!=WDI_TASK_DISCONNECT && id!=WDI_TASK_DOT11_RESET &&
               id!=WDI_SET_ADD_CIPHER_KEYS && id!=WDI_SET_DELETE_CIPHER_KEYS) {
        MtCxComplete(request,STATUS_NOT_SUPPORTED,FALSE);
        return;
    }
    if (!header->TransactionId) {
        MtCxComplete(request,status,FALSE);
        return;
    }
    required=sizeof(*header)+(id==WDI_TASK_SCAN ? 8u : 0u);
    if (out_size<required) {
        WifiRequestSetBytesNeeded(request,required);
        MtCxComplete(request,STATUS_BUFFER_OVERFLOW,FALSE);
        return;
    }
    WdfSpinLockAcquire(scan->lock);
    can_admit=scan->radio_ready && (id==WDI_TASK_SET_RADIO_STATE ?
        header->PortId==WDI_PORT_ID_ADAPTER : scan->port_ready && header->PortId==scan->port);
    if (can_admit && !scan->busy) {
        scan->task=*header;
        scan->task.Reserved=0;
        if (id==WDI_TASK_SCAN) scan->filter=filter;
        scan->requested_radio_on=requested_radio_on;
        scan->operation=id;
        scan->pending=request;
        scan->busy=TRUE;
        scan->cancelled=scan->finishing=FALSE;
        /* Admit one hardware task before D0 exit can flush the worker. */
        WdfWorkItemEnqueue(scan->work);
        WdfSpinLockRelease(scan->lock);
        return;
    }
    status=can_admit ? STATUS_DEVICE_BUSY : STATUS_DEVICE_NOT_READY;
    WdfSpinLockRelease(scan->lock);
    MtCxComplete(request,status,FALSE);
}

static VOID MtCxObserve(void *context,const uint8_t *data,uint32_t size)
{
    MT_CX_TASKS *scan = context;
    mt_scan_observe(&scan->filter,&scan->results,data,size);
}

static BOOLEAN MtCxCanAccess(MT_DEVICE *ctx)
{
    return ctx->powered && !ctx->removed && !ctx->failed && ctx->radio.session.ready;
}

static BOOLEAN MtCxTaskCancelled(MT_CX_TASKS *scan)
{
    BOOLEAN cancelled;
    WdfSpinLockAcquire(scan->lock);
    cancelled = scan->cancelled;
    WdfSpinLockRelease(scan->lock);
    return cancelled;
}

static NTSTATUS MtCxChangeKeys(WDFDEVICE device,MT_CX_TASKS *tasks,MT_DEVICE *ctx,WIFIREQUEST request)
{
    const ULONGLONG deadline=KeQueryInterruptTime()+500u*10000u;
    const BOOLEAN install=tasks->operation==WDI_SET_ADD_CIPHER_KEYS;
    UINT in_size,out_size;
    const WDI_MESSAGE_HEADER *header=WifiRequestGetInOutBuffer(request,&in_size,&out_size);
    mt_radio_session *radio=&ctx->radio.session;
    MT_WDI_KEYS keys={0};
    LARGE_INTEGER delay;
    NTSTATUS status=STATUS_DEVICE_NOT_READY;
    if (!header || in_size<sizeof(*header)) return STATUS_INVALID_PARAMETER;
    delay.QuadPart=-20000;
    WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
    if (MtCxCanAccess(ctx) && radio->station_bound) {
        status=MtWdiCipherKeys(&keys,radio->join.bssid,WifiDeviceGetOsWdiVersion(device),install,
            (const uint8_t *)(header+1),in_size-sizeof(*header));
    }
    WdfWaitLockRelease(ctx->lifecycle_lock);
    if (NT_SUCCESS(status)) for (;;) {
        int error;
        if (MtCxTaskCancelled(tasks)) {status=STATUS_CANCELLED;break;}
        WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
        if (!MtCxCanAccess(ctx)) {
            WdfWaitLockRelease(ctx->lifecycle_lock);
            status=STATUS_DEVICE_NOT_READY;
            break;
        }
        ctx->writes_enabled=TRUE;
        error=mt_radio_station_change_keys(radio,keys.keys,keys.count,install);
        if (error==MT_PENDING)
            (void)mt_radio_station_poll(radio,ctx->radio_scratch,sizeof(ctx->radio_scratch),
                tasks->record,sizeof(tasks->record));
        ctx->writes_enabled=FALSE;
        WdfWaitLockRelease(ctx->lifecycle_lock);
        if (error!=MT_PENDING) {
            status=error==MT_OK ? STATUS_SUCCESS : error==MT_INVALID ? STATUS_INVALID_DEVICE_STATE : STATUS_DEVICE_HARDWARE_ERROR;
            break;
        }
        if (KeQueryInterruptTime()>=deadline) {status=STATUS_IO_TIMEOUT;break;}
        (void)KeDelayExecutionThread(KernelMode,FALSE,&delay);
    }
    RtlSecureZeroMemory(&keys,sizeof(keys));
    return status;
}

static NTSTATUS MtCxCancelJoin(WDFDEVICE device,MT_CX_TASKS *tasks,MT_DEVICE *ctx,UINT16 reason)
{
    const ULONGLONG deadline=KeQueryInterruptTime()+500u*10000u;
    LARGE_INTEGER delay;
    delay.QuadPart=-20000;
    MtCxPacketsStop(device);
    for (;;) {
        int error;
        WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
        if (!MtCxCanAccess(ctx)) {
            WdfWaitLockRelease(ctx->lifecycle_lock);
            return STATUS_DEVICE_NOT_READY;
        }
        ctx->writes_enabled=TRUE;
        error=reason ? mt_radio_station_disconnect(&ctx->radio.session,reason) :
                       mt_radio_station_cancel(&ctx->radio.session);
        if (error==MT_PENDING) {
            if (KeQueryInterruptTime()>=deadline) {
                /* DMA might still own the station request. Keep the usual
                 * firmware/DMA stop fence instead of recycling that slot. */
                (void)mt_radio_stop(&ctx->radio.session);
                error=MT_FW_TIMEOUT;
            } else {
                (void)mt_radio_station_poll(&ctx->radio.session,ctx->radio_scratch,
                    sizeof(ctx->radio_scratch),tasks->record,sizeof(tasks->record));
            }
        }
        ctx->writes_enabled=FALSE;
        WdfWaitLockRelease(ctx->lifecycle_lock);
        if (error!=MT_PENDING) return error ? STATUS_DEVICE_HARDWARE_ERROR : STATUS_SUCCESS;
        (void)KeDelayExecutionThread(KernelMode,FALSE,&delay);
    }
}

static NTSTATUS MtCxAttempt(WDFDEVICE device,MT_CX_TASKS *tasks,MT_DEVICE *ctx,const MT_WDI_CANDIDATE *bss,
    ULONGLONG deadline,BOOLEAN *begun,WDI_ASSOC_STATUS *outcome)
{
    mt_radio_session *radio=&ctx->radio.session;
    uint32_t phase=MT_STATION_IDLE,assoc_bytes=0;
    int error;
    LARGE_INTEGER delay;
    delay.QuadPart=-20000;
    *begun=FALSE;
    *outcome=WDI_ASSOC_STATUS_FAILURE;
    if (MtCxTaskCancelled(tasks)) {
        *outcome=WDI_ASSOC_STATUS_ABORTED;
        return STATUS_CANCELLED;
    }
    WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
    if (!MtCxCanAccess(ctx)) {
        WdfWaitLockRelease(ctx->lifecycle_lock);
        return STATUS_DEVICE_NOT_READY;
    }
    ctx->writes_enabled=TRUE;
    error=mt_radio_station_begin(radio,bss->bssid,tasks->connect.ssid,tasks->connect.ssid_bytes,
        bss->beacon,bss->beacon_bytes);
    if (!error) MtCxPacketsArm(device,radio);
    ctx->writes_enabled=FALSE;
    WdfWaitLockRelease(ctx->lifecycle_lock);
    if (error) return error==MT_INVALID ? STATUS_NOT_SUPPORTED : STATUS_DEVICE_HARDWARE_ERROR;
    *begun=TRUE;

    while (KeQueryInterruptTime()<deadline) {
        if (MtCxTaskCancelled(tasks)) {
            *outcome=WDI_ASSOC_STATUS_ABORTED;
            return STATUS_CANCELLED;
        }
        WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
        if (!MtCxCanAccess(ctx)) {
            WdfWaitLockRelease(ctx->lifecycle_lock);
            return STATUS_DEVICE_NOT_READY;
        }
        ctx->writes_enabled=TRUE;
        error=mt_radio_station_step(radio);
        if (error==MT_PENDING || error==MT_FULL)
            (void)mt_radio_station_poll(radio,ctx->radio_scratch,sizeof(ctx->radio_scratch),
                tasks->record,sizeof(tasks->record));
        phase=radio->join.phase;assoc_bytes=radio->join.request_bytes;
        ctx->writes_enabled=FALSE;
        WdfWaitLockRelease(ctx->lifecycle_lock);
        if (phase==MT_STATION_REFUSED) {
            *outcome=assoc_bytes ? WDI_ASSOC_STATUS_ASSOC_FAILED_BY_PEER : WDI_ASSOC_STATUS_AUTH_FAILED_BY_PEER;
            return STATUS_UNSUCCESSFUL;
        }
        if (!error) {
            *outcome=WDI_ASSOC_STATUS_SUCCESS;
            return STATUS_SUCCESS;
        }
        if (error!=MT_PENDING && error!=MT_FULL) return STATUS_DEVICE_HARDWARE_ERROR;
        (void)KeDelayExecutionThread(KernelMode,FALSE,&delay);
    }
    *outcome=phase<MT_STATION_ASSOC_READY ? WDI_ASSOC_STATUS_NO_AUTH_RESPONSE : WDI_ASSOC_STATUS_NO_ASSOC_RESPONSE;
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS MtCxNotifyAssociation(WDFDEVICE device,MT_CX_TASKS *tasks,MT_DEVICE *ctx,
    const MT_WDI_CANDIDATE *candidate,WDI_ASSOC_STATUS outcome,BOOLEAN begun)
{
    uint8_t *output=NULL;
    ULONG bytes=0;
    WDFMEMORY view;
    WDI_MESSAGE_HEADER *header;
    NTSTATUS status;
    WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
    status=MtWdiAssociationResult(begun ? &ctx->radio.session.join : NULL,
        candidate,tasks->peer_version,outcome,&output,&bytes);
    WdfWaitLockRelease(ctx->lifecycle_lock);
    if (!NT_SUCCESS(status)) return status;
    if (!output || bytes<sizeof(*header)) {
        MtWdiFreeResult(output);
        return STATUS_DATA_ERROR;
    }
    header=(WDI_MESSAGE_HEADER *)output;
    *header=tasks->task;
    header->Status=STATUS_SUCCESS;
    header->TransactionId=WDI_TRANSACTION_ID_UNSOLICIT;
    status=WdfMemoryCreatePreallocated(WDF_NO_OBJECT_ATTRIBUTES,output,bytes,&view);
    if (NT_SUCCESS(status)) {
        if (outcome==WDI_ASSOC_STATUS_SUCCESS) MtCxPacketsPrepareAssociation(device);
        WifiDeviceReceiveIndication(device,WDI_INDICATION_ASSOCIATION_RESULT,view);
        WdfObjectDelete(view);
    }
    MtWdiFreeResult(output);
    return status;
}

static NTSTATUS MtCxConnect(WDFDEVICE device,MT_CX_TASKS *tasks,MT_DEVICE *ctx,WIFIREQUEST request,BOOLEAN *started)
{
    const ULONGLONG deadline=KeQueryInterruptTime()+8000u*10000u;
    UINT in_size,out_size;
    const WDI_MESSAGE_HEADER *header=WifiRequestGetInOutBuffer(request,&in_size,&out_size);
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    *started=FALSE;
    tasks->peer_version=WifiDeviceGetOsWdiVersion(device);
    if (header && in_size>=sizeof(*header)) status=MtWdiSelectCandidates(&tasks->connect,tasks->peer_version,
        MtCxRadioConfig.primary,(const uint8_t *)(header+1),in_size-sizeof(*header));
    if (NT_SUCCESS(status)) {
        WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
        if (!MtCxCanAccess(ctx)) status=STATUS_DEVICE_NOT_READY;
        else if (ctx->radio.session.join.phase!=MT_STATION_IDLE) status=STATUS_DEVICE_BUSY;
        WdfWaitLockRelease(ctx->lifecycle_lock);
    }
    if (MtCxTaskCancelled(tasks)) status=STATUS_CANCELLED;
    MtCxComplete(request,status,FALSE);
    if (!NT_SUCCESS(status)) return status;
    *started=TRUE;
    status=STATUS_UNSUCCESSFUL;
    for (UINT32 i=0;i<tasks->connect.count && KeQueryInterruptTime()<deadline;++i) {
        const MT_WDI_CANDIDATE *bss=&tasks->connect.candidates[i];
        ULONGLONG until=KeQueryInterruptTime()+850u*10000u;
        WDI_ASSOC_STATUS outcome;
        BOOLEAN begun;
        NTSTATUS indicated,rollback;
        if (until>deadline) until=deadline;
        status=MtCxAttempt(device,tasks,ctx,bss,until,&begun,&outcome);
        if (NT_SUCCESS(status)) {
            WdfSpinLockAcquire(tasks->lock);
            tasks->finishing=TRUE;
            if (tasks->cancelled) {
                status=STATUS_CANCELLED;
                outcome=WDI_ASSOC_STATUS_ABORTED;
            }
            WdfSpinLockRelease(tasks->lock);
        }
        indicated=MtCxNotifyAssociation(device,tasks,ctx,bss,outcome,begun);
        if (NT_SUCCESS(status) && NT_SUCCESS(indicated)) {
            MtCxPacketsAssociated(device);
            return STATUS_SUCCESS;
        }
        rollback=begun ? MtCxCancelJoin(device,tasks,ctx,0) : STATUS_SUCCESS;
        if (!NT_SUCCESS(rollback)) return rollback;
        if (!NT_SUCCESS(indicated)) return indicated;
        if (status==STATUS_CANCELLED || status==STATUS_DEVICE_NOT_READY || status==STATUS_DEVICE_HARDWARE_ERROR)
            return status;
    }
    return status;
}

static NTSTATUS MtCxDisconnect(WDFDEVICE device,MT_CX_TASKS *tasks,MT_DEVICE *ctx,WIFIREQUEST request,BOOLEAN *started)
{
    UINT in_size,out_size;
    const WDI_MESSAGE_HEADER *header=WifiRequestGetInOutBuffer(request,&in_size,&out_size);
    const uint32_t version=WifiDeviceGetOsWdiVersion(device);
    MT_WDI_DISCONNECT peer={0};
    const mt_radio_session *radio=&ctx->radio.session;
    BOOLEAN leaving=FALSE;
    WDFMEMORY view=NULL;
    uint8_t *output=NULL;
    ULONG bytes=0;
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    if (header && in_size>=sizeof(*header))
        status=MtWdiDisconnectPeer(&peer,version,(const uint8_t *)(header+1),in_size-sizeof(*header));
    if (NT_SUCCESS(status)) {
        WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
        if (!MtCxCanAccess(ctx)) status=STATUS_DEVICE_NOT_READY;
        else if (radio->join.phase!=MT_STATION_IDLE) {
            if (RtlCompareMemory(radio->join.bssid,peer.bssid.Address,6)!=6) status=STATUS_NOT_FOUND;
            else leaving=radio->station_bound!=0;
        }
        WdfWaitLockRelease(ctx->lifecycle_lock);
    }
    if (NT_SUCCESS(status) && leaving) {
        status=MtWdiDisassociation(&peer.bssid,version,&output,&bytes);
        if (NT_SUCCESS(status)) {
            WDI_MESSAGE_HEADER *notice=(WDI_MESSAGE_HEADER *)output;
            *notice=tasks->task;
            notice->Status=STATUS_SUCCESS;
            notice->TransactionId=WDI_TRANSACTION_ID_UNSOLICIT;
            status=WdfMemoryCreatePreallocated(WDF_NO_OBJECT_ATTRIBUTES,output,bytes,&view);
        }
    }
    if (MtCxTaskCancelled(tasks)) status=STATUS_CANCELLED;
    *started=NT_SUCCESS(status);
    MtCxComplete(request,status,FALSE);
    if (*started) {
        status=MtCxCancelJoin(device,tasks,ctx,peer.reason);
        if (NT_SUCCESS(status) && view)
            WifiDeviceReceiveIndication(device,WDI_INDICATION_DISASSOCIATION,view);
    }
    if (view) WdfObjectDelete(view);
    if (output) MtWdiFreeResult(output);
    return status;
}

static NTSTATUS MtCxResetPort(WDFDEVICE device,MT_CX_TASKS *tasks,MT_DEVICE *ctx,WIFIREQUEST request,BOOLEAN *started)
{
    UINT in_size,out_size;
    const WDI_MESSAGE_HEADER *header=WifiRequestGetInOutBuffer(request,&in_size,&out_size);
    NTSTATUS status=STATUS_INVALID_PARAMETER;
    BOOLEAN running=FALSE;
    if (header && in_size>=sizeof(*header))
        status=MtWdiValidateReset(WifiDeviceGetOsWdiVersion(device),(const uint8_t *)(header+1),
                                 in_size-sizeof(*header));
    if (NT_SUCCESS(status)) {
        WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
        running=MtCxCanAccess(ctx);
        if (!running && !(ctx->powered && !ctx->removed && !ctx->failed && ctx->software_radio_off))
            status=STATUS_DEVICE_NOT_READY;
        WdfWaitLockRelease(ctx->lifecycle_lock);
    }
    if (MtCxTaskCancelled(tasks)) status=STATUS_CANCELLED;
    *started=NT_SUCCESS(status);
    MtCxComplete(request,status,FALSE);
    return *started && running ? MtCxCancelJoin(device,tasks,ctx,0) : status;
}

static NTSTATUS MtCxChangeRadio(WDFDEVICE device,MT_CX_TASKS *tasks,WIFIREQUEST request,BOOLEAN *started)
{
    const BOOLEAN enabled=tasks->requested_radio_on;
    BOOLEAN changed;
    NTSTATUS status=MtCxTaskCancelled(tasks) ? STATUS_CANCELLED : STATUS_SUCCESS;
    *started=NT_SUCCESS(status);
    MtCxComplete(request,status,FALSE);
    if (!*started) return status;
    if (!enabled) MtCxPacketsStop(device);
    status=MtSetManagedRadio(device,enabled,&changed);
    if (NT_SUCCESS(status) && changed) {
        WDI_MESSAGE_HEADER *header=WdfMemoryGetBuffer(tasks->radio_status,NULL);
        *header=tasks->task;
        header->Status=STATUS_SUCCESS;
        header->TransactionId=WDI_TRANSACTION_ID_UNSOLICIT;
        MtWdiRadioNotice((uint8_t *)(header+1),enabled);
        WifiDeviceReceiveIndication(device,WDI_INDICATION_RADIO_STATUS,tasks->radio_status);
    }
    return status;
}

static VOID MtCxFinishTask(WDFDEVICE device,MT_CX_TASKS *tasks,UINT16 indication,
    NTSTATUS status,BOOLEAN started)
{
    WdfSpinLockAcquire(tasks->lock);
    tasks->finishing=TRUE;
    if (tasks->cancelled && NT_SUCCESS(status)) status=STATUS_CANCELLED;
    WdfSpinLockRelease(tasks->lock);
    if (started) {
        WDI_MESSAGE_HEADER *complete=WdfMemoryGetBuffer(tasks->completion,NULL);
        *complete=tasks->task;
        complete->Status=status;
        WifiDeviceReceiveIndication(device,indication,tasks->completion);
    }
    WdfSpinLockAcquire(tasks->lock);
    tasks->busy=FALSE;
    WdfSpinLockRelease(tasks->lock);
}

static NTSTATUS MtCxCollect(MT_CX_TASKS *scan, MT_DEVICE *ctx)
{
    const ULONGLONG until = KeQueryInterruptTime()+(ULONGLONG)scan->filter.dwell_ms*10000u;
    LARGE_INTEGER delay;
    delay.QuadPart = -20000;
    do {
        int error = MT_PENDING;
        BOOLEAN ready;
        if (MtCxTaskCancelled(scan)) return STATUS_CANCELLED;
        WdfWaitLockAcquire(ctx->lifecycle_lock, NULL);
        if (!MtCxCanAccess(ctx)) {
            WdfWaitLockRelease(ctx->lifecycle_lock);
            return STATUS_DEVICE_NOT_READY;
        }
        ctx->writes_enabled = TRUE;
        for (unsigned i=0; i<16; ++i) {
            error = mt_radio_station_poll(&ctx->radio.session,ctx->radio_scratch,sizeof(ctx->radio_scratch),
                                         scan->record,sizeof(scan->record));
            if (error && (error!=MT_INVALID || !ctx->radio.session.ready)) break;
        }
        ready = MtCxCanAccess(ctx);
        ctx->writes_enabled = FALSE;
        WdfWaitLockRelease(ctx->lifecycle_lock);
        if (!ready) return STATUS_DEVICE_HARDWARE_ERROR;
        if (error!=MT_OK && error!=MT_PENDING && error!=MT_INVALID) return STATUS_DEVICE_HARDWARE_ERROR;
        if (error==MT_PENDING) (void)KeDelayExecutionThread(KernelMode,FALSE,&delay);
    } while (KeQueryInterruptTime()<until);
    return STATUS_SUCCESS;
}

static VOID MtCxWork(WDFWORKITEM work)
{
    WDFDEVICE device = WdfWorkItemGetParentObject(work);
    MT_DEVICE *ctx = MtGetDevice(device);
    MT_CX_TASKS *scan = MtGetTasks(device);
    WIFIREQUEST request;
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    BOOLEAN started = FALSE;
    int error;

    WdfSpinLockAcquire(scan->lock);
    request = scan->pending;
    scan->pending = NULL;
    WdfSpinLockRelease(scan->lock);
    if (scan->operation==WDI_TASK_CONNECT) {
        status=MtCxConnect(device,scan,ctx,request,&started);
        MtCxFinishTask(device,scan,WDI_INDICATION_CONNECT_COMPLETE,status,started);
        return;
    }
    if (scan->operation==WDI_TASK_DISCONNECT) {
        status=MtCxDisconnect(device,scan,ctx,request,&started);
        MtCxFinishTask(device,scan,WDI_INDICATION_DISCONNECT_COMPLETE,status,started);
        return;
    }
    if (scan->operation==WDI_SET_ADD_CIPHER_KEYS || scan->operation==WDI_SET_DELETE_CIPHER_KEYS) {
        status=MtCxChangeKeys(device,scan,ctx,request);
        /* A set property only has an M3 response. Release command admission
         * before notifying Windows, which may submit the next key at once. */
        MtCxFinishTask(device,scan,0,status,FALSE);
        MtCxComplete(request,status,FALSE);
        return;
    }
    if (scan->operation==WDI_TASK_DOT11_RESET) {
        status=MtCxResetPort(device,scan,ctx,request,&started);
        MtCxFinishTask(device,scan,WDI_INDICATION_DOT11_RESET_COMPLETE,status,started);
        return;
    }
    if (scan->operation==WDI_TASK_SET_RADIO_STATE) {
        status=MtCxChangeRadio(device,scan,request,&started);
        MtCxFinishTask(device,scan,WDI_INDICATION_SET_RADIO_STATE_COMPLETE,status,started);
        return;
    }
    if (MtCxTaskCancelled(scan)) status = STATUS_CANCELLED;
    else {
        WdfWaitLockAcquire(ctx->lifecycle_lock, NULL);
        if (MtCxCanAccess(ctx)) {
            scan->results.count = 0;
            ctx->writes_enabled = TRUE;
            error = mt_radio_survey_begin(&ctx->radio.session,MtCxObserve,scan);
            ctx->writes_enabled = FALSE;
            status = error ? STATUS_DEVICE_HARDWARE_ERROR : STATUS_SUCCESS;
        }
        WdfWaitLockRelease(ctx->lifecycle_lock);
    }
    started = NT_SUCCESS(status);
    MtCxComplete(request,status,started);
    if (started) {
        status = MtCxCollect(scan,ctx);
        WdfWaitLockAcquire(ctx->lifecycle_lock, NULL);
        if (MtCxCanAccess(ctx)) {
            ctx->writes_enabled = TRUE;
            error = mt_radio_survey_end(&ctx->radio.session);
            ctx->writes_enabled = FALSE;
            if (error && NT_SUCCESS(status)) status = STATUS_DEVICE_HARDWARE_ERROR;
        }
        WdfWaitLockRelease(ctx->lifecycle_lock);
    }

    WdfSpinLockAcquire(scan->lock);
    scan->finishing = TRUE;
    if (scan->cancelled && NT_SUCCESS(status)) status = STATUS_CANCELLED;
    WdfSpinLockRelease(scan->lock);
    if (started) {
        if (NT_SUCCESS(status) && scan->results.count) {
            WDI_MESSAGE_HEADER *bss = WdfMemoryGetBuffer(scan->bss_buffer,NULL);
            uint32_t bytes = mt_scan_encode(&scan->filter,&scan->results,(uint8_t *)(bss+1),MT_SCAN_MAX_TLVS);
            if (bytes) {
                *bss = scan->task;
                bss->Status = STATUS_SUCCESS;
                bss->TransactionId = WDI_TRANSACTION_ID_UNSOLICIT;
                /* Pass only the initialized prefix to WiFiCx. */
                WDFMEMORY view;
                status = WdfMemoryCreatePreallocated(WDF_NO_OBJECT_ATTRIBUTES,bss,sizeof(*bss)+bytes,&view);
                if (NT_SUCCESS(status)) {
                    WifiDeviceReceiveIndication(device,WDI_INDICATION_BSS_ENTRY_LIST,view);
                    WdfObjectDelete(view);
                }
            } else status = STATUS_DATA_ERROR;
        }
    }
    MtCxFinishTask(device,scan,WDI_INDICATION_SCAN_COMPLETE,status,started);
}
