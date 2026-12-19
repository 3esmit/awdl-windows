/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#pragma once

NTSTATUS MtCxTaskInitialize(WDFDEVICE);
VOID MtCxEnablePort(WDFDEVICE, WDI_PORT_ID);
VOID MtCxTaskCommand(WDFDEVICE, WIFIREQUEST);
