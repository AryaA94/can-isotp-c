/*
 * Compare libcan against vectors computed by cantools (see scripts/gen_vectors.py).
 *
 * Vector grammar (one per line, whitespace separated; doubles are C99 hex floats):
 *   D start len I|M signed factor offset dlc databytes result
 *       result = decoded physical value, or NONE (signal does not fit the dlc)
 *   E start len I|M signed factor offset min|none max|none physical result
 *       result = 8 data bytes as hex (encoded into a zeroed frame), or RANGE
 *   V start len I|M VALID|INVALID
 *       whether cantools accepts the layout; compared with can_signal_validate()
 * In D lines, databytes is "-" when dlc is 0.
 */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libcan/can.h"

static int hexbyte(const char *s, uint8_t *out)
{
    char tmp[3] = {s[0], s[1], '\0'};
    char *end   = NULL;
    long  v     = strtol(tmp, &end, 16);
    if (end != &tmp[2]) {
        return -1;
    }
    *out = (uint8_t)v;
    return 0;
}

static int parse_data(const char *hex, uint8_t *data, unsigned *n)
{
    if (strcmp(hex, "-") == 0) {
        *n = 0U;
        return 0;
    }
    size_t len = strlen(hex);
    if (len % 2U != 0U || len > 16U) {
        return -1;
    }
    *n = (unsigned)(len / 2U);
    for (unsigned i = 0; i < *n; i++) {
        if (hexbyte(&hex[2U * i], &data[i]) != 0) {
            return -1;
        }
    }
    return 0;
}

static can_signal_t make_signal(unsigned start, unsigned len, char order, int sgn, double f,
                                double o, double mn, double mx)
{
    can_signal_t s;
    memset(&s, 0, sizeof s);
    s.start_bit  = (uint16_t)start;
    s.length     = (uint8_t)len;
    s.byte_order = (order == 'I') ? CAN_BYTE_ORDER_INTEL : CAN_BYTE_ORDER_MOTOROLA;
    s.is_signed  = (sgn != 0);
    s.factor     = f;
    s.offset     = o;
    s.min        = mn;
    s.max        = mx;
    return s;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s vectors.txt\n", argv[0]);
        return 2;
    }
    FILE *fp = fopen(argv[1], "r");
    if (fp == NULL) {
        perror(argv[1]);
        return 2;
    }

    unsigned long n_dec = 0, n_enc = 0, n_val = 0, bad = 0, malformed = 0, tol_only = 0;
    char          line[1024];
    unsigned long lineno = 0;

    while (fgets(line, sizeof line, fp) != NULL) {
        lineno++;
        char kind = line[0];
        if (kind == '\n' || kind == '\0') {
            continue;
        }
        unsigned start, len;
        char     order;
        int      sgn;
        char     fs[64], os[64];

        if (kind == 'D') {
            unsigned dlc;
            char     dhex[64], res[64];
            if (sscanf(line, "D %u %u %c %d %63s %63s %u %63s %63s", &start, &len, &order, &sgn,
                       fs, os, &dlc, dhex, res) != 9) {
                malformed++;
                continue;
            }
            can_frame_t f;
            memset(&f, 0, sizeof f);
            f.id = 0x123U;
            unsigned n = 0;
            if (parse_data(dhex, f.data, &n) != 0 || n != dlc) {
                malformed++;
                continue;
            }
            f.dlc                = (uint8_t)dlc;
            const can_signal_t s = make_signal(start, len, order, sgn, strtod(fs, NULL),
                                               strtod(os, NULL), 0.0, 0.0);
            double       got = 0.0;
            can_status_t st  = can_signal_decode(&f, &s, &got);
            n_dec++;
            if (strcmp(res, "NONE") == 0) {
                if (st != CAN_ERR_DLC_TOO_SHORT) {
                    bad++;
                    if (bad <= 10) printf("line %lu: expected DLC_TOO_SHORT, got %s\n", lineno, can_strerror(st));
                }
                continue;
            }
            const double want = strtod(res, NULL);
            if (st != CAN_OK) {
                bad++;
                if (bad <= 10) printf("line %lu: decode returned %s\n", lineno, can_strerror(st));
            } else if (got != want) {
                /* Large raw values: Python does exact integer math when factor/offset are
                 * integers, C uses doubles. Tolerate only 1 part in 2^52 and count it. */
                if (fabs(want) > 9007199254740992.0 && fabs(got - want) <= fabs(want) * 2.3e-16) {
                    tol_only++;
                } else {
                    bad++;
                    if (bad <= 10) printf("line %lu: decode got %a want %a\n", lineno, got, want);
                }
            }
        } else if (kind == 'E') {
            char mns[64], mxs[64], ps[64], res[64];
            if (sscanf(line, "E %u %u %c %d %63s %63s %63s %63s %63s %63s", &start, &len, &order,
                       &sgn, fs, os, mns, mxs, ps, res) != 10) {
                malformed++;
                continue;
            }
            const double mn = (strcmp(mns, "none") == 0) ? 0.0 : strtod(mns, NULL);
            const double mx = (strcmp(mxs, "none") == 0) ? 0.0 : strtod(mxs, NULL);
            can_signal_t s  = make_signal(start, len, order, sgn, strtod(fs, NULL),
                                          strtod(os, NULL), mn, mx);
            can_frame_t  f;
            memset(&f, 0, sizeof f);
            f.id  = 0x123U;
            f.dlc = 8;
            can_status_t st = can_signal_encode(&f, &s, strtod(ps, NULL));
            n_enc++;
            if (strcmp(res, "RANGE") == 0) {
                if (st != CAN_ERR_OUT_OF_RANGE) {
                    bad++;
                    if (bad <= 10) printf("line %lu: expected OUT_OF_RANGE, got %s\n", lineno, can_strerror(st));
                }
            } else {
                uint8_t want[8];
                unsigned n = 0;
                if (parse_data(res, want, &n) != 0 || n != 8U) {
                    malformed++;
                    continue;
                }
                if (st != CAN_OK || memcmp(want, f.data, 8) != 0) {
                    bad++;
                    if (bad <= 10) {
                        printf("line %lu: encode status %s, data ", lineno, can_strerror(st));
                        for (int i = 0; i < 8; i++) printf("%02x", f.data[i]);
                        printf(" want %s\n", res);
                    }
                }
            }
        } else if (kind == 'V') {
            char verdict[16];
            if (sscanf(line, "V %u %u %c %15s", &start, &len, &order, verdict) != 4) {
                malformed++;
                continue;
            }
            const can_signal_t s = make_signal(start, len, order, 0, 1.0, 0.0, 0.0, 0.0);
            const can_status_t st = can_signal_validate(&s);
            const int want_valid  = (strcmp(verdict, "VALID") == 0);
            n_val++;
            if ((st == CAN_OK) != (want_valid != 0)) {
                bad++;
                if (bad <= 10) {
                    printf("line %lu: layout %u|%u %c: cantools %s, libcan %s\n", lineno, start,
                           len, order, verdict, can_strerror(st));
                }
            }
        } else {
            malformed++;
        }
    }
    fclose(fp);

    printf("crosscheck: decode=%lu encode=%lu layout-validity=%lu mismatches=%lu malformed=%lu "
           "(decode matched only within 2^-52 relative: %lu)\n",
           n_dec, n_enc, n_val, bad, malformed, tol_only);
    return (bad == 0 && malformed == 0 && (n_dec + n_enc + n_val) > 0) ? 0 : 1;
}
