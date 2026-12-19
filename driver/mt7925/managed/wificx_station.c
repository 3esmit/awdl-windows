/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "../device.h"
#include <netadaptercx.h>
#include <netiodef.h>
#include <wificx.h>
#include "managed_station.h"
#include "scan.h"
#include "wificx_scan.h"

static EVT_WIFI_DEVICE_CREATE_ADAPTER MtCxCreateStation;
static EVT_WIFI_DEVICE_CREATE_WIFIDIRECTDEVICE MtCxCreateWifiDirect;
static EVT_NET_ADAPTER_CREATE_TXQUEUE MtCxCreateTxQueue;
static EVT_NET_ADAPTER_CREATE_RXQUEUE MtCxCreateRxQueue;
static EVT_PACKET_QUEUE_ADVANCE MtCxDiscardTx;
static EVT_PACKET_QUEUE_ADVANCE MtCxNoRx;
static EVT_PACKET_QUEUE_CANCEL MtCxCancelTx;
static EVT_PACKET_QUEUE_CANCEL MtCxCancelRx;
static EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED MtCxQueueNotification;

NTSTATUS MtCxConfigureDeviceInit(PWDFDEVICE_INIT init)
{
    NTSTATUS status = NetDeviceInitConfig(init);
    return NT_SUCCESS(status) ? WifiDeviceInitConfig(init) : status;
}

NTSTATUS MtCxInitializeDevice(WDFDEVICE device)
{
    WIFI_DEVICE_CONFIG config;
    NTSTATUS status = MtCxScanInitialize(device);
    if (!NT_SUCCESS(status)) return status;
    WIFI_DEVICE_CONFIG_INIT(&config, WDI_VERSION_LATEST, MtCxScanCommand,
                            MtCxCreateStation, MtCxCreateWifiDirect);
    return WifiDeviceInitialize(device, &config);
}

NTSTATUS MtCxPublishCapabilities(WDFDEVICE device, uint32_t primary, uint32_t streams)
{
    static const UINT16 ofdmRates[] = {12, 18, 24, 36, 48, 72, 96, 108};
    WIFI_DEVICE_CAPABILITIES capabilities;
    WIFI_STATION_CAPABILITIES stationCapabilities;
    WIFI_BAND_CAPABILITIES bands = {0};
    WIFI_BAND_INFO band = {0};
    WIFI_PHY_CAPABILITIES phys = {0};
    WIFI_PHY_INFO phy = {0};
    WDI_CHANNEL_MAPPING_ENTRY channel = {0};
    WDI_PHY_TYPE ofdm = WDI_PHY_TYPE_OFDM;
    UINT32 width = 20;
    NTSTATUS status;

    if (!streams || streams > 2 || primary <= 14 || primary > 165)
        return STATUS_DEVICE_NOT_READY;

    WIFI_DEVICE_CAPABILITIES_INIT(&capabilities);
    capabilities.HardwareRadioState = TRUE;
    capabilities.SoftwareRadioState = TRUE;
    capabilities.NumRxStreams = (UINT8)streams;
    capabilities.NumTxStreams = (UINT8)streams;
    status = WifiDeviceSetDeviceCapabilities(device, &capabilities);
    if (!NT_SUCCESS(status)) return status;

    /* Do not advertise an authentication or cipher capability before Windows
     * can install the associated keys and authorize the actual hardware port. */
    WIFI_STATION_CAPABILITIES_INIT(&stationCapabilities);
    stationCapabilities.ScanSSIDListSize = MT_SCAN_MAX_SSIDS;
    stationCapabilities.DesiredSSIDListSize = 1;
    status = WifiDeviceSetStationCapabilities(device, &stationCapabilities);
    if (!NT_SUCCESS(status)) return status;

    channel.ChannelNumber = primary;
    channel.ChannelCenterFrequency = 5000u + 5u * channel.ChannelNumber;
    band.BandID = WDI_BAND_ID_5000;
    band.BandState = TRUE;
    band.NumValidPhyTypes = 1;
    band.ValidPhyTypeList = &ofdm;
    band.NumValidChannelTypes = 1;
    band.ValidChannelTypes = &channel;
    band.NumChannelWidths = 1;
    band.ChannelWidthList = &width;
    bands.Size = sizeof(bands);
    bands.NumBands = 1;
    bands.BandInfoList = &band;
    status = WifiDeviceSetBandCapabilities(device, &bands);
    if (!NT_SUCCESS(status)) return status;

    phy.PhyType = ofdm;
    phy.NumberDataRateEntries = RTL_NUMBER_OF(ofdmRates);
    for (SIZE_T i = 0; i < phy.NumberDataRateEntries; ++i) {
        phy.DataRateList[i].DataRateFlag = WDI_DATA_RATE_RX_RATE | WDI_DATA_RATE_TX_RATE;
        phy.DataRateList[i].DataRateValue = ofdmRates[i];
    }
    phys.Size = sizeof(phys);
    phys.NumPhyTypes = 1;
    phys.PhyInfoList = &phy;
    return WifiDeviceSetPhyCapabilities(device, &phys);
}

static NTSTATUS MtCxCreateStation(WDFDEVICE device, NETADAPTER_INIT *init)
{
    MT_DEVICE *ctx = MtGetDevice(device);
    NET_ADAPTER_DATAPATH_CALLBACKS queues;
    NET_ADAPTER_LINK_LAYER_ADDRESS mac;
    NET_ADAPTER_LINK_LAYER_CAPABILITIES speeds;
    NET_ADAPTER_LINK_STATE disconnected;
    NET_ADAPTER_TX_CAPABILITIES tx;
    NET_ADAPTER_RX_CAPABILITIES rx;
    NETADAPTER adapter;
    ULONG port;
    NTSTATUS status;

    if (WifiAdapterInitGetType(init) != WIFI_ADAPTER_EXTENSIBLE_STATION)
        return STATUS_NOT_SUPPORTED;
    WdfWaitLockAcquire(ctx->lifecycle_lock, NULL);
    if (ctx->removed || !ctx->powered || !ctx->radio.session.station_context) {
        WdfWaitLockRelease(ctx->lifecycle_lock);
        return STATUS_DEVICE_NOT_READY;
    }
    NET_ADAPTER_LINK_LAYER_ADDRESS_INIT(&mac, sizeof(ctx->radio.session.nic.mac), ctx->radio.session.nic.mac);
    WdfWaitLockRelease(ctx->lifecycle_lock);

    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&queues, MtCxCreateTxQueue, MtCxCreateRxQueue);
    NetAdapterInitSetDatapathCallbacks(init, &queues);
    status = NetAdapterCreate(init, WDF_NO_OBJECT_ATTRIBUTES, &adapter);
    if (!NT_SUCCESS(status)) return status;
    status = WifiAdapterInitialize(adapter);
    if (!NT_SUCCESS(status)) return status;
    port = WifiAdapterGetPortId(adapter);
    if (port>=WDI_PORT_ID_ADAPTER) return STATUS_INVALID_DEVICE_STATE;

    NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&speeds, 54000000, 54000000);
    NetAdapterSetLinkLayerCapabilities(adapter, &speeds);
    NetAdapterSetPermanentLinkLayerAddress(adapter, &mac);
    NetAdapterSetCurrentLinkLayerAddress(adapter, &mac);
    NetAdapterSetLinkLayerMtuSize(adapter, 1500);
    NET_ADAPTER_TX_CAPABILITIES_INIT(&tx, 1);
    NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rx, 1514, 1);
    NetAdapterSetDataPathCapabilities(adapter, &tx, &rx);
    NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&disconnected);
    NetAdapterSetLinkState(adapter, &disconnected);
    MtCxScanEnablePort(device, (WDI_PORT_ID)port);
    status = NetAdapterStart(adapter);
    if (!NT_SUCCESS(status)) MtCxQuiesceScan(device);
    return status;
}

static NTSTATUS MtCxCreateWifiDirect(WDFDEVICE device, WIFIDIRECT_DEVICE_INIT *init)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(init);
    return STATUS_NOT_SUPPORTED;
}

static VOID MtCxReturnUnsent(const NET_RING_COLLECTION *rings)
{
    NET_RING *packets = NetRingCollectionGetPacketRing(rings);
    NET_RING *fragments = NetRingCollectionGetFragmentRing(rings);
    while (packets->BeginIndex != packets->EndIndex) {
        NetRingGetPacketAtIndex(packets, packets->BeginIndex)->Ignore = 1;
        packets->BeginIndex = NetRingIncrementIndex(packets, packets->BeginIndex);
    }
    fragments->BeginIndex = fragments->EndIndex;
}

static VOID MtCxDiscardTx(NETPACKETQUEUE queue)
{
    /* No traffic can be sent while the link is reported disconnected. */
    MtCxReturnUnsent(NetTxQueueGetRingCollection(queue));
}

static VOID MtCxCancelTx(NETPACKETQUEUE queue)
{
    MtCxDiscardTx(queue);
}

static VOID MtCxNoRx(NETPACKETQUEUE queue)
{
    UNREFERENCED_PARAMETER(queue);
}

static VOID MtCxCancelRx(NETPACKETQUEUE queue)
{
    MtCxReturnUnsent(NetRxQueueGetRingCollection(queue));
}

static VOID MtCxQueueNotification(NETPACKETQUEUE queue, BOOLEAN enabled)
{
    UNREFERENCED_PARAMETER(queue);
    UNREFERENCED_PARAMETER(enabled);
}

static NTSTATUS MtCxCreateTxQueue(NETADAPTER adapter, NETTXQUEUE_INIT *init)
{
    NET_PACKET_QUEUE_CONFIG config;
    NETPACKETQUEUE queue;
    UNREFERENCED_PARAMETER(adapter);
    NET_PACKET_QUEUE_CONFIG_INIT(&config, MtCxDiscardTx, MtCxQueueNotification, MtCxCancelTx);
    return NetTxQueueCreate(init, WDF_NO_OBJECT_ATTRIBUTES, &config, &queue);
}

static NTSTATUS MtCxCreateRxQueue(NETADAPTER adapter, NETRXQUEUE_INIT *init)
{
    NET_PACKET_QUEUE_CONFIG config;
    NETPACKETQUEUE queue;
    UNREFERENCED_PARAMETER(adapter);
    NET_PACKET_QUEUE_CONFIG_INIT(&config, MtCxNoRx, MtCxQueueNotification, MtCxCancelRx);
    return NetRxQueueCreate(init, WDF_NO_OBJECT_ATTRIBUTES, &config, &queue);
}
