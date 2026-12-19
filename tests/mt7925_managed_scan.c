/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "managed/scan.h"
#include "raw_rx.h"

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr,"scan test line %d: %s\n",__LINE__,#test);exit(EXIT_FAILURE); \
} } while (0)

static const uint8_t request[] = {
    6,0,10,0, 1,3,0,0,0,1,0,0,0,0,
    7,0,12,0, 10,0,0,0,100,0,0,0,250,0,0,0,
    0x2c,0,16,0, 0x39,0,4,0, 2,0,0,0, 0x41,0,4,0, 149,0,0,0,
    0x3b,0,3,0, 'L','a','b'
};
static mt_scan_results results;
static uint8_t output[MT_SCAN_MAX_TLVS];

static void request_test(void) {
    mt_scan_filter filter;
    uint8_t buffer[sizeof request+10];
    CHECK(mt_scan_parse(&filter,149,request,sizeof request)==MT_SCAN_OK);
    CHECK(filter.channel==149 && filter.dwell_ms==100 && filter.ssid_count==1 && !filter.wildcard);
    CHECK(filter.ssids[0].size==3 && !memcmp(filter.ssids[0].bytes,"Lab",3));
    CHECK(mt_scan_parse(&filter,44,request,sizeof request)==MT_SCAN_UNSUPPORTED);
    CHECK(mt_scan_parse(&filter,14,request,sizeof request)==MT_SCAN_MALFORMED);
    CHECK(mt_scan_parse(&filter,149,request,sizeof request-1)==MT_SCAN_MALFORMED);
    memcpy(buffer,request,sizeof request);
    buffer[5]=1;
    CHECK(mt_scan_parse(&filter,149,buffer,sizeof request)==MT_SCAN_UNSUPPORTED);
    buffer[5]=2;buffer[4]=0;
    CHECK(mt_scan_parse(&filter,149,buffer,sizeof request)==MT_SCAN_UNSUPPORTED);
    memcpy(buffer,request,sizeof request);
    buffer[26]=50;
    CHECK(mt_scan_parse(&filter,149,buffer,sizeof request)==MT_SCAN_OK && filter.dwell_ms==50);
    buffer[26]=250;buffer[16]=13;
    CHECK(mt_scan_parse(&filter,149,buffer,sizeof request)==MT_SCAN_MALFORMED);
    memcpy(buffer,request,sizeof request);
    memcpy(buffer+sizeof request,(const uint8_t[]){2,0,6,0,2,0,0,0,0,7},10);
    CHECK(mt_scan_parse(&filter,149,buffer,sizeof buffer)==MT_SCAN_OK);
    CHECK(filter.directed && filter.bssid[5]==7);
    buffer[sizeof request+4]=1;
    CHECK(mt_scan_parse(&filter,149,buffer,sizeof buffer)==MT_SCAN_MALFORMED);
}

static void bounded_dwell_scan(void) {
    uint8_t buffer[sizeof request];
    memcpy(buffer,request,sizeof request);
    buffer[22]=0xb0;buffer[23]=4; /* 1200 ms passive dwell hint. */
    buffer[26]=0xd4;buffer[27]=0x30; /* 12500 ms maximum from the host. */
    mt_scan_filter filter;
    CHECK(mt_scan_parse(&filter,149,buffer,sizeof buffer)==MT_SCAN_OK && filter.dwell_ms==500);
    buffer[26]=0xc2;buffer[27]=1; /* 450 ms maximum from the host. */
    CHECK(mt_scan_parse(&filter,149,buffer,sizeof buffer)==MT_SCAN_OK && filter.dwell_ms==450);
    buffer[22]=0;buffer[23]=0;buffer[26]=0;buffer[27]=0;
    CHECK(mt_scan_parse(&filter,149,buffer,sizeof buffer)==MT_SCAN_OK && filter.dwell_ms==250);
}

static void wildcard_channel_scan(void) {
    static const uint8_t request_all[] = {
        6,0,10,0, 1,3,0,0,0,1,0,0,0,0,
        7,0,12,0, 10,0,0,0,100,0,0,0,250,0,0,0,
        0x2c,0,12,0, 0x39,0,4,0, 2,0,0,0, 0x41,0,0,0,
    };
    mt_scan_filter filter;
    CHECK(mt_scan_parse(&filter,149,request_all,sizeof request_all)==MT_SCAN_OK);
    CHECK(filter.channel==149 && filter.dwell_ms==100);
    CHECK(mt_scan_parse(&filter,44,request_all,sizeof request_all)==MT_SCAN_OK);
    CHECK(filter.channel==44);
    uint8_t other_band[sizeof request_all];
    memcpy(other_band,request_all,sizeof request_all);
    other_band[38]=1;
    CHECK(mt_scan_parse(&filter,149,other_band,sizeof other_band)==MT_SCAN_UNSUPPORTED);
}

static unsigned beacon(uint8_t *rxd,uint8_t peer,uint8_t rcpi,uint8_t channel,uint8_t fcs) {
    const unsigned rx_header=48;
    static const uint8_t body[] = {
        0x78,0x56,0x34,0x12,0,0,0,0, 100,0, 0x11,0,
        0,3,'L','a','b', 3,1,149, 1,1,0x8c, 48,2,1,0
    };
    uint8_t *frame=rxd+rx_header;
    const unsigned size=rx_header+24+sizeof body+4u*fcs;
    memset(rxd,0,size);
    rxd[0]=(uint8_t)size;
    rxd[3]=2<<3;
    rxd[6]=4;
    rxd[13]=channel;
    rxd[44]=rcpi;
    frame[0]=0x80;
    memset(frame+4,255,6);
    frame[10]=frame[16]=2;
    frame[15]=frame[21]=peer;
    memcpy(frame+24,body,sizeof body);
    if (fcs) memset(frame+24+sizeof body,0xa5,4);
    return size;
}

static void report_frame(mt_scan_filter *filter,uint8_t *rxd,uint32_t bytes,uint32_t fcs) {
    uint8_t record[300];
    uint32_t size;
    CHECK(mt_rx_station_record(rxd,bytes,fcs,1,record,sizeof record,&size,NULL)==MT_OK);
    mt_scan_observe(filter,&results,record,size);
}

static void receive_test(void) {
    static const uint8_t first_tlv[] = {8,0,65,0, 2,0,6,0, 2,0,0,0,0,7, 10,0,27,0};
    static const uint8_t last_tlvs[] = {
        11,0,8,0, 0xce,0xff,0xff,0xff, 100,0,0,0, 0x3a,0,8,0, 149,0,0,0,2,0,0,0
    };
    uint8_t rxd[128];
    uint32_t size;
    mt_scan_filter filter;
    CHECK(mt_scan_parse(&filter,149,request,sizeof request)==MT_SCAN_OK);
    size=beacon(rxd,7,120,149,1);
    report_frame(&filter,rxd,size,1);
    CHECK(results.count==1 && results.entries[0].dbm==-50);
    size=beacon(rxd,7,94,149,0);
    report_frame(&filter,rxd,size,0);
    CHECK(results.count==1 && results.entries[0].dbm==-50);
    CHECK(mt_scan_encode(&filter,&results,output,68)==0);
    CHECK(mt_scan_encode(&filter,&results,output,sizeof output)==69);
    CHECK(!memcmp(output,first_tlv,sizeof first_tlv));
    CHECK(!memcmp(output+sizeof first_tlv,rxd+72,27));
    CHECK(!memcmp(output+sizeof first_tlv+27,last_tlvs,sizeof last_tlvs));

    size=beacon(rxd,8,120,44,0);
    report_frame(&filter,rxd,size,0);
    size=beacon(rxd,8,0,149,0);
    report_frame(&filter,rxd,size,0);
    size=beacon(rxd,8,120,149,0);
    rxd[72+16]='X';
    report_frame(&filter,rxd,size,0);
    size=beacon(rxd,8,120,149,0);
    rxd[72+19]=44;
    report_frame(&filter,rxd,size,0);
    CHECK(results.count==1);
    size=beacon(rxd,8,120,149,0);
    rxd[0]=(uint8_t)(size-1);
    report_frame(&filter,rxd,size-1,0);
    CHECK(results.count==1);

    for (uint8_t i=8;i<32;++i) {
        size=beacon(rxd,i,110,149,0);
        report_frame(&filter,rxd,size,0);
    }
    CHECK(results.count==MT_SCAN_MAX_ENTRIES);
    size=beacon(rxd,42,132,149,0);
    report_frame(&filter,rxd,size,0);
    CHECK(results.count==MT_SCAN_MAX_ENTRIES && results.entries[1].bssid[5]==42 && results.entries[1].dbm==-44);
    CHECK(mt_scan_encode(&filter,&results,output,sizeof output)==69*MT_SCAN_MAX_ENTRIES);
}

static void stale_descriptors(void) {
    mt_desc descriptors[4] = {0};
    mt_rx_ring ring = {0};
    ring.descriptors=descriptors;
    ring.count=4;ring.tail=3;ring.head=2;
    descriptors[3].ctrl=descriptors[0].ctrl=descriptors[2].ctrl=MT_DMA_DONE;
    CHECK(mt_rx_pending_count(&ring)==2);
    descriptors[1].ctrl=MT_DMA_DONE;
    CHECK(mt_rx_pending_count(&ring)==3 && ring.tail==3 && ring.head==2);
    ring.fault=MT_INVALID;
    CHECK(mt_rx_pending_count(&ring)==0);
}

int main(void) {
    request_test();
    wildcard_channel_scan();
    bounded_dwell_scan();
    receive_test();
    stale_descriptors();
    return 0;
}
