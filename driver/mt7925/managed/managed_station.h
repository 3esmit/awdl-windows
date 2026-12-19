/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#pragma once

NTSTATUS MtCxConfigureDeviceInit(PWDFDEVICE_INIT init);
NTSTATUS MtCxInitializeDevice(WDFDEVICE device);
NTSTATUS MtCxPublishCapabilities(WDFDEVICE device, uint32_t primary, uint32_t streams);
NTSTATUS MtSetManagedRadio(WDFDEVICE device, BOOLEAN enabled, BOOLEAN *changed);
VOID MtCxEnableRadio(WDFDEVICE);
VOID MtCxSuspendRadio(WDFDEVICE);
VOID MtCxQuiesceTasks(WDFDEVICE device);

/* Generated from the existing pinned firmware images for the offline build. */
extern const uint8_t MtCxFirmware[];
extern const uint32_t MtCxFirmwareBytes;
extern const mt_radio_config MtCxRadioConfig;
