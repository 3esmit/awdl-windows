/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#pragma once

#define MT_WDI_RADIO_NOTICE_BYTES 6u

static inline BOOLEAN MtWdiRadioRequest(const uint8_t *tlv,UINT bytes,BOOLEAN *enabled)
{
    if (bytes!=5 || tlv[0]!=WDI_TLV_RADIO_STATE_PARAMETERS || tlv[1] ||
        tlv[2]!=1 || tlv[3] || tlv[4]>1) return FALSE;
    *enabled=tlv[4]!=0;
    return TRUE;
}

static inline VOID MtWdiRadioNotice(uint8_t tlv[MT_WDI_RADIO_NOTICE_BYTES],BOOLEAN enabled)
{
    tlv[0]=WDI_TLV_RADIO_STATE;tlv[1]=0;tlv[2]=2;tlv[3]=0;
    tlv[4]=TRUE;tlv[5]=enabled; /* Hardware present, software state changed. */
}
