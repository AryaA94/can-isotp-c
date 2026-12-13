/*
 * candecode: decode a SocketCAN log (candump -L format) with a DBC subset.
 *
 *   candecode [--csv] <file.dbc> <file.log | ->
 *
 * Default output is human readable; --csv prints one row per decoded signal with
 * the value written as %.17g so it round-trips exactly.
 * Summary counters go to stderr. Exit status: 0 ok, 1 DBC or I/O error, 2 usage.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dbc.h"
#include "logfile.h"

#define MAX_FILE_BYTES (64UL * 1024UL * 1024UL)

static char *read_all(FILE *fp, size_t *len_out)
{
    size_t cap = 4096, len = 0;
    char  *buf = malloc(cap);
    if (buf == NULL) {
        return NULL;
    }
    for (;;) {
        if (len == cap) {
            if (cap >= MAX_FILE_BYTES) {
                free(buf);
                return NULL;
            }
            cap *= 2U;
            char *p = realloc(buf, cap);
            if (p == NULL) {
                free(buf);
                return NULL;
            }
            buf = p;
        }
        const size_t got = fread(buf + len, 1, cap - len, fp);
        len += got;
        if (got == 0U) {
            break;
        }
    }
    if (ferror(fp)) {
        free(buf);
        return NULL;
    }
    *len_out = len;
    return buf;
}

static void print_csv_field(const char *s)
{
    if (strpbrk(s, ",\"\n\r") == NULL) {
        fputs(s, stdout);
        return;
    }
    putchar('"');
    for (; *s != '\0'; s++) {
        if (*s == '"') {
            putchar('"');
        }
        putchar(*s);
    }
    putchar('"');
}

typedef struct {
    unsigned long frames, decoded, unknown_id, skipped_remote, skipped_fd, malformed,
        signals_short_dlc, signals_decoded;
} stats_t;

int main(int argc, char **argv)
{
    int csv = 0;
    int argi  = 1;
    if (argi < argc && strcmp(argv[argi], "--csv") == 0) {
        csv = 1;
        argi++;
    }
    if (argc - argi != 2) {
        fprintf(stderr, "usage: %s [--csv] <file.dbc> <file.log | ->\n", argv[0]);
        return 2;
    }

    FILE *fd = fopen(argv[argi], "rb");
    if (fd == NULL) {
        perror(argv[argi]);
        return 1;
    }
    size_t dbc_len  = 0;
    char  *dbc_text = read_all(fd, &dbc_len);
    fclose(fd);
    if (dbc_text == NULL) {
        fprintf(stderr, "%s: cannot read file (too large or I/O error)\n", argv[argi]);
        return 1;
    }
    dbc_db_t   db;
    dbc_diag_t diag;
    if (dbc_parse(dbc_text, dbc_len, &db, &diag) != DBC_OK) {
        fprintf(stderr, "%s:%zu: %s\n", argv[argi], diag.line, diag.msg);
        free(dbc_text);
        return 1;
    }
    free(dbc_text);

    FILE *fl = (strcmp(argv[argi + 1], "-") == 0) ? stdin : fopen(argv[argi + 1], "rb");
    if (fl == NULL) {
        perror(argv[argi + 1]);
        dbc_free(&db);
        return 1;
    }

    if (csv) {
        puts("timestamp,interface,can_id,message,signal,value,unit");
    }

    stats_t stats;
    memset(&stats, 0, sizeof stats);
    char          line[4096];
    unsigned long lineno = 0;

    while (fgets(line, (int)sizeof line, fl) != NULL) {
        lineno++;
        if (strchr(line, '\n') == NULL && !feof(fl)) { /* line longer than the buffer */
            int ch;
            while ((ch = fgetc(fl)) != EOF && ch != '\n') {
            }
            stats.malformed++;
            fprintf(stderr, "line %lu: too long, skipped\n", lineno);
            continue;
        }
        log_entry_t e;
        switch (log_parse_line(line, &e)) {
        case LOG_SKIP:
            continue;
        case LOG_SKIP_REMOTE:
            stats.skipped_remote++;
            continue;
        case LOG_SKIP_FD:
            stats.skipped_fd++;
            continue;
        case LOG_ERR_SYNTAX:
            stats.malformed++;
            fprintf(stderr, "line %lu: malformed log line, skipped\n", lineno);
            continue;
        case LOG_OK:
            break;
        default:
            continue;
        }
        stats.frames++;
        const dbc_message_t *m = dbc_find(&db, e.frame.id, e.frame.extended);
        if (m == NULL) {
            stats.unknown_id++;
            continue;
        }
        stats.decoded++;
        if (!csv) {
            printf("(%s) %s 0x%X %s\n", e.timestamp, e.iface, (unsigned)e.frame.id, m->name);
        }
        for (size_t i = 0; i < m->n_signals; i++) {
            const dbc_signal_t *s = &m->signals[i];
            double              v = 0.0;
            const can_status_t  st = can_signal_decode(&e.frame, &s->sig, &v);
            if (st == CAN_ERR_DLC_TOO_SHORT) {
                stats.signals_short_dlc++; /* frame shorter than the signal needs */
                continue;
            }
            if (st != CAN_OK) {
                fprintf(stderr, "line %lu: %s: %s\n", lineno, s->name, can_strerror(st));
                continue;
            }
            stats.signals_decoded++;
            if (csv) {
                printf("%s,%s,0x%X,", e.timestamp, e.iface, (unsigned)e.frame.id);
                print_csv_field(m->name);
                putchar(',');
                print_csv_field(s->name);
                printf(",%.17g,", v);
                print_csv_field(s->unit);
                putchar('\n');
            } else {
                printf("    %s = %.12g %s\n", s->name, v, s->unit);
            }
        }
    }
    if (fl != stdin) {
        fclose(fl);
    }
    dbc_free(&db);

    fprintf(stderr,
            "frames=%lu decoded_frames=%lu signals=%lu unknown_id=%lu skipped_remote=%lu "
            "skipped_canfd=%lu malformed=%lu signals_skipped_short_dlc=%lu\n",
            stats.frames, stats.decoded, stats.signals_decoded, stats.unknown_id,
            stats.skipped_remote, stats.skipped_fd, stats.malformed, stats.signals_short_dlc);
    return 0;
}
