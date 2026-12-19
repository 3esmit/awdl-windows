/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "radio_device.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "station test line %d failed: %s\n", __LINE__, #expr); \
    exit(EXIT_FAILURE); \
} } while (0)

static const uint8_t nic[6] = {0,0,0x5e,0,0x53,0x10};
static const uint8_t v1[12] = {1,0,0,0, 2,0,0x5e,0,0x53,0x11, 0,0};
static const uint8_t v2[12] = {2,0,0,0, 2,0,0x5e,0,0x53,0x11, 1,0};

static mt_radio_device radio;
static mt_mcu_runtime runtime;
static mt_raw_tx tx;
static mt_chip chip;
static uint8_t reply[MT_RADIO_REPLY_BYTES];
static unsigned calls, fail_at;
static int failure;
enum { MISSING_STATUS = 1 };

/* mt7925_mcu_set_chctx sends BSS 1 and a separate 16-byte RLM TLV.
 * The default fixture is channel 6, 20 MHz, two streams, 2.4 GHz. */
static const uint8_t channel6[] = {
    1,0,0,0, 2,0,16,0, 6,6,0,0, 2,2,0,0, 1,0,0,0
};
static uint8_t expected_rlm[sizeof channel6];

/* Golden command bytes from the pinned mt76_connac_mcu_uni_add_dev layout.
 * The monitor keeps index 0. The unassociated STA uses index 1, WMM 1,
 * CONNECTION_INFRA_STA (0x10001) and reserved WCID 19 - 1 in both fields.
 */
static int send_command(void *ctx, uint32_t cmd, const uint8_t *p, uint32_t len,
                        int wait, uint32_t *status) {
    static const uint8_t monitor[] = {0,255,0,0, 0,0,12,0, 1,0, 2,0,0x5e,0,0x53,0x11};
    static const uint8_t station[] = {1,255,0,0, 0,0,12,0, 1,0, 0,0,0x5e,0,0x53,0x10};
    static const uint8_t bss[] = {
        1,0,0,0, 0,0,32,0, 1,1,1,255, 1,0,1,0, 1,1,0,0,
        0,0,0,0, 18,0,0,0, 0,0,18,0, 0,0,0,0
    };
    CHECK(ctx == &radio && wait == 1 && status);
    ++calls;
    CHECK(calls <= 5);
    CHECK(cmd == (MT_MCU_UNI | (calls == 3 || calls == 4 ? 2u : 1u)));
    if (calls == 4) {
        CHECK(!radio.session.station_context);
        CHECK(len == sizeof expected_rlm && !memcmp(p, expected_rlm, len));
    } else {
        CHECK(len == (calls == 3 ? sizeof bss : sizeof monitor));
        CHECK(memcmp(p, calls == 3 ? bss : calls == 2 ? station : monitor, len) == 0);
    }
    if (calls == fail_at && failure == MT_FW_TIMEOUT) return MT_FW_TIMEOUT;
    if (calls == fail_at && failure == MISSING_STATUS) return MT_OK;
    *status = calls == fail_at ? 1 : 0;
    return MT_OK;
}

static void reset(void) {
    const uint8_t country[2] = {'0','0'};
    mt_radio_session *s = &radio.session;
    memset(&radio, 0, sizeof radio);
    memset(&runtime, 0, sizeof runtime);
    memset(&chip, 0, sizeof chip);
    memset(&tx, 0, sizeof tx);
    calls = fail_at = 0;
    memcpy(expected_rlm, channel6, sizeof channel6);
    radio.start_attempted = s->attempted = s->ready = 1;
    s->stage = 12;
    radio.chip = s->chip = &chip;
    chip.attempted = 1; /* No DMA buffers published, so STOP never touches MMIO. */
    radio.runtime = s->runtime = chip.runtime = &runtime;
    runtime.active = runtime.tx_initialized = runtime.data_prepared = 1;
    runtime.mac_initialized = runtime.power_configured = tx.active = 1;
    runtime.data_tx = &tx;
    runtime.firmware.send = send_command;
    runtime.firmware.context = &radio;
    memcpy(s->nic.mac, nic, sizeof nic);
    s->nic.nss = 2;
    s->nic.bands = 3;
    s->domain.count = 3;
    s->domain.rules[0] = (mt_reg_rule){2402, 2482, 40, 0, 0};
    s->domain.rules[1] = (mt_reg_rule){5170, 5250, 40, 0, 0};
    s->domain.rules[2] = (mt_reg_rule){5735, 5815, 40, 0, 0};
    CHECK(mt_channel_prepare(&s->channel, &runtime, &s->domain, s->nic.bands, 0, country, 0) == MT_OK);
    s->channel.configured = s->channel.monitor = 1;
    s->channel.primary = s->channel.center = 6;
    s->channel.width = 20;
    CHECK(mt_channel_permits_tx(&s->channel));
}

static uint32_t word(unsigned i) {
    return (uint32_t)reply[i] | (uint32_t)reply[i+1]<<8 |
           (uint32_t)reply[i+2]<<16 | (uint32_t)reply[i+3]<<24;
}

static void request(uint32_t op, const uint8_t *data, uint32_t size, int expected) {
    uint32_t length;
    /* The Windows buffered request uses one buffer for input and output. */
    if (size) memcpy(reply, data, size);
    CHECK(mt_radio_request(&radio, op, reply, size, reply, sizeof reply, &length) == MT_OK);
    CHECK(length == sizeof reply && word(0) == sizeof reply && word(4) == 1);
    CHECK(word(8) == (uint32_t)expected);
}

static void protocol(void) {
    uint8_t channel[16] = {1,0,0,0, 6,0,0,0, 6,0,0,0, 20,0,0,0};
    reset();
    request(MT_RADIO_ADDRESS, v1, sizeof v1, MT_OK);
    CHECK(calls == 1 && word(20) == 1);
    reset();
    tx.inflight = 1;
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_PENDING);
    CHECK(calls == 0 && word(20) == 1);
    tx.inflight = 0;
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_OK);
    CHECK(radio.session.station_context == 1);
    CHECK(calls == 4 && word(20) == 1 && !memcmp(reply+68, nic, sizeof nic));
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_OK);
    CHECK(calls == 5);
    request(MT_RADIO_ADDRESS, v1, sizeof v1, MT_INVALID);
    request(MT_RADIO_CHANNEL, channel, sizeof channel, MT_OK);
    channel[4] = channel[8] = 11;
    request(MT_RADIO_CHANNEL, channel, sizeof channel, MT_INVALID);
    CHECK(calls == 5 && word(44) == 6 && word(20) == 1);
    request(MT_RADIO_STOP, NULL, 0, MT_OK);
    CHECK(!radio.session.station_context);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(calls == 5 && word(20) == 0 && word(28) == 1);

    reset();
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_OK);
    CHECK(mt_radio_device_close(&radio, 0) == MT_OK); /* Surprise removal */
    CHECK(!radio.session.station_context && !radio.session.ready && !runtime.active);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(calls == 4);
}

static void channel_context(uint8_t channel, uint8_t band, uint8_t streams) {
    reset();
    radio.session.nic.nss = streams;
    radio.session.channel.primary = radio.session.channel.center = channel;
    CHECK(mt_channel_permits_tx(&radio.session.channel));
    expected_rlm[8] = expected_rlm[9] = channel;
    expected_rlm[12] = expected_rlm[13] = streams;
    expected_rlm[16] = band;
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_OK);
    CHECK(calls == 4 && radio.session.station_context && word(20) == 1);
    CHECK(word(44) == channel && word(48) == channel && word(52) == 20);
}

static void rejected(void) {
    static const uint8_t malformed[][3] = {
        {0,1,0}, {3,1,0}, {1,1,0}, {2,0,0}, {2,2,0}, {2,1,1}
    };
    uint8_t bad[13] = {0};
    uint32_t size;
    reset();
    memcpy(bad, v2, sizeof v2);
    for (unsigned i = 0; i < sizeof malformed / sizeof *malformed; ++i) {
        bad[0] = malformed[i][0];
        bad[10] = malformed[i][1];
        bad[11] = malformed[i][2];
        CHECK(mt_radio_request(&radio, MT_RADIO_ADDRESS, bad, 12, reply, sizeof reply, &size) == MT_INVALID);
        CHECK(size == 0);
    }
    memcpy(bad, v2, sizeof v2);
    CHECK(mt_radio_request(&radio, MT_RADIO_ADDRESS, bad, 11, reply, sizeof reply, &size) == MT_INVALID);
    CHECK(mt_radio_request(&radio, MT_RADIO_ADDRESS, bad, 13, reply, sizeof reply, &size) == MT_INVALID);
    bad[4] |= 1;
    request(MT_RADIO_ADDRESS, bad, 12, MT_INVALID);
    memset(bad+4, 0, 6);
    request(MT_RADIO_ADDRESS, bad, 12, MT_INVALID);
    memcpy(bad+4, nic, 6);
    request(MT_RADIO_ADDRESS, bad, 12, MT_INVALID);
    CHECK(!calls && radio.session.ready);
    radio.session.nic.mac[0] = 1;
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    memset(radio.session.nic.mac, 0, 6);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(!calls && radio.session.ready);
    reset();
    radio.session.nic.nss = 0;
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    radio.session.nic.nss = 3;
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(!calls && radio.session.ready);
    reset();
    radio.session.channel.center = 8;
    radio.session.channel.width = 40;
    CHECK(mt_channel_permits_tx(&radio.session.channel));
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(!calls && radio.session.ready);
    reset();
    radio.session.domain.rules[0].flags = 0x80; /* no initiation of radiation */
    CHECK(!mt_channel_permits_tx(&radio.session.channel));
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(!calls && radio.session.ready);
    reset();
    radio.session.ready = 0;
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(!calls);
}

static void failed_command(unsigned index, int response) {
    int error = response == MISSING_STATUS ? MT_FW_PROTOCOL : response;
    reset();
    fail_at = index;
    failure = response;
    if (index == 5) request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_OK);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, error);
    CHECK(calls == index && word(12) == (uint32_t)error);
    CHECK(!radio.session.station_context);
    CHECK(word(20) == 0 && word(28) == 1 && !runtime.active && !tx.active);
    request(MT_RADIO_STATUS, NULL, 0, MT_OK);
    CHECK(word(12) == (uint32_t)error && word(20) == 0 && word(28) == 1);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(calls == index);
}

static int monitor_command(void *ctx, uint32_t cmd, const uint8_t *p, uint32_t len,
                           int wait, uint32_t *status) {
    static const uint8_t disable[] = {0,0,0,0, 0,0,8,0, 0,0,0,0};
    static const uint8_t enable[] = {0,0,0,0, 0,0,8,0, 1,0,0,0};
    static const uint8_t channel[] = {0,0,0,0, 1,0,16,0, 0,0,1,0, 6,0,6,0, 1,0,0,0};
    CHECK(ctx == &radio && wait == 1 && status);
    ++calls;
    CHECK(calls <= 5 && radio.session.station_context && runtime.active);
    CHECK(radio.session.channel.monitor == (calls <= 2));
    if (calls == 2 || calls == 5) {
        uint8_t filter[72] = {0};
        filter[4] = 12; filter[6] = 68; filter[15] = 0x80;
        if (calls == 5) filter[12] = 0x60;
        CHECK(cmd == (MT_MCU_UNI | 8u) && len == sizeof filter && !memcmp(p, filter, len));
    } else {
        const uint8_t *expected = calls == 1 ? disable : calls == 3 ? enable : channel;
        CHECK(cmd == (MT_MCU_UNI | 0x24u));
        CHECK(len == (calls == 4 ? sizeof channel : sizeof enable));
        CHECK(!memcmp(p, expected, len));
    }
    if (calls == fail_at && failure == MT_FW_TIMEOUT) return MT_FW_TIMEOUT;
    if (calls == fail_at && failure == MISSING_STATUS) return MT_OK;
    *status = calls == fail_at ? 1 : 0;
    return MT_OK;
}

static void awdl_switch(unsigned at, int response) {
    const uint8_t pause[] = {1,0,0,0, 0,0,0,0}, resume[] = {1,0,0,0, 1,0,0,0};
    const uint8_t invalid[] = {1,0,0,0, 2,0,0,0};
    uint8_t channel[] = {1,0,0,0, 6,0,0,0, 6,0,0,0, 20,0,0,0};
    static const uint8_t frame[24] = {0xd0};
    uint32_t size, token = 0;
    int error = response == MISSING_STATUS ? MT_FW_PROTOCOL : response;
    reset();
    request(MT_RADIO_AWDL, pause, sizeof pause, MT_INVALID);
    CHECK(!calls && radio.session.channel.monitor);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_OK);
    CHECK(calls == 4);
    calls = 0;
    runtime.firmware.send = monitor_command;
    fail_at = at;
    failure = response;
    CHECK(mt_radio_request(&radio, MT_RADIO_AWDL, invalid, sizeof invalid, reply, sizeof reply, &size) == MT_INVALID);
    CHECK(!size && !calls);
    tx.inflight = 1;
    request(MT_RADIO_AWDL, pause, sizeof pause, MT_PENDING);
    CHECK(!calls && word(20) == 1 && word(56) == 1);
    tx.inflight = 0;
    request(MT_RADIO_AWDL, resume, sizeof resume, MT_OK);
    CHECK(!calls && word(20) == 1);
    request(MT_RADIO_AWDL, pause, sizeof pause, at && at <= 2 ? error : MT_OK);
    if (!at || at > 2) {
        CHECK(calls == 2 && !word(20) && !word(28));
        CHECK(radio.session.station_context && radio.session.ready && runtime.active && tx.active);
        CHECK(!radio.session.channel.monitor && radio.session.channel.configured);
        CHECK(mt_radio_transmit(&radio.session, frame, sizeof frame, 0, 0, &token) == MT_INVALID);
        CHECK(!mt_channel_permits_tx(&radio.session.channel));
        request(MT_RADIO_STATUS, NULL, 0, MT_OK);
        CHECK(!word(20) && word(44) == 6);
        request(MT_RADIO_AWDL, pause, sizeof pause, MT_OK);
        request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
        request(MT_RADIO_CHANNEL, channel, sizeof channel, MT_OK);
        channel[4] = channel[8] = 11;
        request(MT_RADIO_CHANNEL, channel, sizeof channel, MT_INVALID);
        CHECK(calls == 2 && word(44) == 6);
        request(MT_RADIO_AWDL, resume, sizeof resume, at ? error : MT_OK);
    }
    if (at) {
        CHECK(calls == at && word(12) == (uint32_t)error && !word(20) && word(28));
        CHECK(!radio.session.station_context && !runtime.active && !tx.active);
        request(MT_RADIO_AWDL, resume, sizeof resume, MT_INVALID);
        CHECK(calls == at);
        return;
    }
    CHECK(calls == 5 && word(20) && !word(28) && word(44) == 6);
    CHECK(radio.session.station_context && tx.active && mt_channel_permits_tx(&radio.session.channel));
    request(MT_RADIO_AWDL, resume, sizeof resume, MT_OK);
    CHECK(calls == 5);
    request(MT_RADIO_STOP, NULL, 0, MT_OK);
    CHECK(calls == 5 && !radio.session.station_context && !runtime.active && !tx.active);
}

static int station_filter(void *ctx, uint32_t cmd, const uint8_t *p, uint32_t len,
                          int wait, uint32_t *status) {
    uint8_t expected[72] = {0};
    expected[4] = 12; expected[6] = 68; expected[15] = 0x80;
    CHECK(ctx == &radio && wait == 1 && status);
    CHECK(cmd == (MT_MCU_UNI | 8u) && len == sizeof expected && !memcmp(p, expected, len));
    CHECK(!radio.session.channel.monitor && !radio.session.channel.primary && !calls);
    ++calls;
    *status = fail_at ? 1 : 0;
    return MT_OK;
}

static void parked_station(void) {
    const uint8_t resume[] = {1,0,0,0, 1,0,0,0};
    uint8_t global[sizeof v2];
    mt_channel_control *channel = &radio.session.channel;
    reset();
    CHECK(mt_channel_stage_station(channel,149) == MT_INVALID);
    channel->monitor = channel->primary = channel->center = channel->width = 0;
    runtime.firmware.send = station_filter;
    CHECK(mt_channel_stage_station(channel,14) == MT_INVALID);
    CHECK(mt_channel_stage_station(channel,100) == MT_INVALID);
    radio.session.domain.rules[2].flags = 0x80;
    CHECK(mt_channel_stage_station(channel,149) == MT_INVALID && !calls);
    radio.session.domain.rules[2].flags = 0;
    CHECK(mt_channel_stage_station(channel,149) == MT_OK);
    CHECK(calls == 1 && !channel->monitor && channel->primary == 149 && channel->center == 149 && channel->width == 20);
    CHECK(!mt_channel_permits_tx(channel) && mt_channel_permits_station(channel));
    CHECK(mt_channel_stage_station(channel,44) == MT_INVALID && calls == 1);

    /* The boot path creates the secondary context with the same DEV/BSS/RLM
     * commands exercised above. Start with that acknowledged state here. */
    radio.session.station_context = radio.session.awdl_pending_address = 1;
    runtime.firmware.send = send_command;
    calls = 0;
    request(MT_RADIO_AWDL, resume, sizeof resume, MT_INVALID);
    memcpy(global, v2, sizeof global);
    global[4] = 0;
    request(MT_RADIO_ADDRESS, global, sizeof global, MT_INVALID);
    request(MT_RADIO_ADDRESS, v1, sizeof v1, MT_INVALID);
    CHECK(!calls && radio.session.awdl_pending_address);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_OK);
    CHECK(calls == 1 && !word(20) && !word(28) && word(44) == 149);
    CHECK(radio.session.station_context && !radio.session.awdl_pending_address && !channel->monitor);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(calls == 1);
    request(MT_RADIO_STOP, NULL, 0, MT_OK);
    CHECK(!radio.session.station_context && !runtime.active);

    reset();
    channel->monitor = channel->primary = channel->center = channel->width = 0;
    runtime.firmware.send = station_filter;
    fail_at = 1;
    CHECK(mt_channel_stage_station(channel,149) == MT_FW_PROTOCOL);
    CHECK(calls == 1 && !channel->configured && !channel->primary && !channel->monitor);
}

static int scan_filter(void *ctx,uint32_t cmd,const uint8_t *p,uint32_t len,int wait,uint32_t *status) {
    uint8_t filter[72]={0};
    filter[4]=12;filter[6]=68;filter[12]=calls==0 ? 0x40 : 0;filter[15]=0x80;
    CHECK(ctx==&radio && cmd==(MT_MCU_UNI|8u) && wait==1 && status);
    CHECK(calls<2 && len==sizeof filter && !memcmp(p,filter,len));
    ++calls;
    *status=fail_at==calls ? 1 : 0;
    return MT_OK;
}

static void observe_no_packet(void *ctx,const uint8_t *p,uint32_t size) {
    (void)ctx;(void)p;(void)size;
    CHECK(0);
}

static void fixed_scan(void) {
    reset();
    CHECK(mt_radio_survey_begin(&radio.session,observe_no_packet,&radio)==MT_INVALID);
    CHECK(!calls);
    radio.session.station_context=1;
    CHECK(mt_radio_survey_begin(&radio.session,observe_no_packet,&radio)==MT_OK);
    CHECK(radio.session.channel.monitor && radio.session.channel.surveying && !calls);
    CHECK(mt_radio_survey_end(&radio.session)==MT_OK);
    CHECK(radio.session.channel.monitor && !radio.session.channel.surveying && !calls);

    radio.session.channel.monitor=0;
    runtime.firmware.send=scan_filter;
    CHECK(mt_radio_survey_begin(&radio.session,observe_no_packet,&radio)==MT_OK);
    CHECK(radio.session.survey_observer==observe_no_packet && radio.session.channel.surveying && calls==1);
    CHECK(mt_radio_survey_begin(&radio.session,observe_no_packet,&radio)==MT_INVALID && calls==1);
    CHECK(mt_radio_channel(&radio.session,44,44,20)==MT_INVALID && calls==1);
    CHECK(mt_radio_survey_end(&radio.session)==MT_OK);
    CHECK(!radio.session.survey_observer && !radio.session.channel.surveying && calls==2);
    CHECK(!radio.session.channel.monitor && radio.session.channel.primary==6 && runtime.active && tx.active);

    reset();
    radio.session.station_context=1;
    radio.session.channel.monitor=0;
    runtime.firmware.send=scan_filter;
    fail_at=2;
    CHECK(mt_radio_survey_begin(&radio.session,observe_no_packet,&radio)==MT_OK);
    CHECK(mt_radio_survey_end(&radio.session)==MT_FW_PROTOCOL);
    CHECK(calls==2 && !radio.session.survey_observer && !runtime.active && !tx.active);
}

static void beacon_signal(void) {
    /* Group order 4,1,2,3,5. Include header padding so the end of the
     * descriptor cannot be used to guess where the signal bytes live. */
    uint8_t packet[256], legacy[256], record[256];
    uint32_t size, old, len;
    for (unsigned flags=0; flags<32; ++flags) {
        unsigned start=32+16*((flags>>3&1)+(flags&1)+(flags>>1&1));
        unsigned offset=start+(flags&4 ? 16 : 0)+(flags&16 ? 96 : 0)+6;
        uint8_t *frame=packet+offset;
        size=offset+36;
        memset(packet,0,sizeof packet);
        packet[0]=(uint8_t)size;
        packet[3]=2<<3;
        packet[6]=(uint8_t)flags;
        packet[9]=3<<5;
        packet[13]=149;
        frame[0]=0x80;
        memset(frame+4,255,6);
        frame[10]=frame[16]=2;
        frame[32]=100;
        frame[34]=0x11;
        if (flags&4) {
            packet[start+12]=101;
            packet[start+13]=156;
            packet[start+14]=218;
        }
        if ((flags&16) && !(flags&4)) {
            CHECK(mt_rx_station_record(packet,size,0,2,record,sizeof record,&len,NULL)==MT_INVALID);
            CHECK(!len);
            continue;
        }
        CHECK(mt_rx_radio_record(packet,size,0,legacy,sizeof legacy,&old)==MT_OK);
        CHECK(old==58 && legacy[10]==14 && legacy[12]==10 && !memcmp(legacy+22,frame,36));
        for (unsigned chains=0; chains<=3; ++chains) {
            CHECK(mt_rx_station_record(packet,size,0,chains,record,sizeof record,&len,NULL)==MT_OK);
            if (!(flags&4) || !chains || chains>2) {
                CHECK(len==old && !memcmp(record,legacy,old));
                continue;
            }
            CHECK(len==59 && record[4]==51 && record[10]==15 && record[12]==0x2a);
            CHECK(!memcmp(record+16,legacy+16,6) && !memcmp(record+23,frame,36));
            CHECK((int8_t)record[22]==(chains==1 ? -59 : -32));
        }
        if (!(flags&4)) continue;
        CHECK(mt_rx_station_record(packet,size,0,2,record,old,&len,NULL)==MT_OK);
        CHECK(len==old && !memcmp(record,legacy,old));
        CHECK(mt_rx_station_record(packet,size,0,2,record,old-1,&len,NULL)==MT_FULL && !len);
        packet[0]=(uint8_t)(start+15);
        CHECK(mt_rx_station_record(packet,size,0,2,record,sizeof record,&len,NULL)==MT_INVALID && !len);
        packet[0]=(uint8_t)size;
        packet[start+13]=255;
        CHECK(mt_rx_station_record(packet,size,0,2,record,sizeof record,&len,NULL)==MT_OK);
        CHECK(len==59 && (int8_t)record[22]==-59);
        packet[start+12]=221;
        CHECK(mt_rx_station_record(packet,size,0,2,record,sizeof record,&len,NULL)==MT_OK);
        CHECK(len==old && !memcmp(record,legacy,old));
        packet[start+12]=packet[start+13]=0;
        CHECK(mt_rx_station_record(packet,size,0,2,record,sizeof record,&len,NULL)==MT_OK);
        CHECK(len==old && !memcmp(record,legacy,old));
        packet[start+13]=220;
        CHECK(mt_rx_station_record(packet,size,0,2,record,sizeof record,&len,NULL)==MT_OK);
        CHECK(len==59 && record[22]==0);
        for (unsigned i=0; i<2; ++i) {
            frame[0]=i ? 0x88 : 0xd0; /* AWDL QoS data and action */
            CHECK(mt_rx_radio_record(packet,size,0,legacy,sizeof legacy,&old)==MT_OK);
            CHECK(mt_rx_station_record(packet,size,0,2,record,sizeof record,&len,NULL)==MT_OK);
            CHECK(len==old && !memcmp(record,legacy,old));
        }
    }
}

int main(void) {
    beacon_signal();
    protocol();
    for (uint8_t nss = 1; nss <= 2; ++nss) {
        channel_context(6, 1, nss);
        channel_context(36, 2, nss);
        channel_context(44, 2, nss);
        channel_context(149, 2, nss);
    }
    rejected();
    awdl_switch(0, 0);
    parked_station();
    fixed_scan();
    for (unsigned i = 1; i <= 5; ++i) {
        failed_command(i, MT_FW_PROTOCOL);
        failed_command(i, MT_FW_TIMEOUT);
        failed_command(i, MISSING_STATUS);
        awdl_switch(i, MT_FW_PROTOCOL);
        awdl_switch(i, MT_FW_TIMEOUT);
        awdl_switch(i, MISSING_STATUS);
    }
    return 0;
}
