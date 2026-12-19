/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "station_join.h"
#include "station_keys.h"

static const uint8_t ofdm[8]={12,18,24,36,48,72,96,108};
static uint32_t le16(const uint8_t *p) {return (uint32_t)p[0]|(uint32_t)p[1]<<8;}
static uint32_t le32(const uint8_t *p) {return le16(p)|le16(p+2)<<16;}
static void put16(uint8_t *p,uint32_t n) {p[0]=(uint8_t)n;p[1]=(uint8_t)(n>>8);}
static void copy(uint8_t *out,const uint8_t *in,uint32_t n) {
    for (uint32_t i=0;i<n;++i) out[i]=in[i];
}
static int equal(const uint8_t *a,const uint8_t *b,uint32_t n) {
    for (uint32_t i=0;i<n;++i) if (a[i]!=b[i]) return 0;
    return 1;
}
static int unicast(const uint8_t *p) {
    static const uint8_t zero[6]={0};
    return !(p[0]&1u) && !equal(p,zero,6);
}
static int suite(const uint8_t **ie,uint32_t *bytes,uint32_t expected) {
    uint32_t count, found=0;
    if (*bytes<2) return 0;
    count=le16(*ie);*ie+=2;*bytes-=2;
    if (!count || count>*bytes/4) return 0;
    for (uint32_t i=0;i<count;++i) if (le32(*ie+4*i)==expected) found=1;
    *ie+=4*count;*bytes-=4*count;
    return (int)found;
}
static int rsn_psk_ccmp(const uint8_t *ie,uint32_t bytes) {
    const uint32_t ccmp=0x04ac0f00u,psk=0x02ac0f00u;
    uint32_t pmkids;
    if (bytes<6 || le16(ie)!=1 || le32(ie+2)!=ccmp) return 0;
    ie+=6;bytes-=6;
    if (!suite(&ie,&bytes,ccmp) || !suite(&ie,&bytes,psk)) return 0;
    if (!bytes) return 1;
    if (bytes<2 || (le16(ie)&0x40u)) return 0; /* PMF required. */
    ie+=2;bytes-=2;
    if (!bytes) return 1;
    if (bytes<2) return 0;
    pmkids=le16(ie);bytes-=2;
    if (pmkids>bytes/16) return 0;
    bytes-=16*pmkids;
    return bytes==0 || bytes==4;
}
static int rate_list(const uint8_t *ie,uint32_t bytes,uint32_t *seen,uint32_t *basic) {
    for (uint32_t i=0;i<bytes;++i) {
        uint32_t j;
        for (j=0;j<sizeof(ofdm);++j) if (ofdm[j]==(ie[i]&127u)) break;
        if (j==sizeof(ofdm)) {
            if (ie[i]&128u) return 0; /* Unsupported mandatory rate or membership selector. */
        } else {
            *seen|=1u<<j;
            if (ie[i]&128u) *basic|=1u<<j;
        }
    }
    return 1;
}
int mt_station_join_prepare(mt_station_join *join,const uint8_t local[6],const uint8_t bssid[6],
    const uint8_t *ssid,uint32_t ssid_bytes,uint32_t channel,const uint8_t *beacon,uint32_t bytes) {
    uint32_t seen=0,basic=0,got_ssid=0,got_rates=0,got_ext_rates=0,got_rsn=0,dtim=0,interval;
    if (!join || join->phase!=MT_STATION_IDLE || !local || !unicast(local) || !bssid || !unicast(bssid) ||
        equal(local,bssid,6) || !ssid || !ssid_bytes || ssid_bytes>32 || channel<36 || channel>165 ||
        !beacon || bytes<12 || bytes>MT_STATION_RESPONSE_BYTES || (le16(beacon+10)&0x13u)!=0x11u)
        return MT_INVALID;
    interval=le16(beacon+8);
    if (!interval) return MT_INVALID;
    beacon+=12;bytes-=12;
    while (bytes>=2) {
        uint32_t id=beacon[0],size=beacon[1];
        beacon+=2;bytes-=2;
        if (size>bytes) return MT_INVALID;
        switch (id) {
        case 0:
            if (got_ssid || size!=ssid_bytes || !equal(beacon,ssid,size)) return MT_INVALID;
            got_ssid=1;
            break;
        case 1:
            if (got_rates || !size || size>8 || !rate_list(beacon,size,&seen,&basic)) return MT_INVALID;
            got_rates=1;
            break;
        case 3:
            if (size!=1 || beacon[0]!=channel) return MT_INVALID;
            break;
        case 5:
            if (dtim || size<4 || beacon[0]>=beacon[1]) return MT_INVALID;
            dtim=beacon[1];
            break;
        case 48:
            if (got_rsn || !rsn_psk_ccmp(beacon,size)) return MT_INVALID;
            got_rsn=1;
            break;
        case 50:
            if (got_ext_rates || !size || !rate_list(beacon,size,&seen,&basic)) return MT_INVALID;
            got_ext_rates=1;
            break;
        case 61:
            if (size!=22 || beacon[0]!=channel) return MT_INVALID;
            break;
        default:
            break;
        }
        beacon+=size;bytes-=size;
    }
    if (bytes || !got_ssid || !got_rsn || !got_rates || !basic || !dtim) return MT_INVALID;

    copy(join->local,local,6);copy(join->bssid,bssid,6);copy(join->ssid,ssid,ssid_bytes);
    join->ssid_bytes=(uint8_t)ssid_bytes;
    join->rate_count=0;join->rate_table=0;
    for (uint32_t i=0;i<sizeof(ofdm);++i) if (seen&(1u<<i)) {
        uint32_t mandatory=basic&(1u<<i);
        join->rates[join->rate_count++]=ofdm[i]|(mandatory ? 0x80u : 0);
        if (mandatory && !join->rate_table) join->rate_table=(uint8_t)(18+i);
    }
    join->beacon_interval=(uint16_t)interval;join->dtim=(uint8_t)dtim;join->channel=channel;
    join->aid=0;join->status=0;join->response_bytes=0;join->request_bytes=0;join->phase=MT_STATION_AUTH_READY;
    return MT_OK;
}
uint32_t mt_station_join_request(const mt_station_join *j,uint16_t sequence,uint8_t *out,uint32_t capacity) {
    static const uint8_t auth[]={0,0,1,0,0,0};
    static const uint8_t rsn[]={48,20,1,0, 0,15,172,4, 1,0,0,15,172,4, 1,0,0,15,172,2, 0,0};
    uint32_t bytes;
    uint8_t *p;
    if (!j || !out || sequence>4095 || (j->phase!=MT_STATION_AUTH_READY && j->phase!=MT_STATION_ASSOC_READY)) return 0;
    bytes=j->phase==MT_STATION_AUTH_READY ? 24+sizeof(auth) : 32+j->ssid_bytes+j->rate_count+sizeof(rsn);
    if (bytes>capacity || bytes>MT_STATION_REQUEST_BYTES) return 0;
    for (uint32_t i=0;i<24;++i) out[i]=0;
    copy(out+4,j->bssid,6);copy(out+10,j->local,6);copy(out+16,j->bssid,6);put16(out+22,sequence<<4);
    if (j->phase==MT_STATION_AUTH_READY) {
        out[0]=0xb0;copy(out+24,auth,sizeof(auth));
    } else {
        put16(out+24,0x11);put16(out+26,10); /* ESS, privacy, listen interval in beacon units. */
        out[28]=0;out[29]=j->ssid_bytes;copy(out+30,j->ssid,j->ssid_bytes);
        p=out+30+j->ssid_bytes;p[0]=1;p[1]=j->rate_count;copy(p+2,j->rates,j->rate_count);
        copy(p+2+j->rate_count,rsn,sizeof(rsn));
    }
    return bytes;
}
void mt_station_join_sent(mt_station_join *j,const uint8_t *p,uint32_t bytes) {
    if (!j || !p || bytes<30 || bytes>MT_STATION_REQUEST_BYTES) return;
    if (j->phase==MT_STATION_AUTH_READY) j->phase=MT_STATION_AUTH_SENT;
    else if (j->phase==MT_STATION_ASSOC_READY) {
        j->phase=MT_STATION_ASSOC_SENT;
        j->request_bytes=(uint16_t)(bytes-24);
        copy(j->request,p+24,bytes-24);
    }
}
static const uint8_t *station_frame(const mt_station_join *j,const uint8_t *record,uint32_t *bytes) {
    const uint32_t header=22;
    uint32_t fcs;
    if (!record || *bytes<header+24 || le32(record)!=2 || le32(record+4)!=*bytes-8 ||
        le32(record+8)!=(14u<<16) || le32(record+12)!=10 ||
        (record[16]&~0x10u) || le16(record+18)!=5000+5*j->channel || le16(record+20)!=0x100) return 0;
    fcs=(record[16]&0x10u) ? 4u : 0;
    if (*bytes<header+24+fcs) return 0;
    *bytes-=header+fcs;
    return record+header;
}

int mt_station_join_observe(mt_station_join *j,const uint8_t *record,uint32_t bytes) {
    const uint8_t *frame,*body;
    uint32_t fc,raw_aid;
    if (!j || (j->phase!=MT_STATION_AUTH_SENT && j->phase!=MT_STATION_ASSOC_SENT)) return 0;
    frame=station_frame(j,record,&bytes);
    if (!frame || bytes<30 || (frame[22]&15u) || !equal(frame+4,j->local,6) ||
        !equal(frame+10,j->bssid,6) || !equal(frame+16,j->bssid,6)) return 0;
    fc=le16(frame)&~0x0800u; /* An AP may retry the same reply. */
    body=frame+24;bytes-=24;
    if (j->phase==MT_STATION_AUTH_SENT) {
        if (fc!=0xb0 || le16(body)!=0 || le16(body+2)!=2) return 0;
        if (bytes>sizeof(j->response)) return 0;
        j->status=(uint16_t)le16(body+4);
        if (j->status) {
            j->response_bytes=(uint16_t)bytes;
            copy(j->response,body,bytes);
        }
        j->phase=j->status ? MT_STATION_REFUSED : MT_STATION_ASSOC_READY;
    } else {
        if (fc!=0x10 || bytes>sizeof(j->response)) return 0;
        raw_aid=le16(body+4);
        uint32_t status=le16(body+2);
        if (!status && ((raw_aid&0xc000u)!=0xc000u || !(raw_aid&0x3fffu) ||
            (raw_aid&0x3fffu)>2007)) return 0;
        j->status=(uint16_t)status;
        j->response_bytes=(uint16_t)bytes;
        copy(j->response,body,bytes);
        j->aid=j->status ? 0 : (uint16_t)(raw_aid&0x3fffu);
        j->phase=j->status ? MT_STATION_REFUSED : MT_STATION_ASSOCIATED;
    }
    return 1;
}

static const uint8_t eapol_llc[]={0xaa,0xaa,3,0,0,0,0x88,0x8e};
static const uint8_t snap[]={0xaa,0xaa,3,0,0,0};

static int eapol_key(const uint8_t *p,uint32_t bytes) {
    return bytes>4 && bytes<=MT_STATION_ETH_BYTES-14u && p[0]>=1 && p[0]<=3 &&
        p[1]==3 && ((uint32_t)p[2]<<8|p[3])==bytes-4;
}

int mt_station_eapol_payload(const uint8_t *p,uint32_t bytes) {
    return bytes>sizeof(eapol_llc) && equal(p,eapol_llc,sizeof(eapol_llc)) &&
        eapol_key(p+sizeof(eapol_llc),bytes-sizeof(eapol_llc));
}

static uint32_t encode_station(const mt_station_join *j,uint16_t sequence,
    const uint8_t *ethernet,uint32_t bytes,uint8_t *out,uint32_t capacity,uint32_t fc) {
    if (!j || j->phase!=MT_STATION_ASSOCIATED || sequence>4095 || !ethernet || !out ||
        bytes<=14 || bytes>MT_STATION_ETH_BYTES || capacity<bytes+18 ||
        !equal(ethernet+6,j->local,6)) return 0;
    for (uint32_t i=0;i<24;++i) out[i]=0;
    put16(out,fc);
    copy(out+4,j->bssid,6);copy(out+10,j->local,6);copy(out+16,ethernet,6);
    put16(out+22,sequence<<4);
    copy(out+24,snap,sizeof(snap));
    copy(out+30,ethernet+12,bytes-12);
    return bytes+18;
}

uint32_t mt_station_eapol_encode(const mt_station_join *j,uint16_t sequence,
    const uint8_t *ethernet,uint32_t bytes,uint8_t *out,uint32_t capacity) {
    if (!j || !ethernet || bytes<=14 || !equal(ethernet,j->bssid,6) ||
        ethernet[12]!=0x88 || ethernet[13]!=0x8e || !eapol_key(ethernet+14,bytes-14)) return 0;
    return encode_station(j,sequence,ethernet,bytes,out,capacity,0x0108);
}

int mt_station_data_payload(const uint8_t *p,uint32_t bytes) {
    return bytes>8 && bytes<=MT_STATION_ETH_BYTES-6u && equal(p,snap,sizeof(snap)) && mt_station_network_type(p+6);
}

uint32_t mt_station_data_encode(const mt_station_join *j,uint16_t sequence,
    const uint8_t *ethernet,uint32_t bytes,uint8_t *out,uint32_t capacity) {
    if (!ethernet || bytes<=14 || (!unicast(ethernet) && !(ethernet[0]&1u)) ||
        !mt_station_network_type(ethernet+12)) return 0;
    return encode_station(j,sequence,ethernet,bytes,out,capacity,0x4108);
}

static uint32_t station_data_header(const uint8_t *frame,uint32_t bytes,uint32_t protect) {
    uint32_t fc,header;
    if (!frame || bytes<24 || (frame[22]&15u)) return 0;
    fc=le16(frame)&~(0x0800u|0x2000u); /* Retry and More Data do not change the payload. */
    if ((fc&0x4000u)!=protect) return 0;
    fc&=~0x4000u;
    if (fc!=0x0208 && fc!=0x0288) return 0;
    header=fc==0x0288 ? 26u : 24u;
    if (bytes<=header+8 || (header==26 && (frame[24]&0x80u))) return 0;
    return header;
}

static uint32_t decode_station(const uint8_t *frame,uint32_t bytes,uint32_t header,
    uint8_t *ethernet,uint32_t capacity,uint32_t *tid) {
    const uint32_t length=bytes-header+6;
    if (length>MT_STATION_ETH_BYTES || capacity<length) return 0;
    copy(ethernet,frame+4,6);copy(ethernet+6,frame+16,6);
    copy(ethernet+12,frame+header+6,length-12);
    if (tid) *tid=header==26 ? frame[24]&15u : MT_STATION_NON_QOS;
    return length;
}

static uint32_t station_decode_eapol(const mt_station_join *j,const uint8_t *frame,uint32_t bytes,
    uint8_t *ethernet,uint32_t capacity,uint32_t protect,uint32_t *tid) {
    const uint32_t header=station_data_header(frame,bytes,protect);
    if (!header || !equal(frame+4,j->local,6) || !equal(frame+10,j->bssid,6) ||
        !equal(frame+16,j->bssid,6) || !mt_station_eapol_payload(frame+header,bytes-header)) return 0;
    return decode_station(frame,bytes,header,ethernet,capacity,tid);
}

uint32_t mt_station_data_decode(const mt_station_join *j,const uint8_t *frame,uint32_t bytes,
    uint8_t *ethernet,uint32_t capacity,int group,uint32_t *tid) {
    const uint32_t header=station_data_header(frame,bytes,0x4000u);
    if (!header || !j || j->phase!=MT_STATION_ASSOCIATED || !ethernet || !tid ||
        (group ? !(frame[4]&1u) : !equal(frame+4,j->local,6)) ||
        !equal(frame+10,j->bssid,6) || !unicast(frame+16) ||
        !mt_station_data_payload(frame+header,bytes-header)) return 0;
    return decode_station(frame,bytes,header,ethernet,capacity,tid);
}

uint32_t mt_station_eapol_decode(const mt_station_join *j,const uint8_t *record,uint32_t bytes,
    uint8_t *ethernet,uint32_t capacity) {
    const uint8_t *frame;
    if (!j || j->phase!=MT_STATION_ASSOCIATED || !ethernet) return 0;
    frame=station_frame(j,record,&bytes);
    return station_decode_eapol(j,frame,bytes,ethernet,capacity,0,0);
}

uint32_t mt_station_eapol_decode_protected(const mt_station_join *j,const uint8_t *frame,uint32_t bytes,
    uint8_t *ethernet,uint32_t capacity,uint32_t *tid) {
    if (!j || j->phase!=MT_STATION_ASSOCIATED || !ethernet || !tid) return 0;
    return station_decode_eapol(j,frame,bytes,ethernet,capacity,0x4000u,tid);
}
