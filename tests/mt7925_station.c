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
    CHECK(calls <= 4);
    CHECK(cmd == (MT_MCU_UNI | (calls == 3 ? 2u : 1u)));
    CHECK(len == (calls == 3 ? sizeof bss : sizeof monitor));
    CHECK(memcmp(p, calls == 3 ? bss : calls == 2 ? station : monitor, len) == 0);
    if (calls == fail_at && failure == MT_FW_TIMEOUT) return MT_FW_TIMEOUT;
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
    s->nic.bands = 1;
    s->domain.count = 1;
    s->domain.rules[0] = (mt_reg_rule){2402, 2482, 40, 0, 0};
    CHECK(mt_channel_prepare(&s->channel, &runtime, &s->domain, 1, 0, country, 0) == MT_OK);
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
    CHECK(calls == 3 && word(20) == 1 && !memcmp(reply+68, nic, sizeof nic));
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_OK);
    CHECK(calls == 4);
    request(MT_RADIO_ADDRESS, v1, sizeof v1, MT_INVALID);
    request(MT_RADIO_CHANNEL, channel, sizeof channel, MT_OK);
    channel[4] = channel[8] = 11;
    request(MT_RADIO_CHANNEL, channel, sizeof channel, MT_INVALID);
    CHECK(calls == 4 && word(44) == 6 && word(20) == 1);
    request(MT_RADIO_STOP, NULL, 0, MT_OK);
    CHECK(!radio.session.station_context);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(calls == 4 && word(20) == 0 && word(28) == 1);

    reset();
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_OK);
    CHECK(mt_radio_device_close(&radio, 0) == MT_OK); /* Surprise removal */
    CHECK(!radio.session.station_context && !radio.session.ready && !runtime.active);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(calls == 3);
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

static void failed_command(unsigned index, int error) {
    reset();
    fail_at = index;
    failure = error;
    if (index == 4) request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_OK);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, error);
    CHECK(calls == index && word(12) == (uint32_t)error);
    CHECK(!radio.session.station_context);
    CHECK(word(20) == 0 && word(28) == 1 && !runtime.active && !tx.active);
    request(MT_RADIO_STATUS, NULL, 0, MT_OK);
    CHECK(word(12) == (uint32_t)error && word(20) == 0 && word(28) == 1);
    request(MT_RADIO_ADDRESS, v2, sizeof v2, MT_INVALID);
    CHECK(calls == index);
}

int main(void) {
    protocol();
    rejected();
    for (unsigned i = 1; i <= 4; ++i) {
        failed_command(i, MT_FW_PROTOCOL);
        failed_command(i, MT_FW_TIMEOUT);
    }
    return 0;
}
