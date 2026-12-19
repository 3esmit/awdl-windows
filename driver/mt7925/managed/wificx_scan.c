/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "../device.h"
#include <netadaptercx.h>
#include <netiodef.h>
#include <wificx.h>
#include "managed_station.h"
#include "scan.h"
#include "wificx_scan.h"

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

typedef struct MT_CX_SCAN {
    WDFSPINLOCK lock;
    WDFWORKITEM work;
    WDFMEMORY bss_buffer, completion;
    WIFIREQUEST pending;
    WDI_MESSAGE_HEADER task;
    WDI_PORT_ID port;
    BOOLEAN enabled, busy, cancelled, finishing;
    mt_scan_filter filter;
    mt_scan_results results;
    uint8_t record[MT_DATA_RX_CAPACITY+22u];
} MT_CX_SCAN;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MT_CX_SCAN, MtGetScan)
static EVT_WDF_WORKITEM MtCxScanWork;

NTSTATUS MtCxScanInitialize(WDFDEVICE device)
{
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_WORKITEM_CONFIG config;
    MT_CX_SCAN *scan;
    NTSTATUS status;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MT_CX_SCAN);
    status = WdfObjectAllocateContext(device, &attrs, (PVOID *)&scan);
    if (!NT_SUCCESS(status)) return status;

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfSpinLockCreate(&attrs, &scan->lock);
    if (!NT_SUCCESS(status)) return status;
    WDF_WORKITEM_CONFIG_INIT(&config, MtCxScanWork);
    config.AutomaticSerialization = FALSE;
    status = WdfWorkItemCreate(&config, &attrs, &scan->work);
    if (!NT_SUCCESS(status)) return status;
    status = WdfMemoryCreate(&attrs, NonPagedPoolNx, 'b7tM',
        sizeof(WDI_MESSAGE_HEADER)+MT_SCAN_MAX_TLVS, &scan->bss_buffer, NULL);
    if (!NT_SUCCESS(status)) return status;
    return WdfMemoryCreate(&attrs, NonPagedPoolNx, 'c7tM', sizeof(WDI_MESSAGE_HEADER), &scan->completion, NULL);
}

VOID MtCxScanEnablePort(WDFDEVICE device, WDI_PORT_ID port)
{
    MT_CX_SCAN *scan = MtGetScan(device);
    WdfSpinLockAcquire(scan->lock);
    scan->port = port;
    scan->enabled = TRUE;
    WdfSpinLockRelease(scan->lock);
}

VOID MtCxQuiesceScan(WDFDEVICE device)
{
    MT_CX_SCAN *scan = MtGetScan(device);
    if (!scan || !scan->work) return;
    WdfSpinLockAcquire(scan->lock);
    scan->enabled = FALSE;
    scan->cancelled = TRUE;
    WdfSpinLockRelease(scan->lock);
    WdfWorkItemFlush(scan->work);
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

VOID MtCxScanCommand(WDFDEVICE device, WIFIREQUEST request)
{
    MT_CX_SCAN *scan = MtGetScan(device);
    UINT in_size, out_size;
    UINT16 id = WifiRequestGetMessageId(request);
    const WDI_MESSAGE_HEADER *header = WifiRequestGetInOutBuffer(request, &in_size, &out_size);
    const uint8_t *tlvs;
    UINT bytes;
    NTSTATUS status = STATUS_INVALID_PARAMETER;

    if (!header || in_size<sizeof(*header)) {
        MtCxComplete(request, status, FALSE);
        return;
    }
    tlvs = (const uint8_t *)(header+1);
    bytes = in_size-sizeof(*header);
    if (id==WDI_TASK_SCAN) {
        mt_scan_filter filter;
        enum mt_scan_result parsed = mt_scan_parse(&filter,MtCxRadioConfig.primary,tlvs,bytes);
        if (parsed!=MT_SCAN_OK || !header->TransactionId) {
            MtCxComplete(request, parsed==MT_SCAN_UNSUPPORTED ? STATUS_NOT_SUPPORTED : status, FALSE);
            return;
        }
        if (out_size<sizeof(*header)+8u) {
            WifiRequestSetBytesNeeded(request, sizeof(*header)+8u);
            MtCxComplete(request, STATUS_BUFFER_OVERFLOW, FALSE);
            return;
        }
        WdfSpinLockAcquire(scan->lock);
        if (scan->enabled && header->PortId==scan->port && !scan->busy) {
            scan->task = *header;
            scan->task.Reserved = 0;
            scan->filter = filter;
            scan->pending = request;
            scan->busy = TRUE;
            scan->cancelled = scan->finishing = FALSE;
            /* Serialize admission with D0 exit. The worker completes M3
             * before it can send BSS results or the matching M4. */
            WdfWorkItemEnqueue(scan->work);
            WdfSpinLockRelease(scan->lock);
            return;
        }
        status = scan->enabled && header->PortId==scan->port ? STATUS_DEVICE_BUSY : STATUS_DEVICE_NOT_READY;
        WdfSpinLockRelease(scan->lock);
    } else if (id==WDI_ABORT_TASK) {
        if (bytes==14 && le16(tlvs)==MT_SCAN_CANCEL && le16(tlvs+2)==10 &&
            le32(tlvs+4)==OID_WDI_TASK_SCAN) {
            if (out_size<sizeof(*header)) {
                WifiRequestSetBytesNeeded(request, sizeof(*header));
                MtCxComplete(request, STATUS_BUFFER_OVERFLOW, FALSE);
                return;
            }
            status = STATUS_NOT_FOUND;
            WdfSpinLockAcquire(scan->lock);
            if (scan->busy && !scan->finishing && scan->task.TransactionId==le32(tlvs+8) &&
                scan->task.PortId==le16(tlvs+12)) {
                scan->cancelled = TRUE;
                status = STATUS_SUCCESS;
            }
            WdfSpinLockRelease(scan->lock);
        }
    } else status = STATUS_NOT_SUPPORTED;
    MtCxComplete(request,status,FALSE);
}

static VOID MtCxObserve(void *context,const uint8_t *data,uint32_t size)
{
    MT_CX_SCAN *scan = context;
    mt_scan_observe(&scan->filter,&scan->results,data,size);
}

static BOOLEAN MtCxCanAccess(MT_DEVICE *ctx)
{
    return ctx->powered && !ctx->removed && !ctx->failed && ctx->radio.session.ready;
}

static BOOLEAN MtCxScanCancelled(MT_CX_SCAN *scan)
{
    BOOLEAN cancelled;
    WdfSpinLockAcquire(scan->lock);
    cancelled = scan->cancelled;
    WdfSpinLockRelease(scan->lock);
    return cancelled;
}

static NTSTATUS MtCxCollect(MT_CX_SCAN *scan, MT_DEVICE *ctx)
{
    const ULONGLONG until = KeQueryInterruptTime()+(ULONGLONG)scan->filter.dwell_ms*10000u;
    LARGE_INTEGER delay;
    delay.QuadPart = -20000;
    do {
        int error = MT_PENDING;
        BOOLEAN ready;
        if (MtCxScanCancelled(scan)) return STATUS_CANCELLED;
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

static VOID MtCxScanWork(WDFWORKITEM work)
{
    WDFDEVICE device = WdfWorkItemGetParentObject(work);
    MT_DEVICE *ctx = MtGetDevice(device);
    MT_CX_SCAN *scan = MtGetScan(device);
    WDI_MESSAGE_HEADER *complete;
    WIFIREQUEST request;
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    BOOLEAN started = FALSE;
    int error;

    WdfSpinLockAcquire(scan->lock);
    request = scan->pending;
    scan->pending = NULL;
    WdfSpinLockRelease(scan->lock);
    if (MtCxScanCancelled(scan)) status = STATUS_CANCELLED;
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
        complete = WdfMemoryGetBuffer(scan->completion,NULL);
        *complete = scan->task;
        complete->Status = status;
        WifiDeviceReceiveIndication(device,WDI_INDICATION_SCAN_COMPLETE,scan->completion);
    }
    WdfSpinLockAcquire(scan->lock);
    scan->busy = FALSE;
    WdfSpinLockRelease(scan->lock);
}
