/*
 * isotp_trace: run one UDS request (default: ReadDataByIdentifier 22 F1 90) between a
 * simulated tester and a simulated ECU on an in-process loopback bus, and print every CAN
 * frame with its ISO-TP meaning. Everything is simulated; the data identifiers are synthetic.
 *
 *   isotp_trace [--request HEX] [--bs N] [--stmin N] [--pad] [--json]
 *
 * --bs / --stmin are the flow-control values the TESTER advertises to the ECU (they matter
 * for multi-frame replies). Exit status: 0 ok, 1 simulation failed, 2 usage error.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libcan/uds.h"
#include "loopback.h"

#define MAX_REQ 255U
#define MAX_REPLY 4095U /* the simulated UDS server caps a reply at 4095 bytes */

static sim_bus_t bus;
static uint8_t   tester_rx[MAX_REPLY], ecu_link_rx[MAX_REQ];
static uint8_t   ecu_req[MAX_REQ], ecu_resp[MAX_REPLY];
static uint8_t   reply[MAX_REPLY], request[MAX_REQ];

static const uint8_t VIN[17]    = {'T', 'E', 'S', 'T', 'V', 'I', 'N', '0', '0',
                                   '0', '0', '0', '0', '0', '0', '0', '1'};
static const uint8_t SESSION[1] = {0x01};
static const uint8_t SERIAL[9]  = {'S', 'N', '-', '0', '0', '0', '0', '4', '2'};
static uint8_t       pattern300[300];

static int usage(void)
{
    fputs("usage: isotp_trace [--request HEX] [--bs N] [--stmin N] [--pad] [--dl N] [--json]\n"
          "  --request HEX  UDS request bytes (default 22F190); DIDs: F190 VIN, F186 session,\n"
          "                 F18C serial, 1234 (300 bytes of test pattern)\n"
          "  --bs N         block size the tester advertises, 0..255 (default 0)\n"
          "  --stmin N      STmin byte the tester advertises, 0..127 ms or 241..249 (default 0)\n"
          "  --pad          pad every frame to 8 bytes with 0xCC\n"
          "  --dl N         frame size for both nodes: 8 = classic CAN (default), or the CAN FD sizes\n"
          "                 12 16 20 24 32 48 64\n"
          "  --json         machine-readable output\n",
          stderr);
    return 2;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Parse "22F190" or "22 F1 90" into out[]; returns the byte count, or -1 if malformed. */
static int parse_hex(const char *s, uint8_t *out, size_t cap)
{
    size_t n = 0;
    int    hi = -1;
    for (; *s != '\0'; s++) {
        if (*s == ' ' || *s == ':') {
            if (hi >= 0) return -1; /* a space inside a byte */
            continue;
        }
        const int v = hexval(*s);
        if (v < 0) return -1;
        if (hi < 0) {
            hi = v;
        } else {
            if (n >= cap) return -1;
            out[n++] = (uint8_t)((hi << 4) | v);
            hi = -1;
        }
    }
    return hi >= 0 ? -1 : (int)n;
}

static int parse_uint(const char *s, unsigned long max, unsigned long *out)
{
    char *end = NULL;
    if (*s == '\0' || *s == '-') return -1;
    const unsigned long v = strtoul(s, &end, 10);
    if (*end != '\0' || v > max) return -1;
    *out = v;
    return 0;
}

static const char *stmin_text(uint8_t s, char *buf, size_t n)
{
    if (s <= 0x7FU) {
        (void)snprintf(buf, n, "%u ms", s);
    } else if (s >= 0xF1U && s <= 0xF9U) {
        (void)snprintf(buf, n, "%u us", (unsigned)(s - 0xF0U) * 100U);
    } else {
        (void)snprintf(buf, n, "reserved (treated as 127 ms)");
    }
    return buf;
}

static const char *nrc_name(uint8_t nrc)
{
    switch (nrc) {
    case UDS_NRC_SERVICE_NOT_SUPPORTED: return "serviceNotSupported";
    case UDS_NRC_INCORRECT_LENGTH: return "incorrectMessageLengthOrInvalidFormat";
    case UDS_NRC_RESPONSE_TOO_LONG: return "responseTooLong";
    case UDS_NRC_REQUEST_OUT_OF_RANGE: return "requestOutOfRange";
    default: return "other";
    }
}

/* One-line meaning of a frame: kind and a note. */
static void annotate(const can_frame_t *f, char *kind, size_t kn, char *note, size_t nn)
{
    const unsigned type = (unsigned)(f->data[0] >> 4);
    const uint8_t *payload = NULL;
    char           tail[96] = "";
    switch (type) {
    case 0:
        (void)snprintf(kind, kn, "SF");
        if ((f->data[0] & 0xFU) == 0U) { /* CAN FD escape: the length is in the second byte */
            (void)snprintf(note, nn, "single frame (CAN FD), %u data bytes", f->data[1]);
            payload = &f->data[2];
        } else {
            (void)snprintf(note, nn, "single frame, %u data bytes", f->data[0] & 0xFU);
            payload = &f->data[1];
        }
        break;
    case 1:
        (void)snprintf(kind, kn, "FF");
        if ((f->data[0] & 0xFU) == 0U && f->data[1] == 0U) { /* 32-bit length escape */
            (void)snprintf(note, nn, "first frame, message length %lu (32-bit length)",
                           ((unsigned long)f->data[2] << 24) | ((unsigned long)f->data[3] << 16) |
                               ((unsigned long)f->data[4] << 8) | (unsigned long)f->data[5]);
            payload = &f->data[6];
        } else {
            (void)snprintf(note, nn, "first frame, message length %u", ((f->data[0] & 0xFU) << 8) | f->data[1]);
            payload = &f->data[2];
        }
        break;
    case 2:
        (void)snprintf(kind, kn, "CF");
        (void)snprintf(note, nn, "consecutive frame, sequence number %u", f->data[0] & 0xFU);
        return;
    case 3: {
        char       sm[48];
        const char *fs = (f->data[0] & 0xFU) == 0U ? "clear to send"
                         : (f->data[0] & 0xFU) == 1U ? "wait" : (f->data[0] & 0xFU) == 2U ? "overflow" : "reserved";
        (void)snprintf(kind, kn, "FC");
        (void)snprintf(note, nn, "flow control: %s, block size %u, STmin %s", fs, f->data[1],
                       stmin_text(f->data[2], sm, sizeof sm));
        return;
    }
    default:
        (void)snprintf(kind, kn, "??");
        (void)snprintf(note, nn, "not an ISO-TP frame");
        return;
    }
    if (payload[0] == UDS_SID_READ_DATA_BY_ID) {
        (void)snprintf(tail, sizeof tail, "; UDS request 0x22 ReadDataByIdentifier");
    } else if (payload[0] == 0x62U) {
        (void)snprintf(tail, sizeof tail, "; UDS positive response to 0x22");
    } else if (payload[0] == UDS_NEGATIVE_RESPONSE_SID) {
        (void)snprintf(tail, sizeof tail, "; UDS negative response");
    }
    const size_t used = strlen(note);
    (void)snprintf(note + used, nn - used, "%s", tail);
}

static void hex_string(const uint8_t *d, size_t n, char *out, size_t cap, const char *sep)
{
    size_t pos = 0;
    out[0]     = '\0';
    for (size_t i = 0; i < n && pos + 4U < cap; i++) {
        pos += (size_t)snprintf(out + pos, cap - pos, "%s%02X", i ? sep : "", d[i]);
    }
}

int main(int argc, char **argv)
{
    const char   *req_hex = "22F190";
    unsigned long bs = 0, stmin = 0, dl = ISOTP_DL_CLASSIC;
    bool          pad = false, json = false;
    for (int argi = 1; argi < argc; argi++) {
        const char *a = argv[argi];
        const bool  has_val = argi + 1 < argc;
        if (strcmp(a, "--request") == 0 && has_val) {
            req_hex = argv[++argi];
        } else if (strcmp(a, "--bs") == 0 && has_val) {
            if (parse_uint(argv[++argi], 255U, &bs) != 0) return usage();
        } else if (strcmp(a, "--stmin") == 0 && has_val) {
            if (parse_uint(argv[++argi], 255U, &stmin) != 0) return usage();
        } else if (strcmp(a, "--dl") == 0 && has_val) {
            if (parse_uint(argv[++argi], CAN_FD_MAX_DLC, &dl) != 0) return usage();
        } else if (strcmp(a, "--pad") == 0) {
            pad = true;
        } else if (strcmp(a, "--json") == 0) {
            json = true;
        } else {
            return usage();
        }
    }
    const int req_len = parse_hex(req_hex, request, sizeof request);
    if (req_len < 1) {
        fputs("isotp_trace: --request must be 1..255 bytes of hex\n", stderr);
        return 2;
    }

    for (unsigned i = 0; i < sizeof pattern300; i++) pattern300[i] = (uint8_t)(i * 3U + 1U);
    const uds_did_t table[4] = {{.did = 0xF190U, .data = VIN, .len = sizeof VIN},
                                {.did = 0xF186U, .data = SESSION, .len = sizeof SESSION},
                                {.did = 0xF18CU, .data = SERIAL, .len = sizeof SERIAL},
                                {.did = 0x1234U, .data = pattern300, .len = sizeof pattern300}};
    uds_ecu_t ecu;
    isotp_config_t tester, server;
    if (uds_ecu_init(&ecu, table, 4, ecu_req, sizeof ecu_req, ecu_resp, sizeof ecu_resp) != UDS_OK ||
        isotp_config_default(&tester, 0x7E0U, 0x7E8U) != ISOTP_OK ||
        isotp_config_default(&server, 0x7E8U, 0x7E0U) != ISOTP_OK) {
        fputs("isotp_trace: internal setup error\n", stderr);
        return 1;
    }
    tester.block_size = (uint8_t)bs;
    tester.stmin      = (uint8_t)stmin;
    tester.pad_enabled = server.pad_enabled = pad;
    tester.tx_dl = server.tx_dl = (uint8_t)dl;
    if (sim_init(&bus, &tester, tester_rx, sizeof tester_rx, &server, ecu_link_rx,
                 sizeof ecu_link_rx) != ISOTP_OK) {
        fputs("isotp_trace: invalid settings (STmin must be 0..127 or 241..249; --dl must be 8, 12, 16, 20, 24, 32, 48 or 64)\n", stderr);
        return 2;
    }

    if (isotp_send(&bus.node[0], request, (uint16_t)req_len, 0) != ISOTP_OK) {
        fputs("isotp_trace: could not start the request\n", stderr);
        return 1;
    }
    bool done = false;
    for (unsigned t = 0; t < 60000U && !done; t++) {
        sim_step(&bus);
        bool handled = false;
        if (uds_ecu_service(&ecu, &bus.node[1], bus.now, &handled) != UDS_OK) {
            fputs("isotp_trace: ECU error\n", stderr);
            return 1;
        }
        done = sim_quiet(&bus) && !isotp_rx_ready(&bus.node[1]);
    }
    uint32_t reply_len = 0;
    if (!done || bus.n_err[0] != 0U || bus.n_err[1] != 0U ||
        isotp_receive(&bus.node[0], reply, sizeof reply, &reply_len) != ISOTP_OK) {
        fputs("isotp_trace: the exchange did not complete\n", stderr);
        return 1;
    }

    static char hexbuf[3U * MAX_REPLY + 8U];
    if (json) {
        hex_string(request, (size_t)req_len, hexbuf, sizeof hexbuf, "");
        printf("{\"request\":\"%s\",", hexbuf);
        hex_string(reply, reply_len, hexbuf, sizeof hexbuf, "");
        printf("\"response\":\"%s\",\"response_len\":%u,\"positive\":%s,\"ticks\":%u,\"frames\":[",
               hexbuf, (unsigned)reply_len, reply[0] == 0x62U ? "true" : "false", (unsigned)bus.now);
        for (unsigned i = 0; i < bus.n_trace; i++) {
            const sim_trace_t *tr = &bus.trace[i];
            char kind[8], note[160], h[3U * CAN_FD_MAX_DLC + 1U];
            annotate(&tr->frame, kind, sizeof kind, note, sizeof note);
            hex_string(tr->frame.data, tr->frame.dlc, h, sizeof h, "");
            printf("%s{\"t_ms\":%u,\"from\":\"%s\",\"id\":%u,\"dlc\":%u,\"data\":\"%s\",\"kind\":\"%s\",\"note\":\"%s\"}",
                   i ? "," : "", (unsigned)tr->t_ms, tr->from == 0U ? "tester" : "ecu",
                   (unsigned)tr->frame.id, tr->frame.dlc, h, kind, note);
        }
        puts("]}");
        return 0;
    }

    hex_string(request, (size_t)req_len, hexbuf, sizeof hexbuf, " ");
    printf("simulated tester (0x7E0) -> ECU (0x7E8); request: %s\n\n", hexbuf);
    printf("%6s  %-6s %-4s %-3s %-23s %s\n", "t(ms)", "from", "id", "dlc", "data", "meaning");
    for (unsigned i = 0; i < bus.n_trace; i++) {
        const sim_trace_t *tr = &bus.trace[i];
        char kind[8], note[160], h[3U * CAN_FD_MAX_DLC + 1U];
        annotate(&tr->frame, kind, sizeof kind, note, sizeof note);
        hex_string(tr->frame.data, tr->frame.dlc, h, sizeof h, " ");
        printf("%6u  %-6s %03X  %-3u %-23s %s: %s\n", (unsigned)tr->t_ms,
               tr->from == 0U ? "tester" : "ecu", (unsigned)tr->frame.id, tr->frame.dlc, h, kind, note);
    }
    printf("\nreply (%u bytes): ", (unsigned)reply_len);
    hex_string(reply, reply_len > 24U ? 24U : reply_len, hexbuf, sizeof hexbuf, " ");
    printf("%s%s\n", hexbuf, reply_len > 24U ? " ..." : "");
    if (reply[0] == 0x62U) {
        puts("result: positive response");
    } else if (reply[0] == UDS_NEGATIVE_RESPONSE_SID && reply_len == 3U) {
        printf("result: negative response, service 0x%02X, NRC 0x%02X (%s)\n", reply[1], reply[2],
               nrc_name(reply[2]));
    }
    printf("frames on the bus: %u; simulated time: %u ms\n", bus.n_trace, (unsigned)bus.now);
    return 0;
}
