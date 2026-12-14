/* Host-only protocol and kernel wrapper tests. No modem, SSH or device access. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "hakios.loc.c"
#include "loc-native/loc_native.h"

static unsigned tests;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)
static struct sl_action send_action(struct sl_client *c, uint64_t now) {
    struct sl_action a; CHECK(sl_prepare(c, now, &a)); sl_sent(c, &a, now); return a;
}
static size_t ack(uint8_t *p, const struct sl_action *a, uint16_t result, uint16_t error) {
    p[0] = 2; sl_w16(p + 1, a->txn); sl_w16(p + 3, a->message); sl_w16(p + 5, 7);
    p[7] = 2; sl_w16(p + 8, 4); sl_w16(p + 10, result); sl_w16(p + 12, error); return 14;
}
static size_t field(uint8_t *p, uint8_t tag, const void *data, size_t n) {
    p[0] = tag; sl_w16(p + 1, (uint16_t)n); memcpy(p + 3, data, n); return n + 3;
}
static size_t position(uint8_t *p, uint8_t session, uint32_t status, double lat, double lon,
    float accuracy, uint32_t technology) {
    size_t n = 7; uint8_t v[8];
    sl_w32(v, status); n += field(p + n, 1, v, 4); n += field(p + n, 2, &session, 1);
    n += field(p + n, 0x10, &lat, 8); n += field(p + n, 0x11, &lon, 8);
    n += field(p + n, 0x12, &accuracy, 4); sl_w32(v, technology); n += field(p + n, 0x23, v, 4);
    p[0] = 4; sl_w16(p + 1, 0); sl_w16(p + 3, 0x24); sl_w16(p + 5, (uint16_t)(n - 7)); return n;
}
static size_t engine(uint8_t *p, uint32_t state) {
    p[0] = 4; sl_w16(p + 1, 0); sl_w16(p + 3, 0x2b); sl_w16(p + 5, 7);
    p[7] = 1; sl_w16(p + 8, 4); sl_w32(p + 10, state); return 14;
}
static size_t satellites(uint8_t *p, bool legacy, bool expanded) {
    uint8_t list[1 + 4 * 28] = {4}, extra[1 + 3 * 29] = {3}, altitude = 0;
    /* Qualcomm wire statuses: idle, searching, tracking, invalid tracking. */
    list[1] = list[29] = list[57] = 8;
    list[12] = 1; list[40] = 2; list[68] = list[96] = 3;
    /* Expanded entries wrap the old record plus one frequency byte. Two
     * tracked satellites and an unknown enum must still count as a list. */
    extra[1] = extra[30] = extra[59] = 8;
    extra[12] = extra[41] = 3; extra[29] = 0xf9; extra[58] = 6;
    size_t n = 7;
    n += field(p + n, 1, &altitude, 1);
    if (legacy) n += field(p + n, 0x10, list, sizeof(list));
    if (expanded) n += field(p + n, 0x11, extra, sizeof(extra));
    p[0] = 4; sl_w16(p + 1, 0); sl_w16(p + 3, 0x25); sl_w16(p + 5, (uint16_t)(n - 7)); return n;
}
static void large_satellites(uint8_t p[9483]) {
    /* Maximum Qualcomm IDL payload: altitude plus legacy, expanded, signal
     * type and RF loss arrays. Only the last expanded entry is tracking. */
    static const struct { uint8_t tag, count; uint16_t width; } lists[] = {
        { 0x10, 80, 28 }, { 0x11, 176, 29 }, { 0x12, 176, 8 }, { 0x13, 176, 4 },
    };
    memset(p, 0, 9483);
    p[0] = 4; p[3] = 0x25; p[7] = 1; p[8] = 1;
    size_t n = 11;
    for (unsigned i = 0; i < sizeof(lists) / sizeof(lists[0]); i++) {
        size_t bytes = 1u + lists[i].count * lists[i].width;
        p[n] = lists[i].tag; sl_w16(p + n + 1, (uint16_t)bytes); p[n + 3] = lists[i].count;
        if (lists[i].tag == 0x11) {
            size_t last = n + 4 + (lists[i].count - 1u) * lists[i].width;
            p[last] = 8; p[last + 11] = 3;
        }
        n += 3 + bytes;
    }
    CHECK(n == 9483); sl_w16(p + 5, (uint16_t)(n - 7));
}
static void begin_running(struct sl_client *c) {
    uint8_t p[128]; struct sl_action a;
    memset(c, 0, sizeof(*c)); sl_begin(c, 0, 30); sl_server(c, true, 16, 2, 0, 0, 75, 1);
    a = send_action(c, 2); CHECK(a.message == 0x21 && a.length == 18 && sl_r64(a.bytes + 10) == 0x83);
    CHECK(sl_receive(c, 0, 75, p, ack(p, &a, 0, 0), 3));
    a = send_action(c, 4); CHECK(a.message == 0x22 && a.length == 25);
    /* LOC Start: session, single recurrence and intermediate reports enabled. */
    static const uint8_t options[] = { 0x10, 4, 0, 2, 0, 0, 0, 0x12, 4, 0, 1, 0, 0, 0 };
    CHECK(a.bytes[7] == 1 && sl_r16(a.bytes + 8) == 1 && a.bytes[10] == c->session);
    CHECK(memcmp(a.bytes + 11, options, sizeof(options)) == 0);
    CHECK(sl_receive(c, 0, 75, p, ack(p, &a, 0, 0), 5)); CHECK(c->state == SL_RUNNING);
}
static void protocol_tests(void) {
    struct sl_client c = { 0 }; struct sl_action a, retry; uint8_t p[256]; size_t n;
    CHECK(!sl_prepare(&c, 0, &a)); sl_begin(&c, 0, 30); CHECK(!sl_prepare(&c, 1, &a));
    sl_server(&c, true, 16, 1, 0, 0, 77, 1); sl_server(&c, true, 16, 2, 1, 0, 77, 1);
    CHECK(c.state == SL_LOOKUP); sl_server(&c, true, 16, 2, 0, 0, 77, 1); CHECK(c.endpoint && !c.node && c.port == 77);
    CHECK(sl_prepare(&c, 2, &a)); CHECK(sl_prepare(&c, 3, &retry)); CHECK(a.txn == retry.txn);
    sl_sent(&c, &a, 4); CHECK(!sl_prepare(&c, 5, &retry)); n = ack(p, &a, 0, 0);
    CHECK(!sl_receive(&c, 1, 77, p, n, 6)); CHECK(!sl_receive(&c, 0, 78, p, n, 6));
    p[1]++; CHECK(!sl_receive(&c, 0, 77, p, n, 6)); p[1]--;
    CHECK(sl_receive(&c, 0, 77, p, n, 6)); CHECK(c.state == SL_START_READY); tests++;

    begin_running(&c); n = position(p, c.session, 0, 0, 0, 8, 1);
    CHECK(sl_receive(&c, 0, 75, p, n, 10)); CHECK(c.state == SL_STOP_READY && c.outcome == SL_GNSS);
    a = send_action(&c, 11); CHECK(a.message == 0x23); CHECK(sl_receive(&c, 0, 75, p, ack(p, &a, 0, 0), 12));
    CHECK(c.state == SL_DONE && c.start_accepted && c.stop_acked && c.satellite);
    sl_down(&c); CHECK(c.state == SL_FAILED && c.outcome == SL_TRANSPORT_DOWN && !c.satellite && !c.stop_acked && !c.start_accepted);
    CHECK(!sl_prepare(&c, 13, &a)); sl_begin(&c, 14, 30); CHECK(c.generation == 2 && c.state == SL_LOOKUP); tests++;

    begin_running(&c); c.state = SL_START_WAIT; c.start_accepted = false; a.txn = c.txn; a.message = 0x22;
    n = position(p, c.session, 0, 0, 0, 8, 1); CHECK(sl_receive(&c, 0, 75, p, n, 10));
    CHECK(c.report_final && c.state == SL_START_WAIT);
    n = position(p, c.session, 1, 0, 0, 8, 0); CHECK(!sl_receive(&c, 0, 75, p, n, 11));
    CHECK(c.session_status == 0 && c.satellite); CHECK(sl_receive(&c, 0, 75, p, ack(p, &a, 1, 42), 12));
    CHECK(c.state == SL_STOP_READY && c.outcome == SL_QMI_ERROR && !c.start_accepted); tests++;

    begin_running(&c); sl_stop(&c, 20); uint64_t end = c.phase_ms;
    CHECK(sl_prepare(&c, 3019, &a)); CHECK(sl_prepare(&c, 3019, &retry)); CHECK(a.txn == retry.txn);
    sl_sent(&c, &a, 3019); CHECK(c.phase_ms == end); CHECK(!sl_prepare(&c, 3020, &retry));
    CHECK(c.state == SL_FAILED && c.stop_error == SL_TIMEOUT); tests++;

    begin_running(&c); c.deadline_ms = 100; n = position(p, c.session, 0, 0, 0, 8, 1);
    CHECK(!sl_receive(&c, 0, 75, p, n, 100)); CHECK(c.outcome == SL_TIMEOUT && c.state == SL_STOP_READY);
    a = send_action(&c, 101); CHECK(sl_receive(&c, 0, 75, p, ack(p, &a, 0, 0), 102));
    CHECK(c.state == SL_FAILED && c.stop_acked && c.outcome == SL_TIMEOUT); tests++;

    begin_running(&c); n = position(p, c.session, 0, 0, 0, 8, 0); CHECK(sl_receive(&c, 0, 75, p, n, 10));
    CHECK(c.outcome == SL_POSITION); a = send_action(&c, 11); CHECK(sl_receive(&c, 0, 75, p, ack(p, &a, 1, 8), 12));
    CHECK(c.state == SL_FAILED && c.outcome == SL_POSITION && c.stop_error == 8); tests++;

    for (unsigned i = 0; i < 10; i++) {
        begin_running(&c); n = position(p, c.session, 0, i == 0 ? NAN : i == 1 ? INFINITY : i == 2 ? 91 : 0,
            i == 3 ? -181 : 0, i == 4 ? NAN : i == 5 ? INFINITY : i == 6 ? -1 : 8, 1);
        if (i == 7) { p[n++] = 0x12; sl_w16(p + 5, (uint16_t)(n - 7)); }
        if (i == 8) { p[n++] = 2; p[n++] = 1; p[n++] = 0; p[n++] = c.session; sl_w16(p + 5, (uint16_t)(n - 7)); }
        if (i == 9) p[8] = 3;
        CHECK(!sl_receive(&c, 0, 75, p, n, 10)); CHECK(c.malformed == 1 && c.state == SL_RUNNING);
    } tests++;
    begin_running(&c); sl_server(&c, false, 16, 2, 0, 0, 75, 10); CHECK(c.outcome == SL_SERVER_GONE && c.state == SL_FAILED); tests++;
    begin_running(&c); sl_stop(&c, 10); sl_send_failed(&c, EIO, 11); CHECK(c.stop_error == EIO && c.state == SL_FAILED); tests++;
    for (unsigned i = 0; i < 4; i++) {
        begin_running(&c); sl_stop(&c, 10); a = send_action(&c, 11); n = ack(p, &a, 0, 0);
        if (i == 0) { p[8] = 3; n--; sl_w16(p + 5, (uint16_t)(n - 7)); } /* result has the wrong width */
        if (i == 1) { memcpy(p + n, p + 7, 7); n += 7; sl_w16(p + 5, (uint16_t)(n - 7)); }
        if (i == 2) sl_w16(p + 12, 2); /* SUCCESS with nonzero error */
        if (i == 3) sl_w16(p + 10, 2); /* invalid result enum */
        CHECK(!sl_receive(&c, 0, 75, p, n, 12)); CHECK(c.malformed == 1 && c.state == SL_STOP_WAIT);
        CHECK(c.bad_by_type[SL_BAD_RESPONSE] == 1);
        CHECK(c.bad_last_reason == (i == 1 ? SL_BAD_RESPONSE_TLVS : SL_BAD_RESPONSE_RESULT));
    } tests++;
    begin_running(&c); c.state = SL_START_WAIT; c.start_accepted = false;
    a = (struct sl_action){ .txn = c.txn, .message = 0x22 }; n = ack(p, &a, 0, 0);
    CHECK(!sl_receive(&c, 0, 75, p, n, c.phase_ms));
    CHECK(c.state == SL_STOP_READY && c.outcome == SL_TIMEOUT && !c.start_accepted); tests++;

    /* A late announcement must not reset an expired lookup/session budget. */
    for (unsigned i = 0; i < 4; i++) {
        sl_begin(&c, 100, i == 3 ? 1 : 30);
        uint64_t arrival = i == 0 ? 5099 : i == 1 ? 5100 : i == 2 ? 5101 : 1100;
        sl_server(&c, true, 16, 2, 0, 0, 75, arrival);
        if (i == 0) {
            CHECK(c.state == SL_REGISTER_READY && c.endpoint && c.phase_ms == arrival + SL_COMMAND_MS);
        } else {
            CHECK(c.state == SL_FAILED && c.outcome == SL_TIMEOUT && !c.endpoint);
            CHECK(!sl_prepare(&c, arrival, &a));
        }
    } tests++;
}
static void diagnostic_tests(void) {
    struct sl_client c; uint8_t p[256]; size_t n;
    begin_running(&c);
    CHECK(sl_receive(&c, 0, 75, p, engine(p, 1), 10));
    CHECK(c.engine_indications == 1 && c.engine_state == 1 && c.last_rx_diagnostic);
    CHECK(c.state == SL_RUNNING && !c.satellite && !c.report_final);
    n = satellites(p, true, false); CHECK(sl_receive(&c, 0, 75, p, n, 11));
    CHECK(c.sv_indications == 1 && c.sv_total == 4 && c.sv_search == 1 && c.sv_track == 1);
    CHECK(c.last_rx_diagnostic && !c.report_final && !c.satellite);
    CHECK(!sl_receive(&c, 1, 75, p, n, 12));
    CHECK(c.sv_indications == 1 && c.reject_source == 1 && c.reject_last_message == 0x25);
    CHECK(c.reject_last_node == 1 && c.reject_last_length == n);
    CHECK(!sl_receive(&c, 0, 75, p, engine(p, 3), 13));
    CHECK(c.engine_indications == 1 && c.reject_malformed == 1 && c.engine_state == 1);
    n = satellites(p, true, false); p[14] = 5; /* legacy count no longer matches wire width */
    CHECK(!sl_receive(&c, 0, 75, p, n, 14));
    CHECK(c.sv_indications == 1 && c.reject_malformed == 2 && c.sv_track == 1);
    CHECK(c.bad_by_type[SL_BAD_ENGINE] == 1 && c.bad_by_reason[SL_BAD_ENGINE_STATE] == 1);
    CHECK(c.bad_by_type[SL_BAD_SV] == 1 && c.bad_by_reason[SL_BAD_SV_LEGACY_SIZE] == 1);
    n = satellites(p, false, true);
    CHECK(sl_receive(&c, 0, 75, p, n, 14));
    CHECK(c.sv_expanded_indications == 1 && c.sv_total == 3 && c.sv_search == 0 &&
        c.sv_track == 2 && c.sv_unknown_status == 1);
    p[14] = 4;
    CHECK(!sl_receive(&c, 0, 75, p, n, 14));
    CHECK(c.bad_last_reason == SL_BAD_SV_EXPANDED_SIZE && c.sv_unknown_status == 1);
    n = satellites(p, true, true);
    CHECK(sl_receive(&c, 0, 75, p, n, 14));
    CHECK(c.sv_expanded_indications == 2 && c.sv_total == 3 && c.sv_track == 2 && c.sv_unknown_status == 2);
    n = satellites(p, false, false);
    CHECK(sl_receive(&c, 0, 75, p, n, 14));
    CHECK(c.sv_total == 0 && c.sv_search == 0 && c.sv_track == 0 && c.sv_unknown_status == 2);
    CHECK(c.sv_missing == 1 && !c.sv_empty && c.sv_legacy_indications == 2);
    uint8_t zero = 0;
    n += field(p + n, 0x10, &zero, 1); sl_w16(p + 5, (uint16_t)(n - 7));
    CHECK(sl_receive(&c, 0, 75, p, n, 14));
    CHECK(c.sv_missing == 1 && c.sv_empty == 1 && c.sv_legacy_indications == 3);
    CHECK(c.sv_indications == 5 && !c.sv_total && c.sv_peak == 4 && c.sv_search_peak == 1 && c.sv_track_peak == 2);
    for (unsigned i = 0; i < 6; i++) {
        memset(p, 0xff, sizeof(p));
        CHECK(!sl_receive(&c, 0, 75, i ? p : NULL, i, 14));
        CHECK(c.reject_last_reason == SL_REJECT_MALFORMED && c.reject_last_length == i);
        CHECK(c.bad_last_reason == SL_BAD_FRAME && c.bad_by_reason[SL_BAD_FRAME] == i + 1);
    }
    c.engine_indications = UINT32_MAX;
    CHECK(sl_receive(&c, 0, 75, p, engine(p, 2), 14));
    CHECK(c.engine_indications == UINT32_MAX && c.engine_state == 2);
    n = position(p, c.session, 1, 0, 0, 8, 0);
    CHECK(sl_receive(&c, 0, 75, p, n, 15));
    CHECK(c.last_rx_diagnostic && c.intermediate_indications == 1 && !c.report_final);
    n = position(p, (uint8_t)(c.session + 1), 0, 0, 0, 8, 1);
    CHECK(!sl_receive(&c, 0, 75, p, n, 15));
    CHECK(c.bad_by_type[SL_BAD_POSITION] == 1 && c.bad_last_reason == SL_BAD_POSITION_SESSION);
    CHECK(!c.report_final && c.session_status == 1);
    n = position(p, c.session, 0, 0, 0, 8, 1);
    CHECK(sl_receive(&c, 0, 75, p, n, 16)); CHECK(!c.last_rx_diagnostic && c.report_final);
    sl_begin(&c, 20, 30);
    CHECK(!c.engine_indications && !c.sv_indications && !c.reject_source && !c.intermediate_indications);
    CHECK(!c.sv_unknown_status && !c.sv_expanded_indications && c.bad_last_reason == SL_BAD_NONE);
    CHECK(!c.sv_legacy_indications && !c.sv_missing && !c.sv_empty && !c.sv_peak && !c.sv_search_peak && !c.sv_track_peak);
    tests++;
}

/* Real wrapper with a synchronous mock owner; blocking transport entrypoints abort. */
struct hakios_qrtr_port { unsigned unused; } fake_port;
static hakios_qrtr_receive_t saved_receive;
static hakios_qrtr_server_t saved_server;
static void *saved_context;
static struct sl_action last_action;
static unsigned opens, closes, sends;
static int next_send_error;
static struct hakios_qrtr_port *mock_open(hakios_qrtr_receive_t receive, hakios_qrtr_server_t server, void *context) {
    opens++; saved_receive = receive; saved_server = server; saved_context = context; return &fake_port;
}
static int mock_lookup(struct hakios_qrtr_port *p, uint32_t service, uint32_t version, uint32_t instance) {
    CHECK(p == &fake_port && service == 16 && version == 2 && instance == 0); return 0;
}
static int mock_send(struct hakios_qrtr_port *p, uint32_t node, uint32_t port, const void *data, size_t n) {
    CHECK(p == &fake_port && node == 0 && port == 91); sends++;
    if (next_send_error) { int e = next_send_error; next_send_error = 0; return e; }
    CHECK(n <= sizeof(last_action.bytes)); memcpy(last_action.bytes, data, n); last_action.length = n;
    last_action.txn = sl_r16((const uint8_t *)data + 1); last_action.message = sl_r16((const uint8_t *)data + 3); return 0;
}
static void mock_close(struct hakios_qrtr_port *p) { CHECK(p == &fake_port); closes++; }
static int blocking_send(struct hakios_qrtr_port *p, uint32_t n, uint32_t port, const void *d, size_t l) {
    (void)p; (void)n; (void)port; (void)d; (void)l; abort();
}
static void blocking_close(struct hakios_qrtr_port *p) { (void)p; abort(); }
static const struct hakios_qrtr_ops transport = { .open = mock_open, .lookup = mock_lookup,
    .try_send = mock_send, .close_nowait = mock_close, .send = blocking_send, .close = blocking_close };
static int control(int value) {
    struct sysctl_req req = { .newptr = &value, .newlen = sizeof(value) };
    int e = loc_control_sysctl(NULL, NULL, 0, &req); CHECK(e || req.oldidx == sizeof(int)); return e;
}
static void inject_ack(uint16_t result, uint16_t error) {
    uint8_t packet[14]; size_t n = ack(packet, &last_action, result, error);
    saved_receive(saved_context, 0, 91, packet, n);
}
static void wrapper_tests(void) {
    uint8_t raw[SL_SNAPSHOT_MAX], p[128]; struct sysctl_req req = { 0 };
    CHECK(control(1) == ENXIO); CHECK(control(-1) == EINVAL && control(301) == EINVAL);
    mock_root = false; CHECK(control(1) == EPERM); CHECK(loc_packets_sysctl(NULL, NULL, 0, &req) == EPERM);
    CHECK(loc_diag_sysctl(NULL, NULL, 0, &req) == EPERM); mock_root = true;
    req.newptr = p; CHECK(loc_diag_sysctl(NULL, NULL, 0, &req) == EPERM); req.newptr = NULL;
    CHECK(loc_diag_sysctl(NULL, NULL, 0, &req) == 0 && req.oldidx != 0); req.oldidx = 0;
    CHECK(loc_control_sysctl(NULL, NULL, 0, &req) == 0 && req.oldidx == sizeof(int)); tests++;
    hakios_loc_configure(&transport); for (unsigned i = 0; i < 100; i++) hakios_loc_poll();
    CHECK(opens == 0 && sends == 0); CHECK(control(30) == 0 && control(1) == EBUSY); hakios_loc_poll();
    CHECK(opens == 1 && sends == 0); saved_server(saved_context, true, 16, 2, 0, 0, 91);
    next_send_error = EAGAIN; hakios_loc_poll(); CHECK(loc_client.state == SL_REGISTER_READY);
    hakios_loc_poll(); CHECK(loc_client.state == SL_REGISTER_WAIT); inject_ack(0, 0);
    hakios_loc_poll(); CHECK(loc_client.state == SL_START_WAIT); inject_ack(0, 0);
    for (unsigned i = 0; i < 200; i++) {
        saved_receive(saved_context, 0, 91, p, engine(p, i % 2 + 1));
        size_t sv_length = satellites(p, true, false); saved_receive(saved_context, 0, 91, p, sv_length);
    }
    CHECK(loc_count == 2 && loc_dropped == 0 && loc_client.engine_indications == 200 && loc_client.sv_indications == 200);
    uint8_t wide[9483]; large_satellites(wide);
    saved_receive(saved_context, 0, 91, wide, sizeof(wide));
    CHECK(loc_count == 2 && loc_dropped == 0 && !loc_client.malformed && !loc_client.satellite);
    CHECK(loc_client.sv_total == 176 && loc_client.sv_track == 1 && loc_client.sv_expanded_indications == 1);
    char status_output[2048]; struct ln_status parsed_status;
    req = (struct sysctl_req){ .oldptr = status_output, .oldlen = sizeof(status_output) };
    CHECK(loc_status_sysctl(NULL, NULL, 0, &req) == 0);
    CHECK(ln_parse_status(status_output, req.oldidx, &parsed_status) == 0);
    CHECK(parsed_status.format == 2 && parsed_status.engine_indications == 200 && parsed_status.sv_track == 1);
    /* A rejected unknown flag must remain observable rather than making the
     * status itself unparseable. No rejected bytes enter the evidence ring. */
    memset(p, 0xff, sizeof(p)); saved_receive(saved_context, 0, 91, p, 7);
    req = (struct sysctl_req){ .oldptr = status_output, .oldlen = sizeof(status_output) };
    CHECK(loc_status_sysctl(NULL, NULL, 0, &req) == 0);
    CHECK(ln_parse_status(status_output, req.oldidx, &parsed_status) == 0);
    CHECK(parsed_status.reject_last_flag == 255 && parsed_status.reject_last_reason == 3 && loc_count == 2);
    size_t bad = satellites(p, true, false); p[14] = 5; sl_w16(p + 1, 17);
    saved_receive(saved_context, 0, 91, p, bad);
    size_t n = position(p, loc_client.session, 0, 0, 0, 8, 1); saved_receive(saved_context, 0, 91, p, n);
    hakios_loc_poll(); CHECK(loc_client.state == SL_STOP_WAIT); inject_ack(0, 0); hakios_loc_poll();
    CHECK(loc_client.state == SL_DONE && loc_client.outcome == SL_GNSS && closes == 1 && !loc_work); tests++;
    /* An indication queued behind Stop must not replace the last bad header. */
    saved_receive(saved_context, 0, 91, p, n);
    CHECK(loc_client.reject_last_message == 0x24 && loc_client.reject_last_reason == SL_REJECT_SOURCE);
    req = (struct sysctl_req){ .oldptr = status_output, .oldlen = sizeof(status_output) };
    CHECK(loc_diag_sysctl(NULL, NULL, 0, &req) == 0);
    CHECK(strstr(status_output, "format=2 generation=1 malformed=2 "));
    CHECK(strstr(status_output, "sv_legacy_indications=201 sv_missing=0 sv_empty=0 sv_peak=176 sv_search_peak=1 sv_track_peak=1 "));
    CHECK(strstr(status_output, "bad_sv=1 ") && strstr(status_output, "bad_other=1 "));
    CHECK(strstr(status_output, "bad_frame=1 ") && strstr(status_output, "bad_sv_legacy_size=1 "));
    CHECK(strstr(status_output, "last_bad_transaction=17 last_bad_message=37 last_bad_length=127\n"));
    req = (struct sysctl_req){ 0 }; CHECK(loc_packets_sysctl(NULL, NULL, 0, &req) == 0 && req.oldidx == SL_SNAPSHOT_MAX);
    req = (struct sysctl_req){ .oldptr = raw, .oldlen = sizeof(raw) };
    CHECK(loc_packets_sysctl(NULL, NULL, 0, &req) == 0); CHECK(sl_r32(raw) == SL_SNAPSHOT_MAGIC);
    CHECK(sl_r32(raw + 12) == 4 && sl_r32(raw + 20) == req.oldidx && sl_r32(raw + 8) == 1);
    CHECK(sl_r32(raw + 24 + 8) == 0 && sl_r32(raw + 24 + 12) == 91); tests++;
    hakios_loc_transport_down(); CHECK(loc_count == 0 && !loc_client.satellite && !loc_client.start_accepted);
    CHECK(!loc_owner_ready && control(1) == ENXIO); hakios_loc_poll(); CHECK(opens == 1);
    CHECK(control(1) == 0); hakios_loc_poll(); CHECK(loc_client.generation == 2 && loc_count == 0);
    CHECK(control(0) == 0); hakios_loc_poll(); CHECK(!loc_work && closes == 2); tests++;
    CHECK(control(1) == 0 && control(0) == 0); hakios_loc_poll(); CHECK(opens == 2 && !loc_work); tests++;
    CHECK(control(30) == 0); hakios_loc_poll(); saved_server(saved_context, true, 16, 2, 0, 0, 91);
    hakios_loc_poll(); inject_ack(0, 0); hakios_loc_poll(); inject_ack(0, 0);
    for (unsigned i = 0; i < 10; i++) {
        n = position(p, loc_client.session, 1, 0, 0, 8, 0); saved_receive(saved_context, 0, 91, p, n);
    }
    CHECK(loc_count == 2 && loc_dropped == 0 && loc_client.intermediate_indications == 10);
    n = position(p, loc_client.session, 0, 0, 0, 8, 1); saved_receive(saved_context, 0, 91, p, n);
    hakios_loc_poll(); inject_ack(0, 0); hakios_loc_poll();
    CHECK(loc_client.state == SL_DONE && loc_count == 4 && loc_dropped == 0);
    req = (struct sysctl_req){ .oldptr = raw, .oldlen = sizeof(raw) };
    CHECK(loc_packets_sysctl(NULL, NULL, 0, &req) == 0 && sl_r32(raw + 12) == 4 && sl_r32(raw + 16) == 0);
    size_t offset = SL_SNAPSHOT_HEADER;
    uint32_t previous = 0;
    for (unsigned i = 0; i < 4; i++) {
        CHECK(sl_r32(raw + offset) > previous); previous = sl_r32(raw + offset);
        offset += SL_RECORD_HEADER + sl_r32(raw + offset + 20);
    }
    CHECK(offset == req.oldidx && offset <= SL_SNAPSHOT_MAX); hakios_loc_transport_down();
    for (size_t i = 0; i < sizeof(loc_records); i++) CHECK(((const uint8_t *)loc_records)[i] == 0);
    CHECK(loc_count == 0 && !loc_work && closes == 3); tests++;
}
int main(void) { protocol_tests(); diagnostic_tests(); wrapper_tests(); printf("LOC protocol/wrapper: %u groups passed\n", tests); return 0; }
