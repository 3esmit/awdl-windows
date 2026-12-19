/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#pragma once

NTSTATUS MtCxPacketsInitialize(WDFDEVICE);
NTSTATUS MtCxPacketsBindAdapter(WDFDEVICE,NETADAPTER);
VOID MtCxPacketsAdapterReady(WDFDEVICE,NETADAPTER);
VOID MtCxPacketsArm(WDFDEVICE,mt_radio_session *);
VOID MtCxPacketsPrepareAssociation(WDFDEVICE);
VOID MtCxPacketsAssociated(WDFDEVICE);
VOID MtCxPacketsStop(WDFDEVICE);
EVT_NET_ADAPTER_CREATE_TXQUEUE MtCxCreateTxQueue;
EVT_NET_ADAPTER_CREATE_RXQUEUE MtCxCreateRxQueue;
