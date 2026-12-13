#include "dbc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DBC_EXTENDED_FLAG 0x80000000UL
#define DBC_INDEPENDENT_SIGNALS "VECTOR__INDEPENDENT_SIG_MSG"
#define DBC_MAX_LINE (1U << 20) /* refuse absurdly long lines (1 MiB) */

typedef struct {
    const char *p; /* cursor into a NUL-terminated line */
} cursor_t;

static void skip_ws(cursor_t *c)
{
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\r') {
        c->p++;
    }
}

/* Consume `ch` (after optional whitespace) if present. */
static bool accept(cursor_t *c, char ch)
{
    skip_ws(c);
    if (*c->p == ch) {
        c->p++;
        return true;
    }
    return false;
}

/* If the cursor is at `kw` followed by a space or tab, consume `kw` and return true. */
static bool keyword(cursor_t *c, const char *kw)
{
    size_t i = 0;
    while (kw[i] != '\0') {
        if (c->p[i] != kw[i]) {
            return false; /* stops at the first mismatch, never reads past a NUL */
        }
        i++;
    }
    if (c->p[i] != ' ' && c->p[i] != '\t') {
        return false;
    }
    c->p += i;
    return true;
}

/* Unsigned decimal with overflow check; max is inclusive. */
static bool parse_uint(cursor_t *c, uint64_t max, uint64_t *out)
{
    skip_ws(c);
    if (*c->p < '0' || *c->p > '9') {
        return false;
    }
    uint64_t v = 0;
    while (*c->p >= '0' && *c->p <= '9') {
        const uint64_t d = (uint64_t)(*c->p - '0');
        if (v > (UINT64_MAX - d) / 10U) { /* would overflow uint64_t */
            return false;
        }
        v = v * 10U + d;
        if (v > max) { /* digits only ever grow the value, so stop early */
            return false;
        }
        c->p++;
    }
    *out = v;
    return true;
}

/* Finite decimal number: only [0-9+-.eE] characters, so nan/inf/hex are refused. */
static bool parse_number(cursor_t *c, double *out)
{
    skip_ws(c);
    const char *start = c->p;
    const char *q     = start;
    while ((*q >= '0' && *q <= '9') || *q == '+' || *q == '-' || *q == '.' || *q == 'e' ||
           *q == 'E') {
        q++;
    }
    if (q == start || (size_t)(q - start) >= 64U) {
        return false;
    }
    char tmp[64];
    memcpy(tmp, start, (size_t)(q - start));
    tmp[q - start] = '\0';
    char  *end     = NULL;
    double v       = strtod(tmp, &end);
    if (end != &tmp[q - start] || !isfinite(v)) {
        return false;
    }
    *out = v;
    c->p = q;
    return true;
}

/* C identifier-ish name: [A-Za-z0-9_]+ ; returns a malloc'd copy. */
static bool parse_ident(cursor_t *c, char **out, dbc_status_t *err)
{
    skip_ws(c);
    const char *s = c->p;
    while ((*c->p >= 'A' && *c->p <= 'Z') || (*c->p >= 'a' && *c->p <= 'z') ||
           (*c->p >= '0' && *c->p <= '9') || *c->p == '_') {
        c->p++;
    }
    if (c->p == s) {
        return false;
    }
    const size_t n = (size_t)(c->p - s);
    char        *r = malloc(n + 1U);
    if (r == NULL) {
        *err = DBC_ERR_NOMEM;
        return false;
    }
    memcpy(r, s, n);
    r[n] = '\0';
    *out = r;
    return true;
}

/* Double-quoted string without escapes (DBC has none); returns a malloc'd copy. */
static bool parse_quoted(cursor_t *c, char **out, dbc_status_t *err)
{
    skip_ws(c);
    if (*c->p != '"') {
        return false;
    }
    const char *s = ++c->p;
    while (*c->p != '"' && *c->p != '\0') {
        c->p++;
    }
    if (*c->p != '"') {
        return false;
    }
    const size_t n = (size_t)(c->p - s);
    char        *r = malloc(n + 1U);
    if (r == NULL) {
        *err = DBC_ERR_NOMEM;
        return false;
    }
    memcpy(r, s, n);
    r[n] = '\0';
    c->p++;
    *out = r;
    return true;
}

void dbc_init(dbc_db_t *db)
{
    db->messages     = NULL;
    db->n_messages   = 0;
    db->cap_messages = 0;
}

static void free_message(dbc_message_t *m)
{
    for (size_t i = 0; i < m->n_signals; i++) {
        free(m->signals[i].name);
        free(m->signals[i].unit);
    }
    free(m->signals);
    free(m->name);
}

void dbc_free(dbc_db_t *db)
{
    if (db == NULL) {
        return;
    }
    for (size_t i = 0; i < db->n_messages; i++) {
        free_message(&db->messages[i]);
    }
    free(db->messages);
    dbc_init(db);
}

const dbc_message_t *dbc_find(const dbc_db_t *db, uint32_t id, bool extended)
{
    for (size_t i = 0; i < db->n_messages; i++) {
        if (db->messages[i].id == id && db->messages[i].extended == extended) {
            return &db->messages[i];
        }
    }
    return NULL;
}

static void set_diag(dbc_diag_t *d, size_t line, const char *msg)
{
    if (d != NULL) {
        d->line = line;
        (void)snprintf(d->msg, sizeof d->msg, "%s", msg);
    }
}

/* Append helpers with overflow-checked growth. */
static dbc_message_t *add_message(dbc_db_t *db)
{
    if (db->n_messages == db->cap_messages) {
        const size_t ncap = (db->cap_messages == 0U) ? 8U : db->cap_messages * 2U;
        if (ncap < db->cap_messages || ncap > SIZE_MAX / sizeof *db->messages) {
            return NULL;
        }
        dbc_message_t *p = realloc(db->messages, ncap * sizeof *db->messages);
        if (p == NULL) {
            return NULL;
        }
        db->messages     = p;
        db->cap_messages = ncap;
    }
    dbc_message_t *m = &db->messages[db->n_messages];
    memset(m, 0, sizeof *m);
    db->n_messages++;
    return m;
}

static dbc_signal_t *add_signal(dbc_message_t *m)
{
    if (m->n_signals == m->cap_signals) {
        const size_t ncap = (m->cap_signals == 0U) ? 4U : m->cap_signals * 2U;
        if (ncap < m->cap_signals || ncap > SIZE_MAX / sizeof *m->signals) {
            return NULL;
        }
        dbc_signal_t *p = realloc(m->signals, ncap * sizeof *m->signals);
        if (p == NULL) {
            return NULL;
        }
        m->signals     = p;
        m->cap_signals = ncap;
    }
    dbc_signal_t *s = &m->signals[m->n_signals];
    memset(s, 0, sizeof *s);
    m->n_signals++;
    return s;
}

/* BO_ <id> <name> : <dlc> <sender> */
static dbc_status_t parse_bo(cursor_t *c, dbc_db_t *db, dbc_diag_t *diag, size_t lineno,
                             bool *skip_signals)
{
    uint64_t     raw_id = 0, dlc = 0;
    char        *name   = NULL;
    char        *sender = NULL;
    dbc_status_t err    = DBC_ERR_SYNTAX;

    if (!parse_uint(c, 0xFFFFFFFFULL, &raw_id) || !parse_ident(c, &name, &err) ||
        !accept(c, ':') || !parse_uint(c, 1000U, &dlc) || !parse_ident(c, &sender, &err)) {
        free(name);
        free(sender);
        set_diag(diag, lineno, (err == DBC_ERR_NOMEM) ? "out of memory" : "malformed BO_ line");
        return err;
    }
    free(sender);

    /* Vector's pseudo-message for signals that are not on any frame: no CAN id, 0 bytes. It is
     * not a message, so add nothing and ignore the SG_ lines up to the next BO_ line. */
    if (strcmp(name, DBC_INDEPENDENT_SIGNALS) == 0) {
        free(name);
        *skip_signals = true;
        return DBC_OK;
    }

    const bool     ext = (raw_id & DBC_EXTENDED_FLAG) != 0U;
    const uint32_t id  = (uint32_t)(raw_id & ~(uint64_t)DBC_EXTENDED_FLAG);
    if (dlc > CAN_MAX_DLC) {
        free(name);
        set_diag(diag, lineno, "message dlc > 8 is not supported (classic CAN only)");
        return DBC_ERR_UNSUPPORTED;
    }
    if (id > (ext ? CAN_MAX_EXT_ID : CAN_MAX_STD_ID)) {
        free(name);
        set_diag(diag, lineno, "message id too large for its frame format");
        return DBC_ERR_SEMANTIC;
    }
    if (dbc_find(db, id, ext) != NULL) {
        free(name);
        set_diag(diag, lineno, "duplicate message id");
        return DBC_ERR_SEMANTIC;
    }
    dbc_message_t *m = add_message(db);
    if (m == NULL) {
        free(name);
        set_diag(diag, lineno, "out of memory");
        return DBC_ERR_NOMEM;
    }
    m->id       = id;
    m->extended = ext;
    m->name     = name;
    m->dlc      = (uint8_t)dlc;
    return DBC_OK;
}

/* SIG_VALTYPE_ <message id> <signal name> : <0|1|2> ;   (1 = IEEE float, 2 = IEEE double)
 * libcan decodes integers only, so a float or double signal is an error instead of being
 * silently read as an integer. Type 0, and lines that do not parse, are ignored. */
static dbc_status_t parse_valtype(cursor_t *c, dbc_diag_t *diag, size_t lineno)
{
    uint64_t     msg_id = 0, type = 0;
    char        *name   = NULL;
    dbc_status_t err    = DBC_ERR_SYNTAX;

    if (!parse_uint(c, 0xFFFFFFFFULL, &msg_id) || !parse_ident(c, &name, &err)) {
        if (err == DBC_ERR_NOMEM) {
            set_diag(diag, lineno, "out of memory");
            return err;
        }
        return DBC_OK;
    }
    free(name);
    if (!accept(c, ':') || !parse_uint(c, 1000U, &type)) {
        return DBC_OK;
    }
    if (type == 1U || type == 2U) {
        set_diag(diag, lineno, "float and double signals (SIG_VALTYPE_) are not supported");
        return DBC_ERR_UNSUPPORTED;
    }
    return DBC_OK;
}

/* SG_ <name> : <start>|<len>@<0|1><+|-> (<factor>,<offset>) [<min>|<max>] "<unit>" <receivers> */
static dbc_status_t parse_sg(cursor_t *c, dbc_db_t *db, dbc_diag_t *diag, size_t lineno)
{
    if (db->n_messages == 0U) {
        set_diag(diag, lineno, "SG_ line before any BO_ line");
        return DBC_ERR_SYNTAX;
    }
    dbc_message_t *msg = &db->messages[db->n_messages - 1U];

    char        *name = NULL, *unit = NULL;
    dbc_status_t err = DBC_ERR_SYNTAX;

    if (!parse_ident(c, &name, &err)) {
        set_diag(diag, lineno, (err == DBC_ERR_NOMEM) ? "out of memory" : "malformed SG_ line");
        return err;
    }
    skip_ws(c);
    if (*c->p != ':') { /* "M" or "m<N>" here means a multiplexed signal */
        free(name);
        set_diag(diag, lineno, "multiplexed signals are not supported");
        return DBC_ERR_UNSUPPORTED;
    }
    c->p++;

    uint64_t start = 0, length = 0, order = 0;
    double   factor = 0, offset = 0, mn = 0, mx = 0;
    bool     is_signed = false;

    bool ok = parse_uint(c, 65535U, &start) && accept(c, '|') && parse_uint(c, 65535U, &length) &&
              accept(c, '@') && parse_uint(c, 1U, &order);
    if (ok) {
        if (accept(c, '-')) {
            is_signed = true;
        } else {
            ok = accept(c, '+');
        }
    }
    ok = ok && accept(c, '(') && parse_number(c, &factor) && accept(c, ',') &&
         parse_number(c, &offset) && accept(c, ')') && accept(c, '[') && parse_number(c, &mn) &&
         accept(c, '|') && parse_number(c, &mx) && accept(c, ']') && parse_quoted(c, &unit, &err);
    if (!ok) {
        free(name);
        free(unit);
        set_diag(diag, lineno, (err == DBC_ERR_NOMEM) ? "out of memory" : "malformed SG_ line");
        return err;
    }

    can_signal_t sig;
    memset(&sig, 0, sizeof sig);
    sig.start_bit  = (uint16_t)start;
    sig.length     = (length > 255U) ? 255U : (uint8_t)length; /* >64 is rejected below */
    sig.byte_order = (order == 1U) ? CAN_BYTE_ORDER_INTEL : CAN_BYTE_ORDER_MOTOROLA;
    sig.is_signed  = is_signed;
    sig.factor     = factor;
    sig.offset     = offset;
    sig.min        = mn;
    sig.max        = mx;

    if (can_signal_validate(&sig) != CAN_OK) {
        free(name);
        free(unit);
        set_diag(diag, lineno, "invalid signal definition (length, start bit, factor or range)");
        return DBC_ERR_SEMANTIC;
    }
    /* Signal must fit inside the message's declared dlc. */
    can_frame_t probe;
    memset(&probe, 0, sizeof probe);
    probe.id  = 0;
    probe.dlc = msg->dlc;
    uint64_t bits;
    if (can_signal_get_raw(&probe, &sig, &bits) == CAN_ERR_DLC_TOO_SHORT) {
        free(name);
        free(unit);
        set_diag(diag, lineno, "signal does not fit in the message dlc");
        return DBC_ERR_SEMANTIC;
    }
    dbc_signal_t *s = add_signal(msg);
    if (s == NULL) {
        free(name);
        free(unit);
        set_diag(diag, lineno, "out of memory");
        return DBC_ERR_NOMEM;
    }
    s->name = name;
    s->unit = unit;
    s->sig  = sig;
    return DBC_OK;
}

dbc_status_t dbc_parse(const char *text, size_t len, dbc_db_t *db, dbc_diag_t *diag)
{
    if (db == NULL || (text == NULL && len != 0U)) {
        set_diag(diag, 0, "null argument");
        return DBC_ERR_SYNTAX;
    }
    dbc_init(db);
    set_diag(diag, 0, "");

    char        *line   = NULL;
    size_t       line_cap = 0;
    size_t       pos    = 0;
    size_t       lineno = 0;
    dbc_status_t st     = DBC_OK;
    bool         skip_signals = false; /* inside VECTOR__INDEPENDENT_SIG_MSG */

    while (pos < len && st == DBC_OK) {
        size_t end = pos;
        while (end < len && text[end] != '\n') {
            end++;
        }
        const size_t n = end - pos;
        lineno++;
        if (n > DBC_MAX_LINE) {
            set_diag(diag, lineno, "line too long");
            st = DBC_ERR_SYNTAX;
            break;
        }
        if (n + 1U > line_cap) {
            char *p = realloc(line, n + 1U);
            if (p == NULL) {
                set_diag(diag, lineno, "out of memory");
                st = DBC_ERR_NOMEM;
                break;
            }
            line     = p;
            line_cap = n + 1U;
        }
        memcpy(line, &text[pos], n);
        line[n] = '\0';
        pos     = end + 1U;

        cursor_t c = {line};
        skip_ws(&c);
        if (keyword(&c, "BO_")) {
            skip_signals = false;
            st           = parse_bo(&c, db, diag, lineno, &skip_signals);
        } else if (keyword(&c, "SG_")) {
            if (!skip_signals) {
                st = parse_sg(&c, db, diag, lineno);
            }
        } else if (keyword(&c, "SIG_VALTYPE_")) {
            st = parse_valtype(&c, diag, lineno);
        }
        /* any other line is ignored */
    }
    free(line);
    if (st != DBC_OK) {
        dbc_free(db);
    }
    return st;
}
