/*
 * isotp_peer: drives ONE libcan ISO-TP link from text commands on stdin, one reply line on
 * stdout per command. It exists so scripts/crosscheck_isotp.py can connect the link to an
 * independent ISO-TP implementation. Time is supplied by the caller (milliseconds).
 *
 *   INIT <tx_id hex> <rx_id hex> <block_size> <stmin> <pad 0|1> <rx_cap>
 *        [tx_dl [addressing tx_addr_hex rx_addr_hex ext_id [brs 0|1 [confirm 0|1]]]]
 *                                                                           -> OK | ERR <name>
 *        (confirm 1: every frame POLL returns must be reported sent with CONFIRM)
 *        (tx_dl: frame size, 8 = classic CAN (default), 12..64 = CAN FD;
 *         addressing: 0 normal (default), 1 extended, 2 mixed; ext_id 1 = 29-bit ids)
 *   SEND <hex payload>                                                      -> OK | ERR <name>
 *   FRAME <now_ms> <id hex> <hex data, or - for none> [fd 0|1 [brs 0|1]]   -> OK | ERR <name>
 *        (fd defaults to 1 when the data is longer than 8 bytes, else 0; the frame's id is
 *         29-bit when the link was set up with ext_id 1)
 *   POLL <now_ms>    -> FRAME <id hex> <hex data> <fd 0|1> <brs 0|1> | NONE | ERR <name>
 *   FUNC <tx_id hex or -> <rx_id hex or -> [tx_addr hex rx_addr hex]
 *        (after INIT: functional ids, - = off; the addresses are for extended addressing) -> OK | ERR <name>
 *   SENDF <hex payload>                     (functional single frame)           -> OK | ERR <name>
 *   RECVF                                                                   -> MSG <hex> | NONE
 *   CONFIRM <now_ms>                                                        -> OK | ERR <name>
 *   RECV                                                                    -> MSG <hex> | NONE
 *   STATE                                          -> TX <0|1> RX <0|1>
 * Anything malformed -> ERR usage.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libcan/isotp.h"

#define PEER_MAX_MESSAGE 20000U /* longest message this tool handles (above 4095: 32-bit length escape) */
#define LINE_MAX_LEN (2U * PEER_MAX_MESSAGE + 64U)

static isotp_link_t link_state;
static uint8_t      rx_storage[PEER_MAX_MESSAGE], tx_storage[PEER_MAX_MESSAGE], out_storage[PEER_MAX_MESSAGE];
static bool         ready;
static isotp_config_t last_cfg; /* kept so FUNC can re-initialise with functional ids added */
static uint32_t       last_cap;

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_hex(const char *s, uint8_t *out, size_t cap)
{
    if (strcmp(s, "-") == 0) return 0;
    const size_t n = strlen(s);
    if (n % 2U != 0U || n / 2U > cap) return -1;
    for (size_t i = 0; i < n / 2U; i++) {
        const int hi = hexval(s[2U * i]), lo = hexval(s[2U * i + 1U]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return (int)(n / 2U);
}

static int parse_num(const char *s, int base, unsigned long max, unsigned long *out)
{
    char *end = NULL;
    if (s == NULL || *s == '\0' || *s == '-') return -1;
    const unsigned long v = strtoul(s, &end, base);
    if (*end != '\0' || v > max) return -1;
    *out = v;
    return 0;
}

static void print_hex(const uint8_t *d, size_t n)
{
    if (n == 0U) {
        fputs("-", stdout);
    }
    for (size_t i = 0; i < n; i++) {
        printf("%02X", d[i]);
    }
}

static void reply_status(isotp_status_t st)
{
    if (st == ISOTP_OK) {
        puts("OK");
    } else {
        printf("ERR %s\n", isotp_strerror(st));
    }
}

int main(void)
{
    static char line[LINE_MAX_LEN + 2U];
    while (fgets(line, sizeof line, stdin) != NULL) {
        char *tok[15] = {0};
        int   nt     = 0;
        for (char *p = strtok(line, " \r\n"); p != NULL && nt < (int)(sizeof tok / sizeof tok[0]); p = strtok(NULL, " \r\n")) {
            tok[nt++] = p;
        }
        const char *cmd = nt > 0 ? tok[0] : "";
        if (strcmp(cmd, "INIT") == 0 && (nt == 7 || nt == 8 || (nt >= 12 && nt <= 14))) {
            unsigned long txid, rxid, bs, stmin, pad, cap, dl = ISOTP_DL_CLASSIC;
            unsigned long mode = 0UL, txa = 0UL, rxa = 0UL, ext = 0UL, brs = 0UL, conf = 0UL;
            if (parse_num(tok[1], 16, 0x1FFFFFFFUL, &txid) || parse_num(tok[2], 16, 0x1FFFFFFFUL, &rxid) ||
                parse_num(tok[3], 10, 255, &bs) || parse_num(tok[4], 10, 255, &stmin) ||
                parse_num(tok[5], 10, 1, &pad) || parse_num(tok[6], 10, PEER_MAX_MESSAGE, &cap) ||
                (nt >= 8 && parse_num(tok[7], 10, CAN_FD_MAX_DLC, &dl)) ||
                (nt >= 12 && (parse_num(tok[8], 10, 2, &mode) || parse_num(tok[9], 16, 255, &txa) ||
                              parse_num(tok[10], 16, 255, &rxa) || parse_num(tok[11], 10, 1, &ext))) ||
                (nt >= 13 && parse_num(tok[12], 10, 1, &brs)) ||
                (nt == 14 && parse_num(tok[13], 10, 1, &conf))) {
                puts("ERR usage");
            } else {
                isotp_config_t cfg;
                isotp_status_t st = isotp_config_default(&cfg, (uint32_t)txid, (uint32_t)rxid);
                if (st == ISOTP_OK) {
                    cfg.block_size  = (uint8_t)bs;
                    cfg.stmin       = (uint8_t)stmin;
                    cfg.pad_enabled = pad != 0UL;
                    cfg.tx_dl       = (uint8_t)dl;
                    cfg.addressing  = (isotp_addressing_t)mode;
                    cfg.tx_addr     = (uint8_t)txa;
                    cfg.rx_addr     = (uint8_t)rxa;
                    cfg.extended    = ext != 0UL;
                    cfg.brs         = brs != 0UL;
                    cfg.tx_confirm  = conf != 0UL;
                    st = isotp_init(&link_state, &cfg, rx_storage, (uint32_t)cap);
                    last_cfg = cfg;
                    last_cap = (uint32_t)cap;
                }
                ready = st == ISOTP_OK;
                reply_status(st);
            }
        } else if (!ready) {
            puts("ERR not initialised");
        } else if (strcmp(cmd, "SEND") == 0 && nt == 2) {
            const int n = parse_hex(tok[1], tx_storage, sizeof tx_storage);
            if (n < 0) {
                puts("ERR usage");
            } else {
                reply_status(isotp_send(&link_state, tx_storage, (uint32_t)n, 0));
            }
        } else if (strcmp(cmd, "FRAME") == 0 && (nt >= 4 && nt <= 6)) {
            unsigned long now, id, fd = 2UL, fbrs = 0UL;
            can_frame_t   f;
            memset(&f, 0, sizeof f);
            const int n = parse_hex(tok[3], f.data, sizeof f.data);
            if (parse_num(tok[1], 10, 0xFFFFFFFFUL, &now) || parse_num(tok[2], 16, 0x1FFFFFFFUL, &id) || n < 0 ||
                (nt >= 5 && parse_num(tok[4], 10, 1, &fd)) || (nt == 6 && parse_num(tok[5], 10, 1, &fbrs))) {
                puts("ERR usage");
            } else {
                f.id       = (uint32_t)id;
                f.extended = link_state.cfg.extended;
                f.dlc = (uint8_t)n;
                f.fd  = fd == 2UL ? n > (int)CAN_MAX_DLC : fd == 1UL;
                f.brs = fbrs != 0UL;
                reply_status(isotp_on_frame(&link_state, &f, (uint32_t)now));
            }
        } else if (strcmp(cmd, "POLL") == 0 && nt == 2) {
            unsigned long now;
            can_frame_t   f;
            bool          have = false;
            memset(&f, 0, sizeof f);
            if (parse_num(tok[1], 10, 0xFFFFFFFFUL, &now)) {
                puts("ERR usage");
            } else {
                const isotp_status_t st = isotp_poll(&link_state, (uint32_t)now, &f, &have);
                if (st != ISOTP_OK) {
                    reply_status(st);
                } else if (have) {
                    printf("FRAME %X ", (unsigned)f.id);
                    print_hex(f.data, f.dlc);
                    printf(" %d %d\n", f.fd ? 1 : 0, f.brs ? 1 : 0);
                } else {
                    puts("NONE");
                }
            }
        } else if (strcmp(cmd, "FUNC") == 0 && (nt == 3 || nt == 5)) {
            unsigned long fid_tx = 0UL, fid_rx = 0UL, fa_tx = 0UL, fa_rx = 0UL;
            const bool    tx_on = strcmp(tok[1], "-") != 0, rx_on = strcmp(tok[2], "-") != 0;
            if ((tx_on && parse_num(tok[1], 16, 0x1FFFFFFFUL, &fid_tx)) ||
                (rx_on && parse_num(tok[2], 16, 0x1FFFFFFFUL, &fid_rx)) ||
                (nt == 5 && (parse_num(tok[3], 16, 255, &fa_tx) || parse_num(tok[4], 16, 255, &fa_rx)))) {
                puts("ERR usage");
            } else {
                isotp_config_t cfg = last_cfg;
                cfg.func_tx        = tx_on;
                cfg.func_tx_id     = (uint32_t)fid_tx;
                cfg.func_rx        = rx_on;
                cfg.func_rx_id     = (uint32_t)fid_rx;
                cfg.func_tx_addr   = (uint8_t)fa_tx;
                cfg.func_rx_addr   = (uint8_t)fa_rx;
                const isotp_status_t st = isotp_init(&link_state, &cfg, rx_storage, last_cap);
                ready = st == ISOTP_OK;
                reply_status(st);
            }
        } else if (strcmp(cmd, "SENDF") == 0 && nt == 2) {
            const int n = parse_hex(tok[1], tx_storage, sizeof tx_storage);
            if (n < 0) {
                puts("ERR usage");
            } else {
                reply_status(isotp_send_functional(&link_state, tx_storage, (uint32_t)n, 0));
            }
        } else if (strcmp(cmd, "RECVF") == 0 && nt == 1) {
            uint32_t n = 0;
            if (isotp_receive_functional(&link_state, out_storage, sizeof out_storage, &n) == ISOTP_OK) {
                fputs("MSG ", stdout);
                print_hex(out_storage, n);
                putchar('\n');
            } else {
                puts("NONE");
            }
        } else if (strcmp(cmd, "CONFIRM") == 0 && nt == 2) {
            unsigned long now;
            if (parse_num(tok[1], 10, 0xFFFFFFFFUL, &now)) {
                puts("ERR usage");
            } else {
                reply_status(isotp_tx_confirm(&link_state, (uint32_t)now));
            }
        } else if (strcmp(cmd, "RECV") == 0 && nt == 1) {
            uint32_t n = 0;
            if (isotp_receive(&link_state, out_storage, sizeof out_storage, &n) == ISOTP_OK) {
                fputs("MSG ", stdout);
                print_hex(out_storage, n);
                putchar('\n');
            } else {
                puts("NONE");
            }
        } else if (strcmp(cmd, "STATE") == 0 && nt == 1) {
            printf("TX %d RX %d\n", isotp_tx_busy(&link_state) ? 1 : 0, isotp_rx_ready(&link_state) ? 1 : 0);
        } else {
            puts("ERR usage");
        }
        fflush(stdout);
    }
    return 0;
}
