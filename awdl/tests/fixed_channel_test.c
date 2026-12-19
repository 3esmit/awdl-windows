/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise the real option parser, stopping before opening a pipe or adapter. */
#include <string.h>
#define main daemon_main
#define awdl_init capture_channel
#include "../win/main.c"
#undef awdl_init
#undef main

static struct awdl_chan selected;
static int failures;

int capture_channel(struct daemon_state *s, const char *wlan, const char *host,
                    struct awdl_chan chan, const char *dump) {
    (void)s; (void)wlan; (void)host; (void)dump;
    selected = chan;
    return -1;
}

static void expect(int ok, const char *why) {
    if (!ok) {
        printf("FAIL channel %d: %s\n", selected.opclass.chan_num, why);
        ++failures;
    }
}

static void check_frame(struct awdl_state *s, enum awdl_action_type type, int social) {
    struct ieee80211_state wifi = {0};
    uint8_t frame[2048] = {0};
    /* A peer's schedule must not replace the local fixed advertisement. */
    s->channel.sequence[0] = CHAN_NULL;
    int len = winawdl_init_full_action_frame(frame, s, &wifi, type);
    len = frame_fixup_sent(frame, len, sizeof(frame));
    int end = 0, pos = awdl_action_tlvs(frame, len, &end);
    int sync = 0, sequence = 0, data = 0;
    while (pos >= 0 && pos + 3 <= end) {
        int next = pos + 3 + frame[pos+1] + 256 * frame[pos+2];
        if (next > end) break;
        int seq = -1;
        if (frame[pos] == AWDL_SYNCHRONIZATON_PARAMETERS_TLV) {
            const struct awdl_sync_params_tlv *tlv = (const void *)(frame + pos);
            seq = pos + sizeof(*tlv);
            if (seq > next) break;
            expect(tlv->master_channel == selected.opclass.chan_num &&
                   tlv->next_aw_channel == selected.opclass.chan_num, "sync channels");
            ++sync;
        } else if (frame[pos] == AWDL_CHAN_SEQ_TLV) {
            seq = pos + 3;
            ++sequence;
        } else if (frame[pos] == AWDL_DATA_PATH_STATE_TLV) {
            const struct awdl_data_path_state_tlv *tlv = (const void *)(frame + pos);
            if (next - pos < (int)sizeof(*tlv)) break;
            expect(tlv->social_channels == social, "social channel bit");
            ++data;
        }
        if (seq >= 0) {
            if (seq + 6 + 2 * AWDL_CHANSEQ_LENGTH > next) break;
            expect(frame[seq] == AWDL_CHANSEQ_LENGTH - 1 && frame[seq+1] == AWDL_CHAN_ENC_OPCLASS,
                   "16 operating-class slots");
            for (int i = 0; i < AWDL_CHANSEQ_LENGTH; ++i)
                expect(!memcmp(frame + seq + 6 + 2*i, selected.val, 2), "fixed slot channel and class");
        }
        pos = next;
    }
    expect(pos == end && sync == 1 && sequence == 1 && data == 1, "complete action frame");
}

static void trial(char *channel, int number, int opclass, int social) {
    char *args[] = {"awdld", "-c", channel, "-r", "-t", "54", "-F", NULL};
    optind = 0;
    selected = CHAN_NULL;
    winawdl_trial_fixed_channel(0);
    daemon_main(7, args);
    expect(!observe_target && selected.opclass.chan_num == number && selected.opclass.opclass == opclass,
           "flag requires no peer and preserves the selected channel");
    const struct ether_addr self = {{2,1,2,3,4,5}};
    struct awdl_state s = {0};
    awdl_init_state(&s, "test", &self, selected, clock_time_us());
    s.channel.current = selected;
    frame_fixup_announce(1, 1, 20);
    check_frame(&s, AWDL_ACTION_PSF, social);
    check_frame(&s, AWDL_ACTION_MIF, social);
    awdl_peers_free(s.peers.peers);
}

int main(void) {
    log_set_quiet(1);
    char *plain[] = {"awdld", NULL};
    daemon_main(1, plain);
    expect(!observe_target && selected.opclass.chan_num == 44, "default channel and no target");
    trial("6", 6, 0x51, 1);
    trial("44", 44, 0x80, 2);
    trial("149", 149, 0x80, 4);
    char *peer[] = {"awdld", "-P", "02:01:02:03:04:05", NULL};
    optind = 0;
    daemon_main(3, peer);
    expect(observe_target && selected.opclass.chan_num == 44, "peer observation still works");
    printf("Fixed-channel CLI and PSF/MIF advertisements: %d failures\n", failures);
    return failures ? 1 : 0;
}
