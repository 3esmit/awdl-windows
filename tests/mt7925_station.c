/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "radio_device.h"
#include "mcu_memory.h"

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

static const uint8_t ap[6]={2,0,0,0,0,0x42};
static const uint8_t ap_ssid[]={'L','a','b'};
static const uint8_t ap_beacon[]={
    0,0,0,0,0,0,0,0, 100,0, 0x11,0,
    0,3,'L','a','b', 1,3,0x8c,0x98,0xb0, 3,1,149, 5,4,0,2,0,0,
    48,20,1,0, 0,15,172,4, 1,0,0,15,172,4, 1,0,0,15,172,2, 0,0
};
static mt_desc join_tx_desc[8],join_mcu_desc[4],join_rx_desc[4];
static uint8_t join_tx_pool[4*MT_TX_SLOT_BYTES],join_mcu_pool[4*128],join_rx_pool[4*128];
static uint8_t join_scratch[MT_DATA_RX_CAPACITY],join_rx[MT_DATA_RX_CAPACITY+22];
static uint32_t join_states[4],join_slots[8],join_sent;

static int join_mcu(void *ctx,uint32_t cmd,const uint8_t *p,uint32_t len,int wait,uint32_t *status) {
    static const uint8_t bss[]={
        1,0,0,0, 0,0,32,0, 1,1,1,255, 1,0,1,0, 1,1, 2,0,0,0,0,0x42,
        18,0,100,0, 2,1,1,0, 3,0,0,1
    };
    static const uint8_t peer[]={
        1,1,2,0, 1,1,0,0, 0,0,20,0, 2,0,1,0, 1,0, 0,0, 2,0,0,0,0,0x42,
        3,0, 0x2b,0,8,0, 0,1,1,0
    };
    static const uint8_t remove[] ={1,1,2,0,1,1,0,0, 0x25,0,8,0,0,0,0,0,0x23,0,4,0};
    uint8_t expected[sizeof bss];
    CHECK(ctx==&radio && wait && status);
    ++calls;
    if (calls==1 || calls==4 || calls==6) {
        CHECK(cmd==(MT_MCU_UNI|2u) && len==sizeof bss);
        memcpy(expected,bss,sizeof bss);
        if (calls==4) expected[16]=0;
        if (calls==6) {
            memset(expected+18,0,18);
            expected[24]=expected[30]=18;
        }
        CHECK(!memcmp(expected,p,len));
    } else if (calls==2 || calls==3) {
        CHECK(cmd==(MT_MCU_UNI|3u) && len==sizeof peer && p[16]==1);
        memcpy(expected,peer,sizeof peer);
        if (calls==3) {expected[18]=0x59;expected[19]=1;expected[26]=1;}
        CHECK(!memcmp(expected,p,len));
    } else {
        CHECK(calls==5 && cmd==(MT_MCU_UNI|3u) && len==sizeof remove && !memcmp(remove,p,len));
    }
    *status=calls==fail_at ? 1u : 0u;
    return MT_OK;
}

static void join_barrier(void *ctx) {CHECK(ctx==&radio);}
static int join_read(void *ctx,uint32_t offset,uint32_t *value) {
    CHECK(ctx==&radio && offset==0xd430cu);
    *value=tx.ring.head;
    return MT_OK;
}
static int join_tx_push(void *ctx,uint32_t index) {
    CHECK(ctx==&radio && index==tx.ring.head);
    ++join_sent;
    return MT_OK;
}
static int join_rx_push(void *ctx,uint32_t index) {
    CHECK(ctx==&radio && index<4);
    return MT_OK;
}
static void join_reset(void) {
    const mt_tx_io io={&radio,join_barrier,join_tx_push};
    reset();
    memset(&tx,0,sizeof tx);
    CHECK(mt_raw_tx_prepare(&tx,join_tx_desc,0x1000,8,join_tx_pool,0x2000,sizeof join_tx_pool,
                            join_states,4,join_slots,&io)==MT_OK);
    CHECK(mt_raw_tx_activate(&tx)==MT_OK);
    CHECK(mt_rx_init(&runtime.rx,join_mcu_desc,0x10000,4,128,128)==MT_OK);
    CHECK(mt_rx_init(&runtime.data_rx,join_rx_desc,0x10200,4,128,128)==MT_OK);
    runtime.rx_pool=join_mcu_pool;runtime.data_rx_pool=join_rx_pool;
    runtime.rx_io=runtime.data_rx_io=(mt_rx_io){&radio,join_barrier,join_rx_push};
    runtime.hardware.context=&radio;runtime.hardware.barrier=join_barrier;runtime.hardware.read=join_read;
    runtime.firmware.send=join_mcu;
    radio.session.station_context=1;
    radio.session.channel.primary=radio.session.channel.center=149;
    join_sent=0;
}
static void join_rx_reply(uint8_t fc,uint16_t status,uint16_t aid,int wrong_ap) {
    uint32_t index=runtime.data_rx.tail;
    uint8_t *p=join_rx_pool+128u*index,*frame=p+32,*body=frame+24;
    const unsigned bytes=62;
    memset(p,0,bytes);
    p[0]=bytes;p[3]=2u<<3;p[13]=149;
    frame[0]=fc;
    memcpy(frame+4,nic,6);memcpy(frame+10,ap,6);memcpy(frame+16,ap,6);
    if (wrong_ap) {frame[15]^=1;frame[21]^=1;}
    if (fc==0xb0) {
        body[2]=2;body[4]=(uint8_t)status;body[5]=(uint8_t)(status>>8);
    } else {
        body[0]=0x11;body[2]=(uint8_t)status;body[3]=(uint8_t)(status>>8);
        body[4]=(uint8_t)aid;body[5]=(uint8_t)(aid>>8);
    }
    join_rx_desc[index].ctrl=MT_DMA_DONE|MT_DMA_LAST0|(bytes<<16);
}
static void join_tx_release(uint32_t token) {
    const uint8_t command[12]={12,0,1,0x30, 0,0,4,0, (uint8_t)token,0x80,0xff,0x3f};
    CHECK(tx.states[token]!=0 && mt_raw_tx_free(&tx,command,sizeof command)==MT_OK);
    CHECK(tx.states[token]==0);
}
static const uint8_t test_eapol[]={2,3,0,3,2,0,0};

static void observe_station_eapol(void *ctx,const uint8_t *packet,uint32_t bytes) {
    unsigned *received=ctx;
    CHECK(bytes==14+sizeof test_eapol && !memcmp(packet,nic,6) && !memcmp(packet+6,ap,6));
    CHECK(packet[12]==0x88 && packet[13]==0x8e && !memcmp(packet+14,test_eapol,sizeof test_eapol));
    ++*received;
}

static void join_rx_eapol(uint16_t flags,uint32_t qos,int wrong_peer,int wrong_length,uint32_t fcs) {
    static const uint8_t llc[]={0xaa,0xaa,3,0,0,0,0x88,0x8e};
    const uint32_t index=runtime.data_rx.tail;
    uint8_t *p=join_rx_pool+128u*index,*frame=p+32,*body=frame+24+2*qos;
    const uint32_t bytes=32+24+2*qos+sizeof llc+sizeof test_eapol+4*fcs;
    memset(p,0,bytes);
    p[0]=(uint8_t)bytes;p[3]=2u<<3;p[13]=149;
    frame[0]=qos ? 0x88 : 8;
    frame[1]=(uint8_t)(flags>>8);
    memcpy(frame+4,nic,6);memcpy(frame+10,ap,6);memcpy(frame+16,ap,6);
    if (wrong_peer) frame[15]^=1;
    memcpy(body,llc,sizeof llc);
    memcpy(body+sizeof llc,test_eapol,sizeof test_eapol);
    if (wrong_length) ++body[sizeof llc+3];
    join_rx_desc[index].ctrl=MT_DMA_DONE|MT_DMA_LAST0|(bytes<<16);
}

static void station_association(void) {
    mt_radio_session *s=&radio.session;
    uint32_t size,tokens;
    uint8_t ethernet[14+sizeof test_eapol]={0};
    unsigned received=0;
    const uint8_t *sent;
    join_reset();
    mt_radio_station_set_eapol_receiver(s,observe_station_eapol,&received);
    memcpy(ethernet,ap,6);memcpy(ethernet+6,nic,6);ethernet[12]=0x88;ethernet[13]=0x8e;
    memcpy(ethernet+14,test_eapol,sizeof test_eapol);
    CHECK(mt_radio_station_send_eapol(s,ethernet,sizeof ethernet,MT_EAPOL_CLEAR_WHEN_UNKEYED)==MT_INVALID);
    CHECK(mt_radio_station_begin(s,ap,ap_ssid,sizeof ap_ssid,ap_beacon,sizeof ap_beacon)==MT_OK);
    CHECK(calls==2 && s->join.phase==MT_STATION_AUTH_READY && !s->station_bound);
    join_rx_reply(0xb0,0,0,0);
    CHECK(mt_radio_station_step(s)==MT_PENDING && join_sent==1 && s->join.phase==MT_STATION_AUTH_SENT);
    sent=join_tx_pool+MT_TXWI_BYTES;
    CHECK(sent[0]==0xb0 && !memcmp(sent+4,ap,6) && !memcmp(sent+10,nic,6));
    CHECK(join_tx_pool[4]==MT_STATION_PEER_WCID && (join_tx_pool[7]&0x7e)==2);
    CHECK(mt_radio_transmit(s,sent,30,18,0,&tokens)==MT_INVALID && join_sent==1);
    CHECK(mt_radio_station_cancel(s)==MT_PENDING && calls==2);
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx,&size)==MT_OK && size);
    CHECK(s->join.phase==MT_STATION_AUTH_SENT && !s->station_rx_skip);
    join_rx_reply(0xb0,0,0,1);
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx,&size)==MT_OK && size);
    CHECK(s->join.phase==MT_STATION_AUTH_SENT);
    join_rx_reply(0xb0,0,0,0);
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx,&size)==MT_PENDING && !size);
    CHECK(s->join.phase==MT_STATION_ASSOC_READY);
    CHECK(mt_radio_station_step(s)==MT_PENDING && join_sent==1);
    join_tx_release(s->station_token);
    CHECK(mt_radio_station_step(s)==MT_PENDING && join_sent==2 && s->join.phase==MT_STATION_ASSOC_SENT);
    sent=join_tx_pool+MT_TX_SLOT_BYTES+MT_TXWI_BYTES;
    CHECK(sent[0]==0 && sent[22]==16 && sent[24]==0x11);
    CHECK(s->join.request_bytes==36 && !memcmp(s->join.request,sent+24,s->join.request_bytes));
    join_rx_reply(0x10,0,0x0000,0);
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx,&size)==MT_OK && size);
    CHECK(s->join.phase==MT_STATION_ASSOC_SENT);
    join_rx_reply(0x10,0,0xc159,0);
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx,&size)==MT_PENDING && !size);
    CHECK(s->join.phase==MT_STATION_ASSOCIATED && s->join.aid==0x159 && !s->station_bound);
    CHECK(mt_radio_station_step(s)==MT_PENDING && calls==2);
    join_tx_release(s->station_token);
    CHECK(mt_radio_station_step(s)==MT_OK && s->station_bound && calls==4 && s->channel.monitor);
    CHECK(mt_radio_station_step(s)==MT_OK && calls==4);
    join_rx_eapol(0x0200,0,1,0,0);
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx,&size)==MT_OK && size);
    join_rx_eapol(0x0200,0,0,1,0);
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx,&size)==MT_OK && size);
    join_rx_eapol(0x4200,0,0,0,0);
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx,&size)==MT_PENDING && !size);
    CHECK(received==0);
    join_rx_eapol(0x0200,0,0,0,0);
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx,&size)==MT_PENDING && !size);
    CHECK(received==1);
    s->fcs=1;
    s->channel.monitor=0;
    join_rx_eapol(0x2a00,1,0,0,1);
    CHECK(mt_radio_station_poll(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx)==MT_PENDING);
    CHECK(received==2);
    s->fcs=0;
    s->channel.monitor=1;
    ethernet[12]=0x08;ethernet[13]=0; /* Ordinary IPv4 remains blocked. */
    CHECK(mt_radio_station_send_eapol(s,ethernet,sizeof ethernet,MT_EAPOL_CLEAR_WHEN_UNKEYED)==MT_INVALID && join_sent==2);
    ethernet[12]=0x88;ethernet[13]=0x8e;
    ethernet[5]^=1;
    CHECK(mt_radio_station_send_eapol(s,ethernet,sizeof ethernet,MT_EAPOL_CLEAR_WHEN_UNKEYED)==MT_INVALID && join_sent==2);
    ethernet[5]^=1;
    CHECK(mt_radio_station_send_eapol(s,ethernet,sizeof ethernet,MT_EAPOL_REQUIRE_CCMP)==MT_INVALID && join_sent==2);
    CHECK(mt_radio_station_send_eapol(s,ethernet,sizeof ethernet,MT_EAPOL_CLEAR_WHEN_UNKEYED)==MT_OK && join_sent==3);
    sent=join_tx_pool+2*MT_TX_SLOT_BYTES+MT_TXWI_BYTES;
    CHECK(sent[0]==8 && sent[1]==1 && sent[22]==32 && sent[30]==0x88 && sent[31]==0x8e);
    CHECK(!memcmp(sent+4,ap,6) && !memcmp(sent+10,nic,6) && !memcmp(sent+16,ap,6));
    CHECK(!memcmp(sent+32,test_eapol,sizeof test_eapol));
    CHECK((sent[-61]&0x3f)==0x20 && sent[-60]==MT_STATION_PEER_WCID);
    CHECK(mt_radio_station_send_eapol(s,ethernet,sizeof ethernet,MT_EAPOL_CLEAR_WHEN_UNKEYED)==MT_PENDING && join_sent==3);
    CHECK(mt_radio_station_cancel(s)==MT_PENDING);
    (void)mt_radio_service(s,16,&size);
    join_tx_release(s->station_token);
    CHECK(mt_radio_station_cancel(s)==MT_OK && calls==6 && !s->station_bound && s->join.phase==MT_STATION_IDLE);
    CHECK(mt_radio_station_send_eapol(s,ethernet,sizeof ethernet,MT_EAPOL_CLEAR_WHEN_UNKEYED)==MT_INVALID && join_sent==3);
    CHECK(s->channel.monitor && s->channel.primary==149 && runtime.active && tx.active);
}

static void rejected_station_association(void) {
    mt_radio_session *s=&radio.session;
    uint8_t beacon[sizeof ap_beacon];
    uint32_t size;
    join_reset();
    memcpy(beacon,ap_beacon,sizeof beacon);
    beacon[sizeof beacon-2]=0x40; /* Mandatory management protection. */
    CHECK(mt_radio_station_begin(s,ap,ap_ssid,sizeof ap_ssid,beacon,sizeof beacon)==MT_INVALID);
    memcpy(beacon,ap_beacon,sizeof beacon);
    beacon[sizeof beacon-15]=2; /* A non-CCMP group cipher. */
    CHECK(mt_radio_station_begin(s,ap,ap_ssid,sizeof ap_ssid,beacon,sizeof beacon)==MT_INVALID);
    CHECK(mt_radio_station_begin(s,ap,ap_ssid,sizeof ap_ssid,ap_beacon,sizeof ap_beacon-1)==MT_INVALID);
    CHECK(!calls && !join_sent && s->join.phase==MT_STATION_IDLE);

    CHECK(mt_radio_station_begin(s,ap,ap_ssid,sizeof ap_ssid,ap_beacon,sizeof ap_beacon)==MT_OK);
    CHECK(mt_radio_station_step(s)==MT_PENDING && join_sent==1);
    s->channel.monitor=0;
    join_rx_reply(0xb0,13,0,0);
    CHECK(mt_radio_station_poll(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx)==MT_PENDING);
    CHECK(s->join.phase==MT_STATION_REFUSED && s->join.status==13 && !s->station_bound);
    CHECK(mt_radio_station_step(s)==MT_INVALID && join_sent==1);
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof join_scratch,join_rx,sizeof join_rx,&size)==MT_PENDING && !size);

    join_reset();
    fail_at=2;
    CHECK(mt_radio_station_begin(s,ap,ap_ssid,sizeof ap_ssid,ap_beacon,sizeof ap_beacon)==MT_FW_PROTOCOL);
    CHECK(!join_sent && !s->station_bound && !runtime.active && s->join.phase==MT_STATION_IDLE);
}

static unsigned key_commands,security_commands,leave_commands,port_commands;

static int station_key_mcu(void *ctx,uint32_t cmd,const uint8_t *payload,uint32_t size,int wait,uint32_t *status) {
    static const uint8_t security[]={1,0,0,0,16,0,8,0,7,6,4,0};
    static const uint8_t clear_security[]={1,0,0,0,16,0,8,0,0,1,0,0};
    static const uint8_t zeros[48]={0};
    CHECK(ctx==&radio && wait==1);
    ++calls;
    if (cmd==(MT_MCU_UNI|2u) && size==sizeof security) {
        CHECK(!memcmp(payload,security_commands ? clear_security : security,size));
        ++security_commands;
    } else if (cmd==(MT_MCU_UNI|3u) && size==MT_STATION_KEY_REQUEST_BYTES) {
        const unsigned pairwise=payload[1]==MT_STATION_PEER_WCID;
        const uint8_t wcid=pairwise ? MT_STATION_PEER_WCID : MT_STATION_GROUP_WCID;
        CHECK(payload[0]==1 && payload[1]==wcid && payload[2]==1 && payload[4]==1 &&
              payload[5]==(pairwise ? 1 : 0x0e));
        CHECK(payload[8]==0x27 && payload[10]==68 && payload[12]<=1 && payload[13]==pairwise && payload[14]==pairwise);
        CHECK(!memcmp(payload+16,ap,6) && payload[22]==1 && payload[26]==wcid && payload[27]==1);
        if (payload[12]) {
            CHECK(payload[23]==4 && payload[24]==(pairwise ? 0 : 2) && payload[25]==16);
            CHECK(payload[28]==(pairwise ? 1 : 2) && !memcmp(payload+29,zeros,47));
        } else CHECK(!payload[23] && !payload[24] && !payload[25] && !memcmp(payload+28,zeros,48));
        ++key_commands;
    } else if (cmd==(MT_MCU_UNI|3u) && size==36) {
        CHECK(payload[0]==MT_STATION_OMAC && payload[1]==MT_STATION_PEER_WCID &&
            payload[16]==(port_commands%2==0 ? 2 : 1) && !memcmp(payload+20,ap,6));
        ++port_commands;
    } else {
        CHECK((cmd==(MT_MCU_UNI|3u) && size==20) || (cmd==(MT_MCU_UNI|2u) && size==36));
        ++leave_commands;
    }
    *status=calls==fail_at;
    return MT_OK;
}

static void key_associated_fixture(void) {
    join_reset();
    key_commands=security_commands=leave_commands=port_commands=0;
    radio.session.join.phase=MT_STATION_ASSOCIATED;
    radio.session.join.rate_table=18;
    radio.session.station_bound=1;
    radio.session.station_generation=1;
    memcpy(radio.session.join.bssid,ap,sizeof(ap));
    memcpy(radio.session.join.local,nic,sizeof(nic));
    runtime.firmware.send=station_key_mcu;
}

static void station_keys(void) {
    mt_radio_session *s=&radio.session;
    mt_station_key_change keys[2]={{0,{1},MT_STATION_PAIRWISE,0},{0x010203040506ULL,{2},MT_STATION_GROUP,2}};
    mt_station_key_change wrong=keys[1];
    mt_station_key *group=&s->station_keys[MT_STATION_GROUP];
    const uint8_t empty[sizeof(s->station_keys)]={0};
    key_associated_fixture();
    CHECK(mt_radio_station_change_keys(s,keys,2,1)==MT_OK && key_commands==2 && security_commands==1);
    CHECK(s->station_keys[MT_STATION_PAIRWISE].installed && group->installed);
    CHECK(group->id==2 && group->receive_pn[0]==keys[1].receive_pn);
    CHECK(!mt_station_key_accept_pn(group,2,0,keys[1].receive_pn));
    CHECK(!mt_station_key_accept_pn(group,3,0,keys[1].receive_pn+1));
    CHECK(mt_station_key_accept_pn(group,2,0,keys[1].receive_pn+1));
    CHECK(!mt_station_key_accept_pn(group,2,0,keys[1].receive_pn+1));
    CHECK(mt_station_key_accept_pn(group,2,1,keys[1].receive_pn+1));
    CHECK(mt_radio_station_change_keys(s,keys,2,1)==MT_OK && key_commands==2);
    CHECK(group->receive_pn[0]==keys[1].receive_pn+1);
    keys[1].receive_pn+=5;
    CHECK(mt_radio_station_change_keys(s,&keys[1],1,1)==MT_OK && key_commands==2);
    CHECK(group->receive_pn[0]==keys[1].receive_pn && group->receive_pn[15]==keys[1].receive_pn);
    wrong.id=3;
    CHECK(mt_radio_station_change_keys(s,&wrong,1,1)==MT_INVALID && key_commands==2);
    CHECK(mt_radio_station_change_keys(s,&wrong,1,0)==MT_OK && key_commands==2 && group->installed);
    CHECK(mt_radio_station_change_keys(s,&keys[1],1,0)==MT_OK && key_commands==3 && !group->installed);
    CHECK(mt_radio_station_change_keys(s,&keys[1],1,0)==MT_OK && key_commands==3);
    CHECK(mt_radio_station_cancel(s)==MT_OK && key_commands==4 && security_commands==2 && leave_commands==2);
    CHECK(!memcmp(s->station_keys,empty,sizeof(empty)) && !s->station_cipher_configured && s->ready && s->channel.monitor);

    key_associated_fixture();
    fail_at=3;
    CHECK(mt_radio_station_change_keys(s,keys,2,1)==MT_FW_PROTOCOL && !s->station_bound && !s->ready);
    CHECK(!memcmp(s->station_keys,empty,sizeof(empty)) && !s->station_cipher_configured && !runtime.active);

    key_associated_fixture();
    CHECK(mt_radio_station_change_keys(s,keys,2,1)==MT_OK);
    CHECK(mt_radio_device_close(&radio,0)==MT_OK && !s->ready && !s->station_bound);
    CHECK(!memcmp(s->station_keys,empty,sizeof(empty)) && !s->station_cipher_configured);
}

static int key_dma_read(void *ctx,uint32_t offset,uint32_t *value) {
    CHECK(offset==0xd43fcu);
    *value=*(const uint32_t *)ctx;
    return MT_OK;
}

static void key_dma_barrier(void *ctx) {CHECK(ctx);}

static void key_dma_reclaim(void) {
    uint32_t consumed=0,slot;
    mt_desc descriptors[4];
    uint8_t storage[4][128];
    uint8_t empty[48+MT_STATION_KEY_REQUEST_BYTES]={0};
    mt_ring command;
    mt_pcie_mcu transport={0};
    transport.io.context=&consumed;
    transport.io.read=key_dma_read;
    transport.io.barrier=key_dma_barrier;
    transport.command=(mt_pcie_queue){&command,&storage[0][0],0x1000,128,0xd43f0,0,0,0};
    CHECK(mt_ring_init(&command,descriptors,4)==MT_OK);
    CHECK(mt_ring_submit(&command,0x1000,sizeof(empty),&slot)==MT_OK && slot==0);
    CHECK(mt_ring_submit(&command,0x1080,sizeof(empty),&slot)==MT_OK && slot==1);
    memset(storage,0x5b,sizeof(storage));
    transport.key_slots[0]=2;
    transport.key_slot_count=1;
    CHECK(mt_pcie_reclaim_keys(&transport)==MT_OK && transport.key_slot_count==1);
    CHECK(storage[1][40]==0x5b);
    consumed=2;
    CHECK(mt_pcie_reclaim_keys(&transport)==MT_OK && transport.key_slot_count==0);
    CHECK(storage[0][40]==0x5b && !memcmp(storage[1],empty,sizeof(empty)) && storage[1][124]==0x5b);
}

static uint8_t *protected_frame(uint64_t pn,uint32_t qos,uint8_t key_id,uint32_t group4) {
    static const uint8_t llc[]={0xaa,0xaa,3,0,0,0,0x88,0x8e};
    const uint32_t index=runtime.data_rx.tail;
    uint8_t *p=join_rx_pool+128u*index,*group1=p+32+16*group4,*frame=group1+16;
    const uint32_t header=24+2*qos,bytes=(uint32_t)(frame-p)+header+sizeof llc+sizeof test_eapol;
    memset(p,0,bytes);
    p[0]=(uint8_t)bytes;p[3]=2u<<3;
    p[4]=MT_STATION_PEER_WCID;p[6]=(uint8_t)(1|group4*8u|key_id<<5);p[7]=0x80;
    p[8]=MT_STATION_OMAC;p[10]=4;p[13]=149;p[14]=1;
    for (uint32_t i=0;i<6;++i) group1[i]=(uint8_t)(pn>>(8*i));
    frame[0]=qos ? 0x88 : 8;frame[1]=0x42;
    if (qos) frame[24]=3;
    memcpy(frame+4,nic,6);memcpy(frame+10,ap,6);memcpy(frame+16,ap,6);
    memcpy(frame+header,llc,sizeof(llc));
    memcpy(frame+header+sizeof(llc),test_eapol,sizeof(test_eapol));
    join_rx_desc[index].ctrl=MT_DMA_DONE|MT_DMA_LAST0|(bytes<<16);
    return p;
}

static void consume_protected(mt_radio_session *s) {
    uint32_t length;
    CHECK(mt_radio_receive_record(s,join_scratch,sizeof(join_scratch),join_rx,sizeof(join_rx),&length)==MT_PENDING);
    CHECK(length==0);
}

static void protected_eapol(void) {
    mt_radio_session *s=&radio.session;
    const mt_station_key_change pair={0x010203040506ULL,{1},MT_STATION_PAIRWISE,0};
    uint8_t ethernet[14+sizeof(test_eapol)]={0};
    uint32_t seen=0,consumed,token;
    uint8_t *dma;
    key_associated_fixture();
    mt_radio_station_set_eapol_receiver(s,observe_station_eapol,&seen);
    protected_frame(pair.receive_pn+1,0,0,0);
    consume_protected(s);
    CHECK(seen==0);
    CHECK(mt_radio_station_change_keys(s,&pair,1,1)==MT_OK);
    protected_frame(pair.receive_pn,0,0,0);
    consume_protected(s);
    dma=protected_frame(pair.receive_pn+1,0,0,0);
    dma[7]|=2; /* Hardware integrity error. */
    consume_protected(s);
    dma=protected_frame(pair.receive_pn+1,0,0,0);
    dma[7]=0; /* No completed security check. */
    consume_protected(s);
    dma=protected_frame(pair.receive_pn+1,0,0,0);
    dma[8]=0; /* Monitor BSS. */
    consume_protected(s);
    protected_frame(pair.receive_pn+1,0,1,0);
    consume_protected(s);
    dma=protected_frame(pair.receive_pn+1,0,0,0);
    dma[48+24+6]=8;dma[48+24+7]=0; /* Ordinary IPv4 stays closed. */
    consume_protected(s);
    CHECK(seen==0);
    protected_frame(pair.receive_pn+1,0,0,0);
    consume_protected(s);
    CHECK(seen==1);
    protected_frame(pair.receive_pn+1,0,0,0);
    consume_protected(s);
    CHECK(seen==1);
    protected_frame(pair.receive_pn+1,1,0,1);
    consume_protected(s);
    CHECK(seen==2 && s->station_keys[MT_STATION_PAIRWISE].receive_pn[3]==pair.receive_pn+1);
    memcpy(ethernet,ap,6);memcpy(ethernet+6,nic,6);ethernet[12]=0x88;ethernet[13]=0x8e;
    memcpy(ethernet+14,test_eapol,sizeof(test_eapol));
    CHECK(mt_radio_station_send_eapol(s,ethernet,sizeof(ethernet),MT_EAPOL_REQUIRE_CCMP)==MT_OK);
    CHECK(join_sent==1 && join_tx_pool[MT_TXWI_BYTES+1]==0x41 && (join_tx_pool[12]&2));
    CHECK(mt_radio_transmit(s,join_tx_pool+MT_TXWI_BYTES,32+sizeof(test_eapol),18,0,&token)==MT_INVALID);
    CHECK(mt_radio_service(s,16,&consumed)==MT_OK || !consumed);
    join_tx_release(s->station_token);
    CHECK(mt_radio_station_send_eapol(s,ethernet,sizeof(ethernet),MT_EAPOL_CLEAR_WHEN_UNKEYED)==MT_OK);
    CHECK(join_sent==2 && join_tx_pool[MT_TX_SLOT_BYTES+MT_TXWI_BYTES+1]==0x41 && (join_tx_pool[MT_TX_SLOT_BYTES+12]&2));
    (void)mt_radio_service(s,16,&consumed);
    join_tx_release(s->station_token);
    CHECK(mt_radio_station_send_eapol(s,ethernet,sizeof(ethernet),MT_EAPOL_CLEAR)==MT_OK);
    CHECK(join_sent==3 && join_tx_pool[2*MT_TX_SLOT_BYTES+MT_TXWI_BYTES+1]==1 && !(join_tx_pool[2*MT_TX_SLOT_BYTES+12]&2));
}

static const uint8_t station_router[6]={0x04,1,2,3,4,5};
static const uint8_t station_broadcast[6]={255,255,255,255,255,255};
static const uint8_t station_ip[]={0x45,0,0,20,0,0,0,0,64,17,0,0,192,0,2,1,192,0,2,2};

static uint8_t *station_data_frame(uint64_t pn,int group) {
    static const uint8_t llc[]={0xaa,0xaa,3,0,0,0,0x08,0x00};
    const uint32_t index=runtime.data_rx.tail,bytes=80+sizeof(station_ip);
    uint8_t *dma=protected_frame(pn,0,group ? 2 : 0,0);
    if (group) {
        dma[4]=MT_STATION_GROUP_WCID;
        dma[14]=2;
        memcpy(dma+48+4,station_broadcast,6);
    }
    memcpy(dma+48+16,station_router,6);
    memcpy(dma+48+24,llc,sizeof(llc));
    memcpy(dma+80,station_ip,sizeof(station_ip));
    dma[0]=(uint8_t)bytes;
    join_rx_desc[index].ctrl=MT_DMA_DONE|MT_DMA_LAST0|(bytes<<16);
    return dma;
}

typedef struct data_observation {
    unsigned frames;
    uint64_t generation;
} data_observation;

static void observe_station_port(void *context,uint64_t generation) {
    data_observation *seen=context;
    seen->generation=generation;
}

static void observe_station_data(void *context,const uint8_t *frame,uint32_t bytes) {
    data_observation *seen=context;
    CHECK(bytes==14+sizeof(station_ip) && !memcmp(frame+6,station_router,6));
    CHECK(frame[12]==8 && frame[13]==0 && !memcmp(frame+14,station_ip,sizeof(station_ip)));
    CHECK(seen->generation && !memcmp(frame,seen->frames==0 ? nic : station_broadcast,6));
    ++seen->frames;
}

static void station_disconnect(void) {
    const mt_station_key_change keys[2]={{0,{1},MT_STATION_PAIRWISE,0},{10,{2},MT_STATION_GROUP,2}};
    mt_radio_session *s=&radio.session;
    uint8_t monitor_frame[25]={0xd0};
    const uint8_t cleared[sizeof(s->station_keys)]={0};
    data_observation seen={0};
    uint32_t token;
    key_associated_fixture();
    mt_radio_station_set_data_receiver(s,observe_station_data,observe_station_port,&seen);
    CHECK(mt_radio_station_change_keys(s,keys,2,1)==MT_OK);
    CHECK(mt_radio_station_set_authorized(s,s->station_generation,1)==MT_OK);
    CHECK(mt_radio_station_disconnect(s,8)==MT_PENDING);
    CHECK(!seen.generation && !s->station_authorized && s->join.phase==MT_STATION_CLOSING);
    CHECK(s->station_bound && join_sent==1 && !leave_commands);
    const uint8_t *departure=join_tx_pool+MT_TXWI_BYTES;
    CHECK(departure[0]==0xa0 && departure[24]==8 && departure[25]==0);
    CHECK(!memcmp(departure+4,ap,6) && !memcmp(departure+10,nic,6) && !memcmp(departure+16,ap,6));
    CHECK(mt_radio_transmit(s,departure,26,18,0,&token)==MT_INVALID);
    CHECK(mt_radio_station_disconnect(s,8)==MT_PENDING && join_sent==1);
    (void)mt_radio_service(s,16,&token);
    join_tx_release(s->station_token);
    CHECK(mt_radio_station_disconnect(s,8)==MT_OK);
    CHECK(s->join.phase==MT_STATION_IDLE && !s->station_bound && leave_commands==2 && key_commands==4);
    CHECK(!memcmp(s->station_keys,cleared,sizeof(cleared)) && !s->station_cipher_configured);
    CHECK(s->channel.monitor && s->ready && runtime.active && tx.active);
    CHECK(mt_radio_station_disconnect(s,8)==MT_OK && join_sent==1 && leave_commands==2);
    CHECK(mt_radio_transmit(s,monitor_frame,sizeof(monitor_frame),18,0,&token)==MT_OK);

    key_associated_fixture();
    for (unsigned i=0;i<tx.tokens;++i)
        CHECK(mt_radio_transmit(s,monitor_frame,sizeof(monitor_frame),18,0,&token)==MT_OK);
    CHECK(mt_radio_station_disconnect(s,8)==MT_OK && !s->station_bound);
    CHECK(s->channel.monitor && s->ready && tx.active && tx.inflight==tx.tokens);
}

static void station_data(void) {
    const mt_station_key_change keys[2]={{0,{1},MT_STATION_PAIRWISE,0},{10,{2},MT_STATION_GROUP,2}};
    mt_radio_session *s=&radio.session;
    uint8_t ethernet[14+sizeof(station_ip)]={0};
    uint64_t generation;
    uint32_t consumed,token;
    data_observation seen={0};
    key_associated_fixture();
    memcpy(ethernet,station_broadcast,6);memcpy(ethernet+6,nic,6);ethernet[12]=8;
    memcpy(ethernet+14,station_ip,sizeof(station_ip));
    mt_radio_station_set_data_receiver(s,observe_station_data,observe_station_port,&seen);
    generation=s->station_generation;
    CHECK(mt_radio_station_set_authorized(s,generation,1)==MT_INVALID);
    CHECK(mt_radio_station_change_keys(s,keys,2,1)==MT_OK && !s->station_authorized);
    CHECK(mt_radio_station_set_authorized(s,generation,1)==MT_INVALID && !port_commands);
    CHECK(mt_radio_station_send_data(s,ethernet,sizeof(ethernet))==MT_INVALID && !join_sent);
    station_data_frame(1,0);
    consume_protected(s);
    CHECK(!seen.frames && !seen.generation);

    generation=s->station_generation;
    station_data_frame(2,0); /* Queued before the host granted authorization. */
    CHECK(mt_radio_station_set_authorized(s,generation,1)==MT_OK && s->station_authorized && port_commands==1);
    CHECK(mt_radio_station_set_authorized(s,generation,1)==MT_OK && port_commands==1 && seen.generation==generation);
    consume_protected(s);
    CHECK(!seen.frames);
    station_data_frame(3,0)[8]=0; /* BSS 0 is the monitor. */
    consume_protected(s);
    station_data_frame(3,0)[7]|=2; /* RX hardware failed integrity validation. */
    consume_protected(s);
    station_data_frame(3,0)[48+15]^=1; /* Not the associated AP. */
    consume_protected(s);
    station_data_frame(3,0)[48+4]^=2; /* Not the station. */
    consume_protected(s);
    CHECK(!seen.frames);
    station_data_frame(3,0);
    consume_protected(s);
    station_data_frame(3,0); /* Same key and non-QoS replay counter. */
    consume_protected(s);
    CHECK(seen.frames==1);
    station_data_frame(10,1); /* Windows' initial group replay floor. */
    consume_protected(s);
    station_data_frame(11,1)[4]=MT_STATION_PEER_WCID;
    consume_protected(s);
    station_data_frame(11,1)[6]&=0x9f; /* Missing group key ID. */
    consume_protected(s);
    CHECK(seen.frames==1);
    s->channel.monitor=0;
    station_data_frame(11,1);
    CHECK(mt_radio_station_poll(s,join_scratch,sizeof(join_scratch),join_rx,sizeof(join_rx))==MT_PENDING);
    CHECK(seen.frames==2);
    s->channel.monitor=1;
    CHECK(mt_radio_station_send_data(s,ethernet,sizeof(ethernet))==MT_OK);
    const uint8_t *mpdu=join_tx_pool+MT_TXWI_BYTES;
    CHECK(join_sent==1 && join_tx_pool[3]==10 && join_tx_pool[4]==MT_STATION_PEER_WCID && (join_tx_pool[12]&2));
    CHECK(mpdu[1]==0x41 && !memcmp(mpdu+4,ap,6) && !memcmp(mpdu+10,nic,6) &&
        !memcmp(mpdu+16,station_broadcast,6) && !memcmp(mpdu+32,station_ip,sizeof(station_ip)));
    CHECK(mt_radio_transmit(s,mpdu,sizeof(ethernet)+18,18,0,&token)==MT_INVALID);
    CHECK(mt_radio_station_cancel(s)==MT_PENDING && !s->station_authorized && !seen.generation && port_commands==1);
    CHECK(mt_radio_station_send_data(s,ethernet,sizeof(ethernet))==MT_INVALID);
    CHECK(mt_radio_station_set_authorized(s,generation,1)==MT_INVALID);
    (void)mt_radio_service(s,16,&consumed);
    join_tx_release(s->station_token);
    CHECK(mt_radio_station_cancel(s)==MT_OK && !s->station_bound);
    CHECK(s->channel.monitor && s->ready);

    key_associated_fixture();
    CHECK(mt_radio_station_change_keys(s,keys,2,1)==MT_OK);
    generation=s->station_generation;
    CHECK(mt_radio_station_set_authorized(s,generation,1)==MT_OK);
    CHECK(mt_radio_station_change_keys(s,keys,2,1)==MT_OK && s->station_authorized && port_commands==1);
    CHECK(mt_radio_station_change_keys(s,&keys[1],1,0)==MT_OK && !s->station_authorized && port_commands==2);
    CHECK(mt_radio_station_set_authorized(s,generation,1)==MT_INVALID);
    CHECK(mt_radio_station_set_authorized(s,s->station_generation,1)==MT_INVALID);
    CHECK(mt_radio_station_change_keys(s,&keys[1],1,1)==MT_OK && !s->station_authorized);
    CHECK(mt_radio_station_set_authorized(s,s->station_generation,1)==MT_OK && port_commands==3);
    CHECK(mt_radio_station_set_authorized(s,s->station_generation,0)==MT_OK && !s->station_authorized && port_commands==4);

    key_associated_fixture();
    CHECK(mt_radio_station_change_keys(s,keys,2,1)==MT_OK);
    generation=s->station_generation;
    fail_at=calls+1;
    CHECK(mt_radio_station_set_authorized(s,generation,1)==MT_FW_PROTOCOL && !s->station_authorized && !s->ready);
}

static int managed_monitor_mcu(void *ctx,uint32_t cmd,const uint8_t *p,uint32_t len,int wait,uint32_t *status) {
    CHECK(ctx==&radio && wait && status);
    CHECK(radio.session.station_bound && radio.session.station_keys[MT_STATION_PAIRWISE].installed);
    switch (cmd) {
    case MT_MCU_UNI|1u:
        CHECK(len==16 && p[0]==0 && (p[10]&3u)==2);
        break;
    case MT_MCU_UNI|8u:
        CHECK(len==72 && p[4]==12);
        break;
    case MT_MCU_UNI|0x24u:
        CHECK((len==12 && p[4]==0) || (len==20 && p[4]==1 && p[12]==149 && p[14]==149));
        break;
    default:
        CHECK(0);
    }
    ++calls;
    *status=0;
    return MT_OK;
}

static int managed_monitor_read(void *ctx,uint32_t offset,uint32_t *value) {
    if (offset==0x21400u || offset==0x21404u || offset==0xe800u) {
        CHECK(ctx==&radio);
        *value=0;
        return MT_OK;
    }
    return join_read(ctx,offset,value);
}

static void managed_awdl_abi(void) {
    static const uint8_t bssid[]={0,0x25,0,0xff,0x94,0x73};
    static const uint8_t action[]={0x7f,0,0x17,0xf2,8};
    static const uint8_t resume[]={1,0,0,0,1,0,0,0};
    static uint8_t poll[MT_RADIO_POLL_BYTES];
    const mt_station_key_change key={42,{1},MT_STATION_PAIRWISE,0};
    mt_radio_session *s=&radio.session;
    uint8_t tx_request[16+29]={1,0,0,0,18,0,0,0,1,0,0,0,29,0,0,0};
    uint8_t *frame=tx_request+16;
    uint32_t written;
    key_associated_fixture();
    CHECK(mt_radio_station_change_keys(s,&key,1,1)==MT_OK);
    runtime.firmware.send=managed_monitor_mcu;
    runtime.hardware.read=managed_monitor_read;
    radio.managed_station=1;
    radio.scratch=join_scratch;
    radio.scratch_capacity=sizeof(join_scratch);
    s->channel.monitor=0;
    s->awdl_pending_address=1;
    request(MT_RADIO_ATTACH,NULL,0,MT_OK);
    CHECK(!word(20) && word(44)==149 && s->station_bound);
    CHECK(mt_radio_request(&radio,MT_RADIO_STOP,NULL,0,reply,sizeof(reply),&written)==MT_INVALID);
    CHECK(mt_radio_request(&radio,MT_RADIO_START_STATION,NULL,0,reply,sizeof(reply),&written)==MT_INVALID);
    CHECK(mt_radio_request(&radio,MT_RADIO_ADDRESS,v1,sizeof(v1),reply,sizeof(reply),&written)==MT_INVALID);
    request(MT_RADIO_ADDRESS,v2,sizeof(v2),MT_OK);
    request(MT_RADIO_AWDL,resume,sizeof(resume),MT_OK);
    CHECK(word(20) && s->station_bound);
    frame[0]=0xd0;
    memset(frame+4,0xff,6);
    memcpy(frame+10,v2+4,6);
    memcpy(frame+16,bssid,sizeof(bssid));
    memcpy(frame+24,action,sizeof(action));
    frame[25]=1;
    CHECK(mt_radio_request(&radio,MT_RADIO_TX,tx_request,sizeof(tx_request),reply,sizeof(reply),&written)==MT_INVALID);
    frame[25]=0;
    frame[10]^=2;
    CHECK(mt_radio_request(&radio,MT_RADIO_TX,tx_request,sizeof(tx_request),reply,sizeof(reply),&written)==MT_INVALID);
    frame[10]^=2;
    request(MT_RADIO_TX,tx_request,sizeof(tx_request),MT_OK);
    CHECK(join_sent==1);
    const uint32_t token=word(88);
    uint8_t *dma=join_rx_pool+128u*runtime.data_rx.tail;
    const uint32_t packet_size=32+29;
    memset(dma,0,packet_size);
    dma[0]=(uint8_t)packet_size;dma[3]=2u<<3;dma[13]=149;
    memcpy(dma+32,frame,29);
    dma[32+10]^=4; /* A nearby AirDrop peer. */
    join_rx_desc[runtime.data_rx.tail].ctrl=MT_DMA_DONE|MT_DMA_LAST0|(packet_size<<16);
    CHECK(mt_radio_request(&radio,MT_RADIO_POLL,NULL,0,poll,sizeof(poll),&written)==MT_OK && written>MT_RADIO_REPLY_BYTES);
    dma=join_rx_pool+128u*runtime.data_rx.tail;
    memset(dma,0,packet_size);
    dma[0]=(uint8_t)packet_size;dma[3]=2u<<3;dma[13]=149;
    memcpy(dma+32,frame,29);
    dma[32+16]^=4; /* An unrelated BSS. */
    join_rx_desc[runtime.data_rx.tail].ctrl=MT_DMA_DONE|MT_DMA_LAST0|(packet_size<<16);
    CHECK(mt_radio_request(&radio,MT_RADIO_POLL,NULL,0,poll,sizeof(poll),&written)==MT_OK && written==MT_RADIO_REPLY_BYTES);
    CHECK(poll[8]==0xff);
    request(MT_RADIO_DETACH,NULL,0,MT_PENDING);
    CHECK(s->channel.monitor && s->station_bound);
    join_tx_release(token);
    request(MT_RADIO_DETACH,NULL,0,MT_OK);
    CHECK(!s->channel.monitor && !word(28) && s->awdl_pending_address && s->ready && runtime.active && tx.active);
    CHECK(s->station_bound && s->station_keys[MT_STATION_PAIRWISE].receive_pn[0]==42);
    request(MT_RADIO_ATTACH,NULL,0,MT_OK);
    request(MT_RADIO_ADDRESS,v2,sizeof(v2),MT_OK);
    request(MT_RADIO_AWDL,resume,sizeof(resume),MT_OK);
    CHECK(word(20) && s->station_bound && !memcmp(s->join.bssid,ap,6));

    /* OWL puts an Apple SNAP header and an AWDL header before IPv6. */
    static const uint8_t awdl_ipv6[]={
        0xaa,0xaa,3,0,0x17,0xf2,8,0, 3,4,0x31,0,0,0,0x86,0xdd,
        0x60,0,0,0,0,0,0x3b,64
    };
    const uint32_t data_size=26+16+40;
    uint8_t data_request[16+26+16+40]={1,0,0,0,18,0,0,0,1,0,0,0,26+16+40,0,0,0};
    uint8_t *data_frame=data_request+16;
    data_frame[0]=0x88;
    memset(data_frame+4,0xff,6);
    memcpy(data_frame+10,v2+4,6);
    memcpy(data_frame+16,bssid,sizeof(bssid));
    memcpy(data_frame+26,awdl_ipv6,sizeof(awdl_ipv6));
    data_frame[26+14]=8;data_frame[26+15]=0; /* IPv4 remains outside the bridge. */
    CHECK(mt_radio_request(&radio,MT_RADIO_TX,data_request,sizeof(data_request),reply,sizeof(reply),&written)==MT_INVALID);
    data_frame[26+14]=0x86;data_frame[26+15]=0xdd;
    --data_request[12];
    CHECK(mt_radio_request(&radio,MT_RADIO_TX,data_request,sizeof(data_request)-1,reply,sizeof(reply),&written)==MT_INVALID);
    ++data_request[12];
    CHECK(mt_radio_request(&radio,MT_RADIO_TX,data_request,sizeof(data_request),reply,sizeof(reply),&written)==MT_OK);
    CHECK(written==MT_RADIO_REPLY_BYTES && word(8)==MT_OK);
    CHECK(mt_raw_tx_dma(&tx,tx.ring.head)==MT_OK);
    join_tx_release(word(88));

    dma=join_rx_pool+128u*runtime.data_rx.tail;
    memset(dma,0,32+data_size);
    dma[0]=(uint8_t)(32+data_size);dma[3]=2u<<3;dma[13]=149;
    memcpy(dma+32,data_frame,data_size);
    dma[32+10]^=4;
    join_rx_desc[runtime.data_rx.tail].ctrl=MT_DMA_DONE|MT_DMA_LAST0|((32+data_size)<<16);
    CHECK(mt_radio_request(&radio,MT_RADIO_POLL,NULL,0,poll,sizeof(poll),&written)==MT_OK && written>MT_RADIO_REPLY_BYTES);
}

typedef struct rearm_allocations {
    uint64_t next_address;
    unsigned allocated,released;
} rearm_allocations;

static int32_t rearm_allocate(void *context,uint32_t bytes,mt_data_block *block) {
    rearm_allocations *allocator=context;
    block->handle=calloc(1,bytes);
    CHECK(block->handle);
    block->virtual_address=block->handle;
    block->address=allocator->next_address;
    allocator->next_address+=((uint64_t)bytes+4095u)&~4095ULL;
    ++allocator->allocated;
    return MT_OK;
}

static void rearm_release(void *context,void *handle) {
    rearm_allocations *allocator=context;
    CHECK(handle);
    free(handle);
    ++allocator->released;
}

static int rearm_read(void *context,uint32_t offset,uint32_t *value) {
    (void)context;(void)offset;(void)value;
    CHECK(0); /* Rebinding is software-only after the old DMA fence. */
    return MT_INVALID;
}

static int rearm_write(void *context,uint32_t offset,uint32_t value) {
    (void)context;(void)offset;(void)value;
    CHECK(0);
    return MT_INVALID;
}

static uint64_t rearm_clock(void *context) {
    (void)context;
    CHECK(0);
    return 0;
}

static void rearm_pause(void *context) {
    (void)context;
    CHECK(0);
}

static void managed_power_rearm(void) {
    static mt_mcu_memory mcu;
    static mt_data_memory data;
    static mt_desc descriptors[MT_DESCRIPTOR_BYTES/sizeof(mt_desc)];
    static uint32_t states[MT_DATA_TX_TOKENS],slots[MT_DATA_TX_ENTRIES];
    const mt_pcie_io io={.context=&radio,.read=rearm_read,.write=rearm_write,.barrier=join_barrier,
        .milliseconds=rearm_clock,.pause=rearm_pause};
    rearm_allocations storage={0x10000u,0,0};
    const mt_data_allocator allocator={&storage,rearm_allocate,rearm_release};
    mt_data_allocation result={0};
    mt_radio_session *s=&radio.session;
    const uint8_t zero_key[48+MT_STATION_KEY_REQUEST_BYTES]={0};
    memset(&radio,0,sizeof(radio));
    memset(&runtime,0,sizeof(runtime));
    memset(&chip,0,sizeof(chip));
    memset(&tx,0,sizeof(tx));
    CHECK(mt_mcu_memory_prepare(&mcu,&result,&allocator,&runtime,&io,descriptors,0x1000,MT_DESCRIPTOR_BYTES)==MT_OK);
    CHECK(mt_data_memory_prepare(&data,&result,&allocator,&runtime,&tx,states,slots)==MT_OK);
    CHECK(mt_raw_tx_activate(&tx)==MT_OK);
    radio.runtime=s->runtime=chip.runtime=&runtime;
    radio.chip=s->chip=&chip;
    radio.managed_station=radio.start_attempted=1;
    runtime.active=runtime.used=runtime.sealed=s->attempted=s->ready=chip.attempted=chip.published=1;
    s->stage=12;
    s->station_generation=11;
    s->station_keys[MT_STATION_PAIRWISE].key[0]=5;
    s->station_tx_pending=s->station_bound=s->station_context=1;
    uint8_t *staged_key=mcu.banks[0].virtual_address;
    memset(staged_key,0x5b,sizeof(zero_key));
    runtime.mcu.key_slots[0]=1;runtime.mcu.key_slot_count=1;
    states[0]=1;slots[0]=0;tx.inflight=1;
    CHECK(mt_radio_station_rearm(&radio,&data)==MT_INVALID);
    mt_runtime_disarm(&runtime);
    s->stopped=1;s->ready=0;
    CHECK(mt_radio_station_rearm(&radio,&data)==MT_INVALID && staged_key[0]==0x5b && states[0]==1);
    chip.quiescent=1;
    chip.stop_error=MT_FW_TIMEOUT;
    CHECK(mt_radio_station_rearm(&radio,&data)==MT_INVALID && states[0]==1);
    chip.stop_error=0;
    radio.managed_station=0;
    CHECK(mt_radio_station_rearm(&radio,&data)==MT_INVALID && s->station_generation==11);
    radio.managed_station=1;
    CHECK(mt_radio_station_rearm(&radio,&data)==MT_OK);
    CHECK(runtime.prepared && runtime.data_prepared && tx.prepared && runtime.data_tx==&tx);
    CHECK(runtime.command.descriptors==descriptors && runtime.data_rx.banks==data.banks &&
        runtime.mcu_banks==mcu.banks && tx.pool==data.blocks[MT_DATA_TX_POOL_BLOCK].virtual_address);
    CHECK(!runtime.active && !runtime.used && !runtime.sealed && !tx.active && !tx.inflight);
    CHECK(!chip.attempted && !s->attempted && !s->ready && !s->channel.monitor && s->station_generation==12);
    CHECK(!s->station_bound && !s->station_authorized && !s->station_tx_pending && !s->station_keys[0].key[0]);
    CHECK(!memcmp(staged_key,zero_key,sizeof(zero_key)) && !runtime.mcu.key_slot_count);
    CHECK(!states[0] && slots[0]==0xffffffffu && !runtime.command.queued && !runtime.data_rx.tail);
    CHECK(storage.allocated==MT_MCU_BANK_COUNT+MT_DATA_BLOCKS && !storage.released);
    request(MT_RADIO_ATTACH,NULL,0,MT_INVALID);
    CHECK(mt_radio_station_rearm(&radio,&data)==MT_INVALID);
    mt_data_memory_release(&data,&allocator);
    mt_mcu_memory_release(&mcu,&allocator);
    CHECK(storage.allocated==storage.released);
}

static int radio_switch_mcu(void *ctx,uint32_t cmd,const uint8_t *payload,uint32_t size,int wait,uint32_t *status) {
    const uint8_t expected[12]={0,0,0,0,0,0,8,0,1,0,0,0};
    CHECK(ctx==&radio && cmd==(MT_MCU_UNI|8u) && size==sizeof(expected) && wait);
    CHECK(!memcmp(payload,expected,8) && payload[8]==(calls==0 && !fail_at) &&
        !memcmp(payload+9,expected+9,3) && runtime.active && radio.session.ready);
    *status=++calls==fail_at;
    return MT_OK;
}

static void managed_radio_switch(void) {
    mt_radio_session *s=&radio.session;
    reset();
    runtime.firmware.send=radio_switch_mcu;
    CHECK(mt_radio_station_rf(s,1)==MT_INVALID && !calls);
    s->station_context=radio.managed_station=1;
    CHECK(mt_radio_station_rf(s,2)==MT_INVALID && !calls);
    CHECK(mt_radio_station_rf(s,1)==MT_OK && calls==1 && s->ready);
    s->station_bound=s->station_authorized=s->station_keys[0].installed=1;
    CHECK(mt_radio_station_power_off(s)==MT_OK && calls==2 && s->stopped);
    CHECK(!s->ready && !s->station_bound && !s->station_authorized && !s->channel.monitor);
    CHECK(!s->station_keys[0].installed && !runtime.active && !tx.active);
    request(MT_RADIO_ATTACH,NULL,0,MT_INVALID);

    reset();
    s->station_context=radio.managed_station=1;
    runtime.firmware.send=radio_switch_mcu;
    fail_at=1;
    CHECK(mt_radio_station_power_off(s)==MT_FW_PROTOCOL && calls==1);
    CHECK(s->stopped && !s->ready && !runtime.active && !tx.active);
    request(MT_RADIO_ATTACH,NULL,0,MT_INVALID);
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
    station_association();
    rejected_station_association();
    station_keys();
    key_dma_reclaim();
    protected_eapol();
    station_disconnect();
    station_data();
    managed_awdl_abi();
    managed_power_rearm();
    managed_radio_switch();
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
