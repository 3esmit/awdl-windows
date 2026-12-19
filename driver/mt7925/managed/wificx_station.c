/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "../device.h"
#include <netadaptercx.h>
#include <netiodef.h>
#include <wificx.h>
#include "managed_station.h"
#include "scan.h"
#include "wificx_tasks.h"
#include "wificx_packets.h"

static EVT_WIFI_DEVICE_CREATE_ADAPTER MtCxCreateStation;
static EVT_WIFI_DEVICE_CREATE_WIFIDIRECTDEVICE MtCxCreateWifiDirect;

NTSTATUS MtCxConfigureDeviceInit(PWDFDEVICE_INIT init)
{
    NTSTATUS status = NetDeviceInitConfig(init);
    return NT_SUCCESS(status) ? WifiDeviceInitConfig(init) : status;
}

NTSTATUS MtCxInitializeDevice(WDFDEVICE device)
{
    WIFI_DEVICE_CONFIG config;
    NTSTATUS status = MtCxTaskInitialize(device);
    if (!NT_SUCCESS(status)) return status;
    status=MtCxPacketsInitialize(device);
    if (!NT_SUCCESS(status)) return status;
    WIFI_DEVICE_CONFIG_INIT(&config, WDI_VERSION_LATEST, MtCxTaskCommand,
                            MtCxCreateStation, MtCxCreateWifiDirect);
    return WifiDeviceInitialize(device, &config);
}

NTSTATUS MtCxPublishCapabilities(WDFDEVICE device, uint32_t primary, uint32_t streams)
{
    static const UINT16 ofdmRates[] = {12, 18, 24, 36, 48, 72, 96, 108};
    DOT11_AUTH_CIPHER_PAIR wpa2 = {DOT11_AUTH_ALGO_RSNA_PSK,DOT11_CIPHER_ALGO_CCMP};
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

    WIFI_STATION_CAPABILITIES_INIT(&stationCapabilities);
    stationCapabilities.ScanSSIDListSize = MT_SCAN_MAX_SSIDS;
    stationCapabilities.DesiredSSIDListSize = 1;
    stationCapabilities.KeyMappingTableSize = 1;
    stationCapabilities.DefaultKeyTableSize = 1;
    stationCapabilities.NumSupportedUnicastAlgorithms = 1;
    stationCapabilities.UnicastAlgorithmsList = &wpa2;
    stationCapabilities.NumSupportedMulticastDataAlgorithms = 1;
    stationCapabilities.MulticastDataAlgorithmsList = &wpa2;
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
    status=MtCxPacketsBindAdapter(device,adapter);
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
    NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rx, MT_STATION_ETH_BYTES+4u, 1);
    NetAdapterSetDataPathCapabilities(adapter, &tx, &rx);
    NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&disconnected);
    NetAdapterSetLinkState(adapter, &disconnected);
    MtCxEnablePort(device, (WDI_PORT_ID)port);
    status = NetAdapterStart(adapter);
    if (NT_SUCCESS(status)) {
        const NET_LUID luid=NetAdapterGetNetLuid(adapter);
        MtCxPacketsAdapterReady(device,adapter);
        WdfWaitLockAcquire(ctx->lifecycle_lock,NULL);
        ctx->station_luid=luid.Value;
        WdfWaitLockRelease(ctx->lifecycle_lock);
    } else MtCxQuiesceTasks(device);
    return status;
}

static NTSTATUS MtCxCreateWifiDirect(WDFDEVICE device, WIFIDIRECT_DEVICE_INIT *init)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(init);
    return STATUS_NOT_SUPPORTED;
}
