/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#pragma once
#include <stdint.h>

#define MT_SCAN_MAX_SSIDS 8u
#define MT_SCAN_MAX_ENTRIES 16u
#define MT_SCAN_MAX_BEACON 2304u
#define MT_SCAN_MAX_TLVS (MT_SCAN_MAX_ENTRIES*(MT_SCAN_MAX_BEACON+42u))

/* Values from the Windows 11 WiFiCx TLV model. The kernel binding checks
 * these against the WDK declarations. */
enum mt_scan_tlv {
    MT_SCAN_BSSID=0x02, MT_SCAN_VENDOR_IE=0x05, MT_SCAN_MODE=0x06, MT_SCAN_DWELL=0x07,
    MT_SCAN_ENTRY=0x08, MT_SCAN_BEACON=0x0a, MT_SCAN_SIGNAL=0x0b, MT_SCAN_CANCEL=0x2b,
    MT_SCAN_BAND_CHANNEL=0x2c, MT_SCAN_BAND_ID=0x39, MT_SCAN_CHANNEL=0x3a,
    MT_SCAN_SSID=0x3b, MT_SCAN_CHANNELS=0x41, MT_SCAN_5GHZ=2
};
enum mt_scan_result { MT_SCAN_OK=0, MT_SCAN_MALFORMED, MT_SCAN_UNSUPPORTED };

typedef struct mt_scan_ssid {
    uint8_t size, bytes[32];
} mt_scan_ssid;

typedef struct mt_scan_filter {
    uint32_t channel, dwell_ms;
    uint8_t bssid[6], directed, ssid_count, wildcard;
    mt_scan_ssid ssids[MT_SCAN_MAX_SSIDS];
} mt_scan_filter;

typedef struct mt_scan_entry {
    uint8_t bssid[6];
    uint16_t bytes;
    int32_t dbm;
    uint8_t beacon[MT_SCAN_MAX_BEACON];
} mt_scan_entry;

typedef struct mt_scan_results {
    uint32_t count;
    mt_scan_entry entries[MT_SCAN_MAX_ENTRIES];
} mt_scan_results;

enum mt_scan_result mt_scan_parse(mt_scan_filter *,uint32_t channel,const uint8_t *,uint32_t);
void mt_scan_observe(const mt_scan_filter *,mt_scan_results *,const uint8_t *,uint32_t);
uint32_t mt_scan_encode(const mt_scan_filter *,const mt_scan_results *,uint8_t *,uint32_t);
