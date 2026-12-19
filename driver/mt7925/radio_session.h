/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef MT7925_RADIO_SESSION_H
#define MT7925_RADIO_SESSION_H
#include "chip_control.h"
#include "channel_control.h"
#include "clc_power.h"
#include "platform_acpi.h"
#include "station_join.h"
#include "station_keys.h"

typedef struct mt_radio_config {
    uint8_t alpha2[2], reserved[2];
    uint32_t environment, primary, center, width, fcs;
    int32_t cap_half_dbm;
} mt_radio_config;
MT_API int mt_radio_config_valid(const mt_radio_config *);
/* Fixed read-only BAR snapshot: phase0=not attempted, phase1=after the initial
 * monitor/filter commands, phase2=after the last successful OMAC update.
 * valid_mask bits0..2 correspond to RFCR0(0x21400), RFCR1(0x21404),
 * MDP_DCR0(0xe800). Invalid values are zero; first_error is the first failed
 * read, including an all-ones result. Observation errors never change RF state.
 */
typedef struct mt_radio_rx_snapshot {
    uint32_t phase, valid_mask;
    int32_t first_error;
    uint32_t values[3];
} mt_radio_rx_snapshot;
typedef void (*mt_radio_survey_observer)(void *,const uint8_t *,uint32_t);
typedef void (*mt_radio_frame_receiver)(void *,const uint8_t *,uint32_t);
typedef void (*mt_radio_port_observer)(void *,uint64_t);
typedef struct mt_radio_session {
    mt_mcu_runtime *runtime;
    mt_chip *chip;
    mt_channel_control channel;
    mt_regdomain domain;
    mt_nic_caps nic;
    mt_hw_type hardware;
    mt_clc_result clc;
    mt_tx_policy power;
    mt_tx_init_result tx;
    mt_fw_result firmware;
    uint32_t attempted, ready, stopped, stage, fcs;
    uint32_t station_context; /* Secondary DEV/BSS acknowledged. */
    uint32_t awdl_pending_address; /* Station first boot leaves the monitor without a client identity. */
    uint8_t awdl_address[6];
    int32_t error, stop_error;
    mt_radio_rx_snapshot rx_snapshot[2];
    mt_txpower_result txpower;
    mt_radio_survey_observer survey_observer;
    void *survey_context;
    uint32_t survey_skip;
    mt_station_join join;
    mt_station_key station_keys[MT_STATION_KEY_ROLES];
    uint64_t station_generation;
    uint32_t station_cipher_configured,station_authorized;
    mt_radio_frame_receiver eapol_receiver;
    void *eapol_context;
    mt_radio_frame_receiver data_receiver;
    mt_radio_port_observer data_port_observer;
    void *data_context;
    uint32_t station_bound, station_sequence, station_tx_pending, station_token, station_rx_skip;
} mt_radio_session;
/* Caller-owned zeroed, stable, nonpaged session. Serialized at passive level
 * with ALL runtime/chip/MCU access. Chip is the platform's lifecycle object,
 * not a private copy, so D0Exit/removal observes these published allocations.
 * Runtime has MCU, data RX and TX prepared but not started. Immutable trusted
 * bundle/config/platform and disjoint scratch >= MT_CLC_SCRATCH for this call.
 * One attempt per generation. Success leaves firmware/DMA running; every
 * post-start failure revokes I/O and attempts stop, retaining both errors.
 * No allocations are freed here, including after failed stop.
 */
MT_API int mt_radio_start(mt_radio_session *,mt_chip *,mt_mcu_runtime *,
    const uint8_t *,uint32_t,const mt_radio_config *,const mt_platform *,
    uint8_t *,uint32_t);
/* Same one-generation boot, with a fixed 20 MHz unassociated station and
 * the AWDL monitor off. Association and a networking client are separate. */
MT_API int mt_radio_start_station(mt_radio_session *,mt_chip *,mt_mcu_runtime *,
    const uint8_t *,uint32_t,const mt_radio_config *,const mt_platform *,
    uint8_t *,uint32_t);
/* Stop is idempotent; failure is terminal until platform power removal. */
MT_API int mt_radio_stop(mt_radio_session *);
/* Service idle MCU events/TX completion without waiting for a command reply.
 * Bounded budget 1..64. Caller repeats/polls; no background thread is implied.
 * Does not consume data RX (and therefore never drops a pending AWDL frame).
 */
MT_API int mt_radio_service(mt_radio_session *,uint32_t budget,uint32_t *consumed);
/* A switch with outstanding TX returns PENDING, keeps old channel, sends no
 * channel command. Caller drains BOTH queues then retries. Invalid geometry
 * leaves the previous session usable; partial command failure stops it.
 */
MT_API int mt_radio_channel(mt_radio_session *,uint32_t,uint32_t,uint32_t);
/* Pause or resume the AWDL monitor while keeping the station's firmware
 * context and DMA generation alive. Resume uses the existing station
 * channel. Caller drains transmit completions and retries on MT_PENDING.
 * A failed firmware transition goes through the normal hard-stop path. */
MT_API int mt_radio_set_awdl_enabled(mt_radio_session *,uint32_t enabled);
/* Release only the AWDL client identity and monitor context. */
int mt_radio_detach_awdl(mt_radio_session *);
/* Update OMAC0 through the fixed DEV_INFO_ACTIVE command. Wait for in-flight
 * TX to drain before changing source identity; no BSS/channel recreation.
 * Success is firmware command acknowledgement, not observed receiver ACK.
 * NIC capability MAC remains unchanged. Partial/failed update stops session.
 */
MT_API int mt_radio_set_address(mt_radio_session *,const uint8_t mac[6]);
/* Reserve the permanent NIC address for an unassociated station on the same
 * channel. Only the AWDL address is caller-selected. There is no live switch
 * back to monitor-only operation before chip stop/reset. */
MT_API int mt_radio_set_address_with_station(mt_radio_session *,const uint8_t mac[6]);
/* Full-sized buffers required before consuming any frame. Invalid on-air
 * packets may return INVALID without poisoning a healthy DMA transport.
 */
MT_API int mt_radio_receive_record(mt_radio_session *,uint8_t *,uint32_t,
    uint8_t *,uint32_t,uint32_t *);
/* While surveying, the usual monitor receive path feeds the observer too.
 * The station polls the same ring only when the monitor is off. */
MT_API int mt_radio_survey_begin(mt_radio_session *,mt_radio_survey_observer,void *);
MT_API int mt_radio_survey_end(mt_radio_session *);
/* Internal 5 GHz WPA2-PSK/CCMP connect path. The caller selects the BSS and
 * owns retries, deadlines and cancellation. STEP succeeds only when the
 * AP accepted association and firmware acknowledged the BSS/peer update.
 * The controlled port is still closed at that point. */
MT_API int mt_radio_station_begin(mt_radio_session *,const uint8_t bssid[6],const uint8_t *ssid,
    uint32_t ssid_bytes,const uint8_t *beacon,uint32_t beacon_bytes);
MT_API int mt_radio_station_step(mt_radio_session *);
MT_API int mt_radio_station_poll(mt_radio_session *,uint8_t *,uint32_t,uint8_t *,uint32_t);
MT_API int mt_radio_station_cancel(mt_radio_session *);
/* A local Wi-Fi disconnect only. The frame uses the current station and AP
 * from the live association, and is never exposed through the radio bridge. */
int mt_radio_station_disconnect(mt_radio_session *,uint16_t reason);
/* Managed, fixed-band station only. The platform owns the stop/restart fence. */
int mt_radio_station_rf(mt_radio_session *,uint32_t enable);
int mt_radio_station_power_off(mt_radio_session *);
/* A validated, whole Windows request for the associated BSS. A changed key
 * invalidates the previous controlled-port authorization. */
MT_API int mt_radio_station_change_keys(mt_radio_session *,const mt_station_key_change *,uint32_t count,int install);
/* Serialized kernel-only admission. The caller must have Windows port
 * authorization for this exact generation. Association and keys alone
 * do not provide it. Never expose this operation to the AWDL helper. */
int mt_radio_station_set_authorized(mt_radio_session *,uint64_t generation,int authorized);
/* The observer discards queued data from earlier generations. Zero closes the port. */
void mt_radio_station_set_data_receiver(mt_radio_session *,mt_radio_frame_receiver,mt_radio_port_observer,void *);
void mt_radio_station_clear_data(mt_radio_session *);
int mt_radio_station_send_data(mt_radio_session *,const uint8_t *,uint32_t);
enum mt_eapol_protection { MT_EAPOL_REQUIRE_CCMP, MT_EAPOL_CLEAR, MT_EAPOL_CLEAR_WHEN_UNKEYED };
/* Driver-internal controlled-port traffic only. Outgoing bytes are accepted
 * only for the current bound peer. The receiver gets an ephemeral Ethernet
 * frame for the OS supplicant, under the existing radio serialization. */
void mt_radio_station_set_eapol_receiver(mt_radio_session *,mt_radio_frame_receiver,void *);
MT_API int mt_radio_station_send_eapol(mt_radio_session *,const uint8_t *,uint32_t,enum mt_eapol_protection);
/* WCID fixed to initialized monitor BSS WCID19. Policy checked on every submit;
 * token acceptance is not an over-air ACK or peer receipt. */
MT_API int mt_radio_transmit(mt_radio_session *,const uint8_t *,uint32_t,
    uint32_t rate,uint32_t no_ack,uint32_t *token);
#endif
