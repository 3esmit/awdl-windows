/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include "radio_session.h"
#include "mac_init.h"
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static void snapshot_rx(mt_radio_session *s,uint32_t index) {
    static const uint32_t offsets[3]={0x21400u,0x21404u,0xe800u};
    mt_radio_rx_snapshot *snapshot=&s->rx_snapshot[index];
    mt_mcu_runtime *r=s->runtime;
    uint32_t i,value;
    int error;
    snapshot->phase=index+1;snapshot->valid_mask=0;snapshot->first_error=0;
    for(i=0;i<3;++i) {
        snapshot->values[i]=0;value=0xffffffffu;
        error=r->active && r->hardware.read ?
            r->hardware.read(r->hardware.context,offsets[i],&value) : MT_INVALID;
        if (!error && value==0xffffffffu) error=MT_FW_PROTOCOL;
        if (!error) {snapshot->values[i]=value;snapshot->valid_mask|=1u<<i;}
        else if (!snapshot->first_error) snapshot->first_error=error;
    }
}
/* SKU initialization currently ends at channel165 (20MHz). Wider geometry
 * must also keep every constituent 20MHz channel inside that range. Actual
 * regulatory coverage and supported channel spacing are checked downstream. */
static int sku_channel(uint32_t primary,uint32_t center,uint32_t width) {
    uint32_t delta;
    if (width!=20 && width!=40 && width!=80) return 0;
    delta=width/10-2;
    if (!primary || !center || center>165 || center<=delta) return 0;
    if (primary<=14) return primary<=13 && center+delta<=13 && width!=80;
    return primary<=165 && center+delta<=165;
}
int mt_radio_config_valid(const mt_radio_config *c) {
    return c && !c->reserved[0] && !c->reserved[1] && c->environment<=2 && c->fcs<=1 &&
        c->cap_half_dbm>=-127 && c->cap_half_dbm<=126 &&
        sku_channel(c->primary,c->center,c->width) &&
        ((c->alpha2[0]=='0' && c->alpha2[1]=='0') ||
         (c->alpha2[0]>='A' && c->alpha2[0]<='Z' && c->alpha2[1]>='A' && c->alpha2[1]<='Z'));
}
static void station_publish_port(mt_radio_session *s,int authorized) {
    if ((int)s->station_authorized==authorized) return;
    s->station_authorized=(uint32_t)authorized;
    if (s->data_port_observer)
        s->data_port_observer(s->data_context,authorized ? s->station_generation : 0);
}

void mt_radio_station_clear_data(mt_radio_session *s) {
    station_publish_port(s,0);
    s->data_receiver=0;s->data_port_observer=0;s->data_context=0;
}

int mt_radio_stop(mt_radio_session *s) {
    if (!s || !s->attempted || !s->chip || !s->runtime) return MT_INVALID;
    if (s->stopped) return s->stop_error;
    s->ready=0;s->station_context=0;s->awdl_pending_address=0;
    s->channel.monitor=0;s->channel.configured=0;
    s->survey_observer=0;s->survey_context=0;s->survey_skip=0;s->channel.surveying=0;
    s->join.phase=MT_STATION_IDLE;s->station_bound=0;s->station_tx_pending=0;s->station_rx_skip=0;
    s->eapol_receiver=0;s->eapol_context=0;
    mt_radio_station_clear_data(s);
    mt_secure_zero(s->station_keys,sizeof(s->station_keys));
    s->station_cipher_configured=0;
    /* Hard stop is also valid after a failed MCU command: do not depend on
     * another firmware ACK to revoke DMA access. */
    s->stopped=1;
    s->stop_error=mt_chip_stop(s->chip);
    return s->stop_error;
}
static int fail(mt_radio_session *s,int error) {
    if (!s->error) s->error=error;
    (void)mt_radio_stop(s);
    return error;
}
static int live(mt_radio_session *s) {
    mt_mcu_runtime *r;
    int error;
    if (!s || !s->ready || s->stopped || !s->runtime || !s->chip) return MT_INVALID;
    r=s->runtime;
    error=r->mcu.fault ? r->mcu.fault : r->rx.fault ? r->rx.fault :
        r->data_rx.fault ? r->data_rx.fault : r->data_tx ? r->data_tx->fault : MT_INVALID;
    if (!error && (!r->active || !r->tx_initialized || !r->data_tx->active ||
        !s->channel.configured || (!s->channel.monitor && !s->station_context))) error=MT_INVALID;
    /* A platform disarm/removal means MMIO may already be inaccessible.
     * Revoke here, leave the platform lifecycle path to fence DMA. */
    if (error && !r->active) {
        s->ready=0;s->station_context=0;
        mt_radio_station_clear_data(s);
        if (!s->error) s->error=error;
        return error;
    }
    return error ? fail(s,error) : MT_OK;
}
static int create_station(mt_radio_session *);
static int radio_start(mt_radio_session *s,mt_chip *chip,mt_mcu_runtime *r,
    const uint8_t *bundle,uint32_t size,const mt_radio_config *c,
    const mt_platform *platform,uint8_t *scratch,uint32_t capacity,int station_first) {
    mt_fw_preflight check;
    mt_tx_policy validation;
    const uint8_t *ram;
    uint8_t monitor_mac[6];
    uint32_t ps,rs;
    int error;
    if (!s || s->attempted || !chip || chip->attempted || !r || !r->prepared ||
        !r->data_prepared || !r->data_tx || !r->data_tx->prepared || r->active ||
        r->used || r->sealed || !mt_radio_config_valid(c) || !scratch || capacity<MT_CLC_SCRATCH)
        return MT_INVALID;
    if (station_first && (c->width!=20 || c->primary!=c->center)) return MT_INVALID;
    error=mt_fw_preflight_bundle(bundle,size,&check);
    if (!error) error=mt_platform_policy(platform,0,c->cap_half_dbm,&validation);
    if (error) return error;
    ps=le32(bundle+8);rs=le32(bundle+12);ram=bundle+16+ps;
    s->runtime=r;s->chip=chip;s->attempted=1;s->fcs=c->fcs;
    s->stage=1;error=mt_chip_start(chip,r);
    if (error) return fail(s,error);
    s->stage=2;error=mt_fw_boot(bundle+16,ps,ram,rs,&r->firmware,&s->firmware);
    if (error) return fail(s,error);
    s->stage=3;error=mt_pcie_query_nic(&r->mcu,&s->nic);
    if (!error && (!(s->nic.present&8u) || !(s->nic.chip_low&32u) || !(s->nic.bands&3u))) error=MT_INVALID;
    if (error) return fail(s,error);
    s->stage=4;error=mt_pcie_query_hw_type(&r->mcu,&s->hardware);
    if (error) return fail(s,error);
    s->stage=5;error=mt_pcie_query_regdomain(&r->mcu,ram,rs,s->hardware.encapsulation,
        c->alpha2,scratch,capacity,&s->domain);
    if (error) return fail(s,error);
    s->stage=6;error=mt_platform_policy(platform,s->domain.dfs_region,c->cap_half_dbm,&s->power);
    if (error) return fail(s,error);
    s->stage=7;error=mt_clc_power_apply(r,ram,rs,s->hardware.encapsulation,c->alpha2,
        c->environment,scratch,capacity,&s->clc);
    if (error) return fail(s,error);
    s->stage=8;error=mt_mac_initialize(r);
    if (error) return fail(s,error);
    for (uint32_t i=0;i<6;++i) monitor_mac[i]=s->nic.mac[i];
    if (station_first) {
        /* Keep the permanent address available for the station. AWDL can
         * replace this locally administered placeholder before it starts. */
        monitor_mac[0]|=2u;
        monitor_mac[5]^=1u;
    }
    s->stage=9;error=mt_tx_initialize(r,&s->power,s->nic.bands&3u,c->alpha2,monitor_mac,&s->tx);
    if (error) return fail(s,error);
    s->stage=10;error=mt_channel_prepare(&s->channel,r,&s->domain,s->nic.bands&3u,
        s->clc.channel_config,c->alpha2,c->environment);
    if (!error) error=mt_channel_apply(&s->channel);
    if (error) return fail(s,error);
    s->stage=11;
    if (station_first) {
        error=mt_channel_stage_station(&s->channel,c->primary);
        if (!error) error=create_station(s);
        if (!error) {s->station_context=1;s->awdl_pending_address=1;}
    } else {
        error=mt_channel_monitor(&s->channel,c->primary,c->center,c->width);
        if (!error) snapshot_rx(s,0);
    }
    /* Fixed readback only after the existing RF/channel configuration succeeds.
     * Invalid/missing data follows the same STOP path as other MCU failures. */
    if (!error) error=mt_pcie_query_txpower(&r->mcu,&s->txpower);
    if (!error) error=mt_raw_tx_activate(r->data_tx);
    if (error) return fail(s,error);
    s->stage=12;s->ready=1;
    return MT_OK;
}
int mt_radio_start(mt_radio_session *s,mt_chip *chip,mt_mcu_runtime *r,
    const uint8_t *bundle,uint32_t size,const mt_radio_config *c,
    const mt_platform *platform,uint8_t *scratch,uint32_t capacity) {
    return radio_start(s,chip,r,bundle,size,c,platform,scratch,capacity,0);
}
int mt_radio_start_station(mt_radio_session *s,mt_chip *chip,mt_mcu_runtime *r,
    const uint8_t *bundle,uint32_t size,const mt_radio_config *c,
    const mt_platform *platform,uint8_t *scratch,uint32_t capacity) {
    return radio_start(s,chip,r,bundle,size,c,platform,scratch,capacity,1);
}
int mt_radio_service(mt_radio_session *s,uint32_t budget,uint32_t *consumed) {
    int error;
    if (consumed) *consumed=0;
    if (!consumed || !budget || budget>64) return MT_INVALID;
    error=live(s);
    if (error) return error;
    error=mt_runtime_service(s->runtime,budget,consumed);
    return error && error!=MT_PENDING ? fail(s,error) : error;
}
int mt_radio_channel(mt_radio_session *s,uint32_t primary,uint32_t center,uint32_t width) {
    int error=live(s);
    if (error) return error;
    if (!sku_channel(primary,center,width)) return MT_INVALID;
    /* No scheduler yet. A monitor-only retune could strand the station. */
    if (s->station_context)
        return primary==s->channel.primary && center==s->channel.center &&
            width==s->channel.width ? MT_OK : MT_INVALID;
    if (s->runtime->data_tx->inflight) return MT_PENDING;
    error=mt_channel_monitor(&s->channel,primary,center,width);
    return s->channel.fault ? fail(s,error) : error;
}
int mt_radio_set_awdl_enabled(mt_radio_session *s,uint32_t enabled) {
    int error=live(s);
    if (error) return error;
    if (!s->station_context || enabled>1) return MT_INVALID;
    if (enabled && s->awdl_pending_address) return MT_INVALID;
    if (s->channel.monitor==enabled) return MT_OK;
    if (s->runtime->data_tx->inflight) return MT_PENDING;
    if (enabled) {
        error=mt_channel_monitor(&s->channel,s->channel.primary,s->channel.center,s->channel.width);
    } else {
        error=mt_channel_monitor_stop(&s->channel);
    }
    if (!error && enabled && !s->rx_snapshot[0].phase) snapshot_rx(s,0);
    return s->channel.fault ? fail(s,error) : error;
}
int mt_radio_detach_awdl(mt_radio_session *s) {
    int error=mt_radio_set_awdl_enabled(s,0);
    if (!error) {
        s->awdl_pending_address=1;
        mt_secure_zero(s->awdl_address,sizeof(s->awdl_address));
    }
    return error;
}
static int interface_command(mt_mcu_runtime *r,uint32_t id,const uint8_t *request,uint32_t size) {
    /* The BASIC and RLM commands have the same ID. Each needs its own successful reply. */
    uint32_t status=0xffffffffu;
    int error=r->firmware.send(r->firmware.context,MT_MCU_UNI|id,request,size,1,&status);
    return error ? error : status ? MT_FW_PROTOCOL : MT_OK;
}
int mt_radio_station_rf(mt_radio_session *s,uint32_t enable) {
    /* MT7925 UNI_BAND_CONFIG, RADIO_ENABLE TLV, on the only configured PHY.
     * Wait for the firmware reply before advertising a new radio state. */
    uint8_t request[12]={0,0,0,0,0,0,8,0};
    int error=live(s);
    if (error) return error;
    if (!s->station_context || enable>1u) return MT_INVALID;
    request[8]=(uint8_t)enable;
    return interface_command(s->runtime,8,request,sizeof(request));
}
int mt_radio_station_power_off(mt_radio_session *s) {
    const int error=mt_radio_station_rf(s,0);
    /* Even a negative or missing firmware reply must revoke TX and DMA. */
    const int stop=mt_radio_stop(s);
    return error ? error : stop;
}
static int update_device(mt_mcu_runtime *r,uint8_t index,const uint8_t mac[6]) {
    uint8_t request[16]={0,255,0,0,0,0,12,0,1,0,0,0,0,0,0,0};
    uint32_t i;
    request[0]=index;
    for (i=0;i<6;++i) request[10+i]=mac[i];
    return interface_command(r,1,request,sizeof(request));
}
static int station_bss(mt_radio_session *s,const mt_station_join *join,int associated) {
    /* UNI_BSS_INFO_BASIC from the pinned MT7925 firmware interface. */
    uint8_t bss[36]={0};
    bss[0]=1;bss[6]=32; /* BSS 1, BASIC TLV */
    bss[8]=1;bss[9]=1;bss[10]=1;bss[11]=255;
    bss[12]=1;bss[14]=1; /* CONNECTION_INFRA_STA = 0x00010001 */
    bss[16]=1;bss[17]=1; /* initial BSS state, WMM 1 */
    bss[24]=MT_STATION_GROUP_WCID;bss[30]=MT_STATION_GROUP_WCID;
    if (join) {
        bss[16]=(uint8_t)!associated;
        for (uint32_t i=0;i<6;++i) bss[18+i]=join->bssid[i];
        bss[26]=(uint8_t)join->beacon_interval;bss[27]=(uint8_t)(join->beacon_interval>>8);
        bss[28]=join->dtim;bss[29]=1; /* 802.11a */
        bss[30]=MT_STATION_PEER_WCID;bss[32]=3; /* OFDM index */
        bss[35]=1; /* Non-MLO BSS index. */
    }
    return interface_command(s->runtime,2,bss,sizeof(bss));
}
static int create_station(mt_radio_session *s) {
    /* The second non-MLO interface uses OMAC/BSS/WMM 1 and the next
     * reserved WCID. MAC initialization already cleared all 20 slots. */
    mt_mcu_runtime *r=s->runtime;
    uint8_t rlm[20]={1,0,0,0,2,0,16,0};
    int error;
    if (!s->nic.nss || s->nic.nss>2) return MT_INVALID;
    error=update_device(r,MT_STATION_OMAC,s->nic.mac);
    if (!error) error=station_bss(s,0,0);
    if (error) return error;
    /* mt7925_mcu_set_chctx sends UNI_BSS_INFO_RLM to the station. Use the
     * approved 20 MHz geometry of the live monitor without retuning it. */
    rlm[8]=(uint8_t)s->channel.primary;
    rlm[9]=(uint8_t)s->channel.center;
    rlm[12]=rlm[13]=(uint8_t)s->nic.nss;
    rlm[16]=s->channel.primary<=14 ? 1 : 2;
    return interface_command(r,2,rlm,sizeof(rlm));
}
static int station_peer(mt_radio_session *s,int newly,int authorized) {
    /* STA_REC_BASIC and STA_REC_HDR_TRANS. Keep header translation off
     * for the station, and require host authorization for PORT_SECURE. */
    uint8_t request[36]={1,MT_STATION_PEER_WCID,2,0,1,MT_STATION_OMAC,0,0,
        0,0,20,0,2,0,1,0,1,0,0,0,0,0,0,0,0,0,1,0,
        0x2b,0,8,0,0,1,1,0};
    request[16]=authorized ? 2 : 1;
    request[18]=(uint8_t)s->join.aid;request[19]=(uint8_t)(s->join.aid>>8);
    for (uint32_t i=0;i<6;++i) request[20+i]=s->join.bssid[i];
    if (newly) request[26]|=2u;
    return interface_command(s->runtime,3,request,sizeof(request));
}
static int station_peer_remove(mt_radio_session *s) {
    static const uint8_t request[20]={1,MT_STATION_PEER_WCID,2,0,1,MT_STATION_OMAC,0,0,
        0x25,0,8,0,0,0,0,0,0x23,0,4,0};
    return interface_command(s->runtime,3,request,sizeof(request));
}
int mt_radio_station_begin(mt_radio_session *s,const uint8_t bssid[6],const uint8_t *ssid,
    uint32_t ssid_bytes,const uint8_t *beacon,uint32_t beacon_bytes) {
    int error=live(s);
    if (error) return error;
    if (!s->station_context || !mt_channel_permits_station(&s->channel)) return MT_INVALID;
    error=mt_station_join_prepare(&s->join,s->nic.mac,bssid,ssid,ssid_bytes,s->channel.primary,beacon,beacon_bytes);
    if (error) return error;
    ++s->station_generation;
    error=station_bss(s,&s->join,0);
    if (!error) error=station_peer(s,1,0);
    return error ? fail(s,error) : MT_OK;
}
static int station_tx_busy(mt_radio_session *s) {
    if (!s->station_tx_pending) return 0;
    if (s->runtime->data_tx->states[s->station_token]) return 1;
    s->station_tx_pending=0;
    return 0;
}

static int station_security(mt_radio_session *s,int enable) {
    /* UNI_BSS_INFO_SEC, using the MT7925's WPA2-PSK/CCMP configuration.
     * It sets the cipher policy for BSS 1 only. */
    uint8_t request[12]={MT_STATION_OMAC,0,0,0,16,0,8,0,0,1,0,0};
    if (enable) {request[8]=7;request[9]=6;request[10]=4;}
    return interface_command(s->runtime,2,request,sizeof(request));
}

static int station_key_command(mt_radio_session *s,uint8_t kind,uint8_t id,const uint8_t *key) {
    uint8_t request[MT_STATION_KEY_REQUEST_BYTES];
    int error;
    mt_station_key_request(request,s->join.bssid,kind,id,key);
    error=interface_command(s->runtime,3,request,sizeof(request));
    mt_secure_zero(request,sizeof(request));
    return error;
}

static int revoke_station_port(mt_radio_session *s) {
    ++s->station_generation;
    if (!s->station_authorized) return MT_OK;
    station_publish_port(s,0);
    int error=station_peer(s,0,0);
    return error ? fail(s,error) : MT_OK;
}

int mt_radio_station_set_authorized(mt_radio_session *s,uint64_t generation,int authorized) {
    int error=live(s);
    if (error) return error;
    if (!generation || s->station_generation!=generation || !s->station_bound ||
        s->join.phase!=MT_STATION_ASSOCIATED || (authorized!=0 && authorized!=1)) return MT_INVALID;
    if (!authorized) return revoke_station_port(s);
    if (!s->station_cipher_configured || !s->station_keys[MT_STATION_PAIRWISE].installed ||
        !s->station_keys[MT_STATION_GROUP].installed) return MT_INVALID;
    if (s->station_authorized) return MT_OK;
    if (station_tx_busy(s)) return MT_PENDING;
    error=station_peer(s,0,1);
    if (error) return fail(s,error);
    /* Frames already queued while the port was closed belong to the old state. */
    s->station_rx_skip=mt_rx_pending_count(&s->runtime->data_rx);
    station_publish_port(s,1);
    return MT_OK;
}

int mt_radio_station_change_keys(mt_radio_session *s,const mt_station_key_change *keys,uint32_t count,int install) {
    uint32_t seen=0;
    int changes=0;
    int error=live(s);
    if (error) return error;
    if (!s->station_bound || s->join.phase!=MT_STATION_ASSOCIATED || !keys ||
        !count || count>MT_STATION_KEY_ROLES || (install!=0 && install!=1)) return MT_INVALID;
    for (uint32_t i=0;i<count;++i) {
        const mt_station_key_change *key=&keys[i];
        if (!mt_station_key_valid(key) || (seen&(1u<<key->kind))) return MT_INVALID;
        const mt_station_key *slot=&s->station_keys[key->kind];
        const int same=install && mt_station_key_matches(slot,key);
        if (same && slot->id!=key->id) return MT_INVALID;
        if (install ? !same : (slot->installed && slot->id==key->id)) changes=1;
        seen|=1u<<key->kind;
    }
    if (station_tx_busy(s)) return MT_PENDING;
    if (changes && (error=revoke_station_port(s))!=MT_OK) return error;
    if (install && !s->station_cipher_configured) {
        if ((error=station_security(s,1))!=MT_OK) return fail(s,error);
        s->station_cipher_configured=1;
    }
    for (uint32_t i=0;i<count;++i) {
        const mt_station_key_change *key=&keys[i];
        mt_station_key *slot=&s->station_keys[key->kind];
        if (install) {
            if (mt_station_key_matches(slot,key)) {
                /* The same key is already in firmware. Raising the software
                 * floor must never reset its transmit or receive counters. */
                mt_station_key_advance_floor(slot,key->receive_pn);
                continue;
            }
            error=station_key_command(s,key->kind,key->id,key->key);
            if (error) return fail(s,error);
            mt_station_key_installed(slot,key);
        } else if (slot->installed && slot->id==key->id) {
            error=station_key_command(s,key->kind,key->id,0);
            if (error) return fail(s,error);
            mt_secure_zero(slot,sizeof(*slot));
        }
    }
    return MT_OK;
}
int mt_radio_station_step(mt_radio_session *s) {
    uint8_t frame[MT_STATION_REQUEST_BYTES];
    uint32_t bytes,token,already_queued;
    int error=live(s);
    if (error) return error;
    if (!s->station_context || !mt_channel_permits_station(&s->channel) ||
        s->join.phase==MT_STATION_IDLE || s->join.phase==MT_STATION_REFUSED ||
        s->join.phase==MT_STATION_CLOSING) return MT_INVALID;
    if (station_tx_busy(s)) return MT_PENDING;
    if (s->join.phase==MT_STATION_ASSOCIATED) {
        if (s->station_bound) return MT_OK;
        error=station_peer(s,0,0);
        if (!error) error=station_bss(s,&s->join,1);
        if (error) return fail(s,error);
        s->station_bound=1;
        return MT_OK;
    }
    bytes=mt_station_join_request(&s->join,(uint16_t)s->station_sequence,frame,sizeof(frame));
    if (!bytes) return MT_PENDING;
    already_queued=mt_rx_pending_count(&s->runtime->data_rx);
    error=mt_raw_tx_submit_station(s->runtime->data_tx,frame,bytes,s->join.rate_table,&token);
    if (error) return s->runtime->data_tx->fault ? fail(s,error) : error;
    s->station_sequence=(s->station_sequence+1u)&4095u;
    s->station_tx_pending=1;s->station_token=token;
    s->station_rx_skip=already_queued;
    mt_station_join_sent(&s->join,frame,bytes);
    return MT_PENDING;
}
int mt_radio_station_cancel(mt_radio_session *s) {
    int error=live(s);
    if (error) return error;
    if (s->join.phase==MT_STATION_IDLE) return MT_OK;
    if (s->station_bound && s->join.phase!=MT_STATION_CLOSING) {
        s->join.phase=MT_STATION_CLOSING;
        station_publish_port(s,0);
        ++s->station_generation;
    }
    if (station_tx_busy(s)) return MT_PENDING;
    for (uint8_t kind=0;kind<MT_STATION_KEY_ROLES;++kind) {
        mt_station_key *slot=&s->station_keys[kind];
        if (slot->installed) {
            error=station_key_command(s,kind,slot->id,0);
            mt_secure_zero(slot,sizeof(*slot));
            if (error) return fail(s,error);
        }
    }
    if (s->station_cipher_configured) {
        error=station_security(s,0);
        if (error) return fail(s,error);
        s->station_cipher_configured=0;
    }
    error=station_peer_remove(s);
    if (!error) error=station_bss(s,0,0);
    if (error) return fail(s,error);
    s->join.phase=MT_STATION_IDLE;s->station_bound=0;s->station_rx_skip=0;
    return MT_OK;
}

void mt_radio_station_set_eapol_receiver(mt_radio_session *s,mt_radio_frame_receiver receiver,void *context) {
    s->eapol_receiver=receiver;
    s->eapol_context=receiver ? context : 0;
}

void mt_radio_station_set_data_receiver(mt_radio_session *s,mt_radio_frame_receiver receiver,
    mt_radio_port_observer observe,void *context) {
    s->data_receiver=receiver;
    s->data_port_observer=observe;
    s->data_context=context;
}

static int submit_station_data(mt_radio_session *s,uint8_t *frame,uint32_t bytes,int data,int protect) {
    uint32_t token;
    int error;
    if (!bytes) return MT_INVALID;
    if (station_tx_busy(s)) return MT_PENDING;
    if (data)
        error=mt_raw_tx_submit_station_data(s->runtime->data_tx,frame,bytes,s->join.rate_table,&token);
    else if (protect) {
        frame[1]|=0x40;
        error=mt_raw_tx_submit_station_ccmp(s->runtime->data_tx,frame,bytes,s->join.rate_table,&token);
    } else {
        error=mt_raw_tx_submit_station(s->runtime->data_tx,frame,bytes,s->join.rate_table,&token);
    }
    if (error) return s->runtime->data_tx->fault ? fail(s,error) : error;
    s->station_tx_pending=1;s->station_token=token;
    s->station_sequence=(s->station_sequence+1u)&4095u;
    return MT_OK;
}

int mt_radio_station_disconnect(mt_radio_session *s,uint16_t reason) {
    uint8_t frame[26]={0xa0};
    int error=live(s);
    if (error) return error;
    if (s->station_bound && s->join.phase==MT_STATION_ASSOCIATED) {
        if (mt_channel_permits_station(&s->channel)) {
            for (unsigned i=0;i<6;++i) {
                frame[4+i]=frame[16+i]=s->join.bssid[i];
                frame[10+i]=s->join.local[i];
            }
            frame[22]=(uint8_t)(s->station_sequence<<4);
            frame[23]=(uint8_t)(s->station_sequence>>4);
            frame[24]=(uint8_t)reason;
            frame[25]=(uint8_t)(reason>>8);
            error=submit_station_data(s,frame,sizeof(frame),0,0);
            if (error && error!=MT_FULL) return error;
            /* A full shared queue still permits a local disconnect. There
             * is no departure DMA to wait for when submission returns FULL. */
        }
    }
    return mt_radio_station_cancel(s);
}

int mt_radio_station_send_data(mt_radio_session *s,const uint8_t *packet,uint32_t size) {
    uint8_t frame[MT_STATION_MPDU_BYTES];
    int error=live(s);
    if (error) return error;
    if (!s->station_authorized || !s->station_bound || !mt_channel_permits_station(&s->channel) ||
        !s->station_keys[MT_STATION_PAIRWISE].installed) return MT_INVALID;
    const uint32_t length=mt_station_data_encode(&s->join,(uint16_t)s->station_sequence,packet,size,frame,sizeof(frame));
    return submit_station_data(s,frame,length,1,1);
}

int mt_radio_station_send_eapol(mt_radio_session *s,const uint8_t *packet,uint32_t size,
    enum mt_eapol_protection policy) {
    uint8_t frame[MT_STATION_MPDU_BYTES];
    int protect,has_key;
    int error=live(s);
    if (error) return error;
    if (!s->station_bound || !mt_channel_permits_station(&s->channel) ||
        (unsigned)policy>MT_EAPOL_CLEAR_WHEN_UNKEYED) return MT_INVALID;
    has_key=s->station_keys[MT_STATION_PAIRWISE].installed;
    protect=policy==MT_EAPOL_REQUIRE_CCMP || (policy==MT_EAPOL_CLEAR_WHEN_UNKEYED && has_key);
    if (protect && !has_key) return MT_INVALID;
    const uint32_t length=mt_station_eapol_encode(&s->join,(uint16_t)s->station_sequence,packet,size,frame,sizeof(frame));
    return submit_station_data(s,frame,length,0,protect);
}
static int set_address(mt_radio_session *s,const uint8_t mac[6],int shared) {
    uint32_t i,any=0,different=0,permanent=0;
    int error;
    if (!s || !mac || (mac[0]&1u) || (!shared && s->station_context) ||
        (s->awdl_pending_address && !(mac[0]&2u))) return MT_INVALID;
    for (i=0;i<6;++i) {
        any|=mac[i];different|=mac[i]^s->nic.mac[i];permanent|=s->nic.mac[i];
    }
    if (!any || (shared && (!different || !permanent || (s->nic.mac[0]&1u)))) return MT_INVALID;
    error=live(s);
    if (error) return error;
    if (!s->channel.monitor && (!shared || !s->station_context || !s->awdl_pending_address)) return MT_INVALID;
    if (shared && (!s->nic.nss || s->nic.nss>2 || !mt_channel_permits_station(&s->channel))) return MT_INVALID;
    if (s->runtime->data_tx->inflight) return MT_PENDING;
    /* Free the permanent address on OMAC0 before reserving it for OMAC1.
     * No partially acknowledged setup may remain usable. */
    error=update_device(s->runtime,0,mac);
    if (!error && shared && !s->station_context) {
        error=create_station(s);
        if (!error) s->station_context=1;
    }
    if (!error) {
        for (i=0;i<6;++i) s->awdl_address[i]=mac[i];
        s->awdl_pending_address=0;snapshot_rx(s,1);
    }
    return error ? fail(s,error) : MT_OK;
}
int mt_radio_set_address(mt_radio_session *s,const uint8_t mac[6]) {
    return set_address(s,mac,0);
}
int mt_radio_set_address_with_station(mt_radio_session *s,const uint8_t mac[6]) {
    return set_address(s,mac,1);
}
int mt_radio_survey_begin(mt_radio_session *s,mt_radio_survey_observer observe,void *context) {
    uint32_t pending;
    int error=live(s);
    if (error) return error;
    if (!observe || !s->station_context || s->survey_observer) return MT_INVALID;
    /* Never report a beacon that was already queued before this survey.
     * The regular receiver can still hand those records to AWDL. */
    pending=mt_rx_pending_count(&s->runtime->data_rx);
    error=mt_channel_survey(&s->channel,1);
    if (error) return s->channel.fault ? fail(s,error) : error;
    s->survey_observer=observe;s->survey_context=context;s->survey_skip=pending;
    return MT_OK;
}
int mt_radio_survey_end(mt_radio_session *s) {
    int error;
    if (!s) return MT_INVALID;
    if (!s->survey_observer) return MT_OK;
    s->survey_observer=0;s->survey_context=0;s->survey_skip=0;
    error=live(s);
    if (error) return error;
    error=mt_channel_survey(&s->channel,0);
    return s->channel.fault ? fail(s,error) : error;
}
static int station_eapol_received(mt_radio_session *s,const uint8_t *record,uint32_t bytes) {
    uint8_t packet[MT_STATION_ETH_BYTES];
    uint32_t length=mt_station_eapol_decode(&s->join,record,bytes,packet,sizeof(packet));
    if (length && s->eapol_receiver) s->eapol_receiver(s->eapol_context,packet,length);
    return length!=0;
}

static void station_protected_receive(mt_radio_session *s,const uint8_t *dma,uint32_t bytes) {
    mt_rx_ccmp_frame protected;
    uint8_t packet[MT_STATION_ETH_BYTES];
    uint32_t length=0,tid=MT_STATION_RX_QUEUES;
    int group;
    mt_radio_frame_receiver receiver=0;
    void *context=0;
    if (!s->station_bound || mt_rx_ccmp_view(dma,bytes,s->fcs,&protected) ||
        protected.channel!=s->channel.primary || protected.bss!=MT_STATION_OMAC) return;
    group=(protected.mpdu[4]&1u)!=0;
    if (group ? protected.to_local || protected.wcid!=MT_STATION_GROUP_WCID :
        !protected.to_local || protected.wcid!=MT_STATION_PEER_WCID) return;
    mt_station_key *key=&s->station_keys[group ? MT_STATION_GROUP : MT_STATION_PAIRWISE];
    if (!key->installed || key->id!=protected.key_id) return;
    if (!group && s->eapol_receiver) {
        length=mt_station_eapol_decode_protected(&s->join,protected.mpdu,protected.bytes,packet,sizeof(packet),&tid);
        receiver=s->eapol_receiver;
        context=s->eapol_context;
    }
    if (!length && s->station_authorized && s->data_receiver) {
        length=mt_station_data_decode(&s->join,protected.mpdu,protected.bytes,packet,sizeof(packet),group,&tid);
        receiver=s->data_receiver;
        context=s->data_context;
    }
    if (length && mt_station_key_accept_pn(key,protected.key_id,tid,protected.pn))
        receiver(context,packet,length);
}

static int receive_record(mt_radio_session *s,uint8_t *scratch,uint32_t sc,
    uint8_t *out,uint32_t capacity,uint32_t *length,int station) {
    uint32_t consumed,tail,received;
    int error;
    if (length) *length=0;
    if (!scratch || sc<MT_DATA_RX_CAPACITY || !out || !length || capacity<MT_DATA_RX_CAPACITY+22u)
        return MT_INVALID;
    error=mt_radio_service(s,16,&consumed);
    if (error && error!=MT_PENDING) return error;
    if (station ? (s->channel.monitor || (!s->survey_observer && s->join.phase==MT_STATION_IDLE)) :
        !s->channel.monitor) return MT_PENDING;
    tail=s->runtime->data_rx.tail;
    error=mt_runtime_station_receive(s->runtime,scratch,sc,s->fcs,
        s->station_context ? s->nic.nss : 0,out,capacity,length,&received);
    if (s->runtime->mcu.fault || s->runtime->rx.fault || s->runtime->data_rx.fault)
        return fail(s,error ? error : MT_FW_PROTOCOL);
    if (s->survey_observer && tail!=s->runtime->data_rx.tail) {
        if (s->survey_skip) --s->survey_skip;
        else if (!error) s->survey_observer(s->survey_context,out,*length);
    }
    if (tail!=s->runtime->data_rx.tail) {
        if (s->station_rx_skip) --s->station_rx_skip;
        else if (!error && (mt_station_join_observe(&s->join,out,*length) ||
                            (s->join.phase==MT_STATION_ASSOCIATED && station_eapol_received(s,out,*length)))) {
            *length=0;
            return MT_PENDING;
        } else if (error==MT_PENDING && received) station_protected_receive(s,scratch,received);
    }
    return error;
}
int mt_radio_station_poll(mt_radio_session *s,uint8_t *scratch,uint32_t sc,uint8_t *out,uint32_t capacity) {
    uint32_t length;
    return receive_record(s,scratch,sc,out,capacity,&length,1);
}
int mt_radio_receive_record(mt_radio_session *s,uint8_t *scratch,uint32_t sc,
    uint8_t *out,uint32_t capacity,uint32_t *length) {
    return receive_record(s,scratch,sc,out,capacity,length,0);
}
int mt_radio_transmit(mt_radio_session *s,const uint8_t *frame,uint32_t size,
    uint32_t rate,uint32_t no_ack,uint32_t *token) {
    int error=live(s);
    if (error) return error;
    if (!mt_channel_permits_tx(&s->channel)) return MT_INVALID;
    error=mt_raw_tx_submit(s->runtime->data_tx,frame,size,MT_MONITOR_WCID,rate,no_ack,token);
    return s->runtime->data_tx->fault ? fail(s,error) : error;
}
