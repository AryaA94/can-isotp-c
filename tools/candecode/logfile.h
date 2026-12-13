/**
 * @file logfile.h
 * @brief Parse one line of a SocketCAN `candump -L` log:
 *        (1436509052.249713) can0 123#DEADBEEF
 * Standard ids use 3 hex digits, extended ids 8. `ID#R` (remote) and `ID##...`
 * (CAN FD) frames are recognised and skipped. Dots between data bytes are allowed.
 */
#ifndef CANDECODE_LOGFILE_H
#define CANDECODE_LOGFILE_H

#include <stddef.h>

#include "libcan/can.h"

#define LOG_TS_MAX 32U
#define LOG_IFACE_MAX 32U

typedef struct {
    char        timestamp[LOG_TS_MAX]; /* digits and '.', kept verbatim */
    char        iface[LOG_IFACE_MAX];
    can_frame_t frame;
} log_entry_t;

typedef enum {
    LOG_OK = 0,
    LOG_SKIP,       /**< blank line, comment, remote frame or CAN FD frame */
    LOG_SKIP_REMOTE,
    LOG_SKIP_FD,
    LOG_ERR_SYNTAX  /**< malformed line */
} log_status_t;

/** Parse a NUL-terminated line (trailing newline/CR allowed). Safe on any input. */
log_status_t log_parse_line(const char *line, log_entry_t *out);

#endif
