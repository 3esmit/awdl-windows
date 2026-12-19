/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#pragma once

NTSTATUS MtCxScanInitialize(WDFDEVICE);
VOID MtCxScanEnablePort(WDFDEVICE, WDI_PORT_ID);
VOID MtCxScanCommand(WDFDEVICE, WIFIREQUEST);
