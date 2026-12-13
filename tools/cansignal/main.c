/*
 * cansignal: inspect one signal definition with libcan.
 *
 *   cansignal layout --start N --len N --order intel|motorola [--signed] [--ascii]
 *   cansignal decode <signal options> --data HEX
 *   cansignal encode <signal options> --value V [--data HEX]
 *
 * signal options: --start N --len N --order intel|motorola [--signed]
 *                 [--factor F] [--offset O] [--min M --max X]
 * Output is one line of JSON (layout --ascii prints a bit grid instead).
 * Exit status: 0 ok, 1 libcan returned an error, 2 bad command line.
 */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libcan/can.h"

typedef struct {
    can_signal_t sig;
    can_frame_t  frame;
    int          have_data, have_value, ascii;
    double       value;
} opts_t;

static int usage(void)
{
    fputs("usage: cansignal layout|decode|encode --start N --len N --order intel|motorola\n"
          "                 [--signed] [--factor F] [--offset O] [--min M --max X]\n"
          "                 [--data HEX] [--value V] [--ascii]\n",
          stderr);
    return 2;
}

static int parse_uint(const char *s, unsigned long max, unsigned long *out)
{
    char *end = NULL;
    if (s[0] < '0' || s[0] > '9') {
        return -1;
    }
    unsigned long v = strtoul(s, &end, 10);
    if (*end != '\0' || v > max) {
        return -1;
    }
    *out = v;
    return 0;
}

static int parse_double(const char *s, double *out)
{
    char *end = NULL;
    if (*s == '\0') {
        return -1;
    }
    double v = strtod(s, &end);
    if (*end != '\0' || !isfinite(v)) {
        return -1;
    }
    *out = v;
    return 0;
}

static int parse_hex_data(const char *s, can_frame_t *f)
{
    const size_t n = strlen(s);
    if (n % 2U != 0U || n > 16U) {
        return -1;
    }
    for (size_t i = 0; i < n / 2U; i++) {
        const char tmp[3] = {s[2U * i], s[2U * i + 1U], '\0'};
        char *end    = NULL;
        if (tmp[0] == '-' || tmp[0] == '+' || tmp[0] == ' ') {
            return -1;
        }
        unsigned long v = strtoul(tmp, &end, 16);
        if (*end != '\0') {
            return -1;
        }
        f->data[i] = (uint8_t)v;
    }
    f->dlc = (uint8_t)(n / 2U);
    return 0;
}

static int parse_opts(int argc, char **argv, opts_t *o)
{
    memset(o, 0, sizeof *o);
    o->sig.factor = 1.0;
    o->frame.id   = 0x123U;
    o->frame.dlc  = 8U;
    int have_start = 0, have_len = 0, have_order = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        unsigned long u;
        if (strcmp(a, "--signed") == 0) {
            o->sig.is_signed = true;
        } else if (strcmp(a, "--ascii") == 0) {
            o->ascii = 1;
        } else if (i + 1 < argc) {
            const char *v = argv[++i];
            if (strcmp(a, "--start") == 0) {
                if (parse_uint(v, 65535UL, &u) != 0) return -1;
                o->sig.start_bit = (uint16_t)u;
                have_start       = 1;
            } else if (strcmp(a, "--len") == 0) {
                if (parse_uint(v, 255UL, &u) != 0) return -1;
                o->sig.length = (uint8_t)u;
                have_len      = 1;
            } else if (strcmp(a, "--order") == 0) {
                if (strcmp(v, "intel") == 0) o->sig.byte_order = CAN_BYTE_ORDER_INTEL;
                else if (strcmp(v, "motorola") == 0) o->sig.byte_order = CAN_BYTE_ORDER_MOTOROLA;
                else return -1;
                have_order = 1;
            } else if (strcmp(a, "--factor") == 0) {
                if (parse_double(v, &o->sig.factor) != 0) return -1;
            } else if (strcmp(a, "--offset") == 0) {
                if (parse_double(v, &o->sig.offset) != 0) return -1;
            } else if (strcmp(a, "--min") == 0) {
                if (parse_double(v, &o->sig.min) != 0) return -1;
            } else if (strcmp(a, "--max") == 0) {
                if (parse_double(v, &o->sig.max) != 0) return -1;
            } else if (strcmp(a, "--value") == 0) {
                if (parse_double(v, &o->value) != 0) return -1;
                o->have_value = 1;
            } else if (strcmp(a, "--data") == 0) {
                if (parse_hex_data(v, &o->frame) != 0) return -1;
                o->have_data = 1;
            } else {
                return -1;
            }
        } else {
            return -1;
        }
    }
    return (have_start && have_len && have_order) ? 0 : -1;
}

static void print_bits_json(const can_signal_t *sig)
{
    uint16_t pos[CAN_SIGNAL_MAX_BITS];
    uint8_t  n = 0;
    if (can_signal_bit_positions(sig, pos, &n) != CAN_OK) {
        fputs("\"bits_lsb_first\":[]", stdout);
        return;
    }
    fputs("\"bits_lsb_first\":[", stdout);
    for (uint8_t k = 0; k < n; k++) {
        printf("%s%u", k ? "," : "", (unsigned)pos[k]);
    }
    fputs("]", stdout);
}

static int fail(can_status_t st)
{
    printf("{\"status\":\"error\",\"error\":\"%s\"}\n", can_strerror(st));
    return 1;
}

static void print_data_hex(const can_frame_t *f)
{
    for (unsigned i = 0; i < f->dlc; i++) {
        printf("%02x", f->data[i]);
    }
}

static int cmd_layout(const opts_t *o)
{
    uint16_t pos[CAN_SIGNAL_MAX_BITS];
    uint8_t  n  = 0;
    can_status_t st = can_signal_bit_positions(&o->sig, pos, &n);
    if (st != CAN_OK) {
        return fail(st);
    }
    if (!o->ascii) {
        printf("{\"status\":\"ok\",\"length\":%u,", (unsigned)n);
        print_bits_json(&o->sig);
        puts("}");
        return 0;
    }
    int sig_index[64];
    for (int i = 0; i < 64; i++) sig_index[i] = -1;
    for (uint8_t k = 0; k < n; k++) sig_index[pos[k]] = (int)k;
    printf("start=%u length=%u order=%s  (number = bit weight, %u is the MSB)\n",
           (unsigned)o->sig.start_bit, (unsigned)o->sig.length,
           o->sig.byte_order == CAN_BYTE_ORDER_INTEL ? "intel" : "motorola", (unsigned)(n - 1U));
    puts("         bit7 bit6 bit5 bit4 bit3 bit2 bit1 bit0");
    for (int byte = 0; byte < 8; byte++) {
        printf("byte %d: ", byte);
        for (int bit = 7; bit >= 0; bit--) {
            const int k = sig_index[byte * 8 + bit];
            if (k < 0) printf("   . ");
            else printf(" %3d ", k);
        }
        putchar('\n');
    }
    return 0;
}

static int cmd_decode(const opts_t *o)
{
    if (!o->have_data) {
        return usage();
    }
    uint64_t     bits = 0;
    double       phys = 0.0;
    can_status_t st   = can_signal_get_raw(&o->frame, &o->sig, &bits);
    if (st != CAN_OK) {
        return fail(st);
    }
    st = can_signal_decode(&o->frame, &o->sig, &phys);
    if (st != CAN_OK) {
        return fail(st);
    }
    char raw_text[32];
    if (o->sig.is_signed && ((bits >> (o->sig.length - 1U)) & 1U) != 0U) {
        const uint64_t mask = (o->sig.length >= 64U) ? UINT64_MAX : ((UINT64_C(1) << o->sig.length) - 1U);
        (void)snprintf(raw_text, sizeof raw_text, "-%" PRIu64, ((~bits) + 1U) & mask);
    } else {
        (void)snprintf(raw_text, sizeof raw_text, "%" PRIu64, bits);
    }
    printf("{\"status\":\"ok\",\"raw\":%s,\"raw_bits\":%" PRIu64 ",\"physical\":%.17g,", raw_text, bits, phys);
    print_bits_json(&o->sig);
    puts("}");
    return 0;
}

static int cmd_encode(const opts_t *o)
{
    if (!o->have_value) {
        return usage();
    }
    can_frame_t  f  = o->frame;
    can_status_t st = can_signal_encode(&f, &o->sig, o->value);
    if (st != CAN_OK) {
        return fail(st);
    }
    fputs("{\"status\":\"ok\",\"data\":\"", stdout);
    print_data_hex(&f);
    fputs("\",", stdout);
    print_bits_json(&o->sig);
    puts("}");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        return usage();
    }
    opts_t o;
    if (parse_opts(argc - 2, argv + 2, &o) != 0) {
        return usage();
    }
    if (strcmp(argv[1], "layout") == 0) return cmd_layout(&o);
    if (strcmp(argv[1], "decode") == 0) return cmd_decode(&o);
    if (strcmp(argv[1], "encode") == 0) return cmd_encode(&o);
    return usage();
}
