#include "logfile.h"

#include <string.h>

static int hexval(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

static const char *skip_blanks(const char *p)
{
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return p;
}

log_status_t log_parse_line(const char *line, log_entry_t *out)
{
    if (line == NULL || out == NULL) {
        return LOG_ERR_SYNTAX;
    }
    const char *p = skip_blanks(line);
    if (*p == '\0' || *p == '\n' || *p == '\r' || *p == '#') {
        return LOG_SKIP;
    }

    /* (timestamp) */
    if (*p != '(') {
        return LOG_ERR_SYNTAX;
    }
    p++;
    size_t n = 0;
    bool   dot = false;
    while ((*p >= '0' && *p <= '9') || (*p == '.' && !dot)) {
        if (*p == '.') {
            dot = true;
        }
        if (n + 1U >= LOG_TS_MAX) {
            return LOG_ERR_SYNTAX;
        }
        out->timestamp[n++] = *p++;
    }
    if (n == 0U || *p != ')') {
        return LOG_ERR_SYNTAX;
    }
    out->timestamp[n] = '\0';
    p++;

    /* interface name */
    p = skip_blanks(p);
    n = 0;
    while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
        if (n + 1U >= LOG_IFACE_MAX) {
            return LOG_ERR_SYNTAX;
        }
        out->iface[n++] = *p++;
    }
    if (n == 0U) {
        return LOG_ERR_SYNTAX;
    }
    out->iface[n] = '\0';

    /* identifier: exactly 3 (standard) or 8 (extended) hex digits */
    p = skip_blanks(p);
    uint32_t id     = 0;
    size_t   digits = 0;
    while (hexval(*p) >= 0) {
        if (digits >= 8U) {
            return LOG_ERR_SYNTAX;
        }
        id = (id << 4) | (uint32_t)hexval(*p);
        digits++;
        p++;
    }
    if (*p != '#' || (digits != 3U && digits != 8U)) {
        return LOG_ERR_SYNTAX;
    }
    p++;
    const bool ext = (digits == 8U);
    if (id > (ext ? CAN_MAX_EXT_ID : CAN_MAX_STD_ID)) {
        return LOG_ERR_SYNTAX;
    }

    if (*p == '#') {
        return LOG_SKIP_FD;
    }
    if (*p == 'R') {
        return LOG_SKIP_REMOTE;
    }

    /* data: hex byte pairs, optional '.' between bytes, at most 8 bytes */
    can_frame_t f;
    memset(&f, 0, sizeof f);
    f.id       = id;
    f.extended = ext;
    size_t nbytes = 0;
    while (hexval(*p) >= 0) {
        const int hi = hexval(*p);
        const int lo = hexval(p[1]);
        if (lo < 0 || nbytes >= CAN_MAX_DLC) {
            return LOG_ERR_SYNTAX;
        }
        f.data[nbytes++] = (uint8_t)((hi << 4) | lo);
        p += 2;
        if (*p == '.') {
            p++;
        }
    }
    p = skip_blanks(p);
    if (*p != '\0' && *p != '\n' && *p != '\r') {
        return LOG_ERR_SYNTAX; /* trailing garbage */
    }
    f.dlc      = (uint8_t)nbytes;
    out->frame = f;
    return LOG_OK;
}
