/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "scan.h"

static uint32_t le16(const uint8_t *p) {return (uint32_t)p[0]|(uint32_t)p[1]<<8;}
static uint32_t le32(const uint8_t *p) {return le16(p)|le16(p+2)<<16;}
static void put16(uint8_t *p,uint32_t n) {p[0]=(uint8_t)n;p[1]=(uint8_t)(n>>8);}
static void put32(uint8_t *p,uint32_t n) {put16(p,n);put16(p+2,n>>16);}
static int equal(const uint8_t *a,const uint8_t *b,uint32_t n) {
    for (uint32_t i=0;i<n;++i) if (a[i]!=b[i]) return 0;
    return 1;
}
static void copy(uint8_t *out,const uint8_t *in,uint32_t n) {
    for (uint32_t i=0;i<n;++i) out[i]=in[i];
}
static int unicast(const uint8_t *p) {
    static const uint8_t zero[6]={0};
    return !(p[0]&1u) && !equal(p,zero,6);
}
static int scan_band(const uint8_t *p,uint32_t size,uint32_t channel,int *included) {
    uint32_t band=0,channels=0,hit=0;
    while (size>=4) {
        uint32_t type=le16(p),bytes=le16(p+2);
        p+=4;size-=4;
        if (bytes>size) return 0;
        if (type==MT_SCAN_BAND_ID) {
            if (bytes!=4 || band) return 0;
            band=le32(p);
        } else if (type==MT_SCAN_CHANNELS) {
            if (channels || bytes%4) return 0;
            channels=1;
            /* An empty list means all channels in this band. The managed
             * station only supports its configured channel. */
            hit=bytes==0;
            for (uint32_t i=0;i<bytes;i+=4) if (le32(p+i)==channel) hit=1;
        } else return 0;
        p+=bytes;size-=bytes;
    }
    if (size || !band || !channels) return 0;
    if (band==MT_SCAN_5GHZ && hit) *included=1;
    return 1;
}
enum mt_scan_result mt_scan_parse(mt_scan_filter *out,uint32_t channel,const uint8_t *p,uint32_t size) {
    static const uint8_t any_bssid[6]={255,255,255,255,255,255};
    mt_scan_filter filter={0};
    uint32_t mode=0,dwell=0,seen_bssid=0,seen_bands=0,passive_ms=0,max_ms=0;
    int included=0,unsupported=0;
    if (!out || !p || size>4096 || channel<36 || channel>165) return MT_SCAN_MALFORMED;
    filter.channel=channel;
    while (size>=4) {
        uint32_t type=le16(p),bytes=le16(p+2);
        p+=4;size-=4;
        if (bytes>size) return MT_SCAN_MALFORMED;
        switch (type) {
        case MT_SCAN_MODE:
            if (mode || bytes!=10 || le32(p+1)<1 || le32(p+1)>3 || p[5]>1) return MT_SCAN_MALFORMED;
            mode=1;
            if (p[0]!=1 || le32(p+1)==1) unsupported=1;
            break;
        case MT_SCAN_DWELL:
            if (dwell || bytes!=12) return MT_SCAN_MALFORMED;
            dwell=1;passive_ms=le32(p+4);max_ms=le32(p+8);
            break;
        case MT_SCAN_BSSID:
            if (seen_bssid || bytes!=6) return MT_SCAN_MALFORMED;
            seen_bssid=1;
            if (!equal(p,any_bssid,6)) {
                if (!unicast(p)) return MT_SCAN_MALFORMED;
                filter.directed=1;copy(filter.bssid,p,6);
            }
            break;
        case MT_SCAN_SSID:
            if (bytes>32 || filter.ssid_count==MT_SCAN_MAX_SSIDS) return MT_SCAN_MALFORMED;
            if (!bytes) filter.wildcard=1;
            filter.ssids[filter.ssid_count].size=(uint8_t)bytes;
            copy(filter.ssids[filter.ssid_count++].bytes,p,bytes);
            break;
        case MT_SCAN_BAND_CHANNEL:
            seen_bands=1;
            if (!scan_band(p,bytes,channel,&included)) return MT_SCAN_MALFORMED;
            break;
        case MT_SCAN_VENDOR_IE:
            /* Vendor-specific probe elements are unused for passive scans. */
            break;
        default:
            unsupported=1;
            break;
        }
        p+=bytes;size-=bytes;
    }
    if (size || !mode || !dwell) return MT_SCAN_MALFORMED;
    if (unsupported || (seen_bands && !included)) return MT_SCAN_UNSUPPORTED;
    /* WiFiCx supplies an upper dwell hint. Keep the receive filter open
     * only as long as both the driver and Windows allow. */
    filter.dwell_ms=passive_ms ? passive_ms : 250;
    if (filter.dwell_ms>500) filter.dwell_ms=500;
    if (max_ms && filter.dwell_ms>max_ms) filter.dwell_ms=max_ms;
    *out=filter;
    return MT_SCAN_OK;
}

static int ssid_matches(const mt_scan_filter *f,const uint8_t *p,uint32_t size) {
    if (!f->ssid_count || f->wildcard) return 1;
    for (uint32_t i=0;i<f->ssid_count;++i)
        if (size==f->ssids[i].size && equal(p,f->ssids[i].bytes,size)) return 1;
    return 0;
}
void mt_scan_observe(const mt_scan_filter *f,mt_scan_results *results,const uint8_t *record,uint32_t size) {
    static const uint8_t awdl_bssid[6]={0,0x25,0,0xff,0x94,0x73};
    static const uint8_t broadcast[6]={255,255,255,255,255,255};
    const uint8_t *frame,*body,*ies;
    uint32_t bytes,remaining,index,ssid=0,fcs;
    int32_t dbm;
    if (!f || !results || !record || size<23+36 || results->count>MT_SCAN_MAX_ENTRIES ||
        le32(record)!=2 || le32(record+4)!=size-8 || le32(record+8)!=15u<<16 ||
        le32(record+12)!=0x2a || record[16]&~0x10u || record[17] ||
        le16(record+18)!=5000+5*f->channel || le16(record+20)!=0x100) return;
    dbm=(int8_t)record[22];
    if (dbm < -110 || dbm>0) return;
    fcs=(record[16]&0x10u) ? 4u : 0u;
    frame=record+23;bytes=size-23;
    if (bytes<36+fcs || bytes-24-fcs>MT_SCAN_MAX_BEACON ||
        le16(frame)!=0x80 || (frame[22]&15u) ||
        !equal(frame+4,broadcast,6) || !unicast(frame+16) || !equal(frame+10,frame+16,6) ||
        equal(frame+16,awdl_bssid,6) ||
        (f->directed && !equal(frame+16,f->bssid,6)) ||
        !le16(frame+32) || (le16(frame+34)&3u)!=1u) return;
    body=frame+24;bytes-=24+fcs;ies=body+12;remaining=bytes-12;
    while (remaining>=2) {
        uint32_t type=ies[0],length=ies[1];
        ies+=2;remaining-=2;
        if (length>remaining) return;
        if (type==0) {
            if (ssid || length>32 || !ssid_matches(f,ies,length)) return;
            ssid=1;
        }
        if ((type==3 && (length!=1 || ies[0]!=f->channel)) ||
            (type==61 && (length!=22 || ies[0]!=f->channel))) return;
        ies+=length;remaining-=length;
    }
    if (remaining || !ssid) return;
    for (index=0;index<results->count;++index)
        if (equal(frame+16,results->entries[index].bssid,6)) break;
    if (index==MT_SCAN_MAX_ENTRIES) {
        /* Keep useful results when more APs share the channel than fit in
         * the bounded indication buffer. */
        uint32_t weakest=0;
        for (uint32_t i=1;i<results->count;++i)
            if (results->entries[i].dbm<results->entries[weakest].dbm) weakest=i;
        if (results->entries[weakest].dbm>=dbm) return;
        index=weakest;
    } else if (index==results->count) ++results->count;
    else if (results->entries[index].dbm>dbm) return;
    copy(results->entries[index].bssid,frame+16,6);
    results->entries[index].bytes=(uint16_t)bytes;
    results->entries[index].dbm=dbm;
    copy(results->entries[index].beacon,body,bytes);
}

static uint8_t *tlv(uint8_t *out,uint32_t type,uint32_t size) {
    put16(out,type);put16(out+2,size);
    return out+4;
}
uint32_t mt_scan_encode(const mt_scan_filter *f,const mt_scan_results *results,uint8_t *out,uint32_t cap) {
    uint32_t needed=0;
    uint8_t *p=out;
    if (!f || !results || !out || results->count>MT_SCAN_MAX_ENTRIES) return 0;
    for (uint32_t i=0;i<results->count;++i) {
        uint32_t size=results->entries[i].bytes;
        if (size<12 || size>MT_SCAN_MAX_BEACON) return 0;
        needed+=size+42;
    }
    if (needed>cap) return 0;
    for (uint32_t i=0;i<results->count;++i) {
        const mt_scan_entry *entry=&results->entries[i];
        int32_t dbm=entry->dbm;
        uint32_t quality=dbm<=-100 ? 0 : dbm>=-50 ? 100 : (uint32_t)(2*(dbm+100));
        p=tlv(p,MT_SCAN_ENTRY,entry->bytes+38u);
        p=tlv(p,MT_SCAN_BSSID,6);copy(p,entry->bssid,6);p+=6;
        p=tlv(p,MT_SCAN_BEACON,entry->bytes);copy(p,entry->beacon,entry->bytes);p+=entry->bytes;
        p=tlv(p,MT_SCAN_SIGNAL,8);put32(p,(uint32_t)dbm);put32(p+4,quality);p+=8;
        p=tlv(p,MT_SCAN_CHANNEL,8);put32(p,f->channel);put32(p+4,MT_SCAN_5GHZ);p+=8;
    }
    return needed;
}
