/* libFuzzer target for the SocketCAN log line parser. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "logfile.h"

#define CHECK(c) do { if (!(c)) abort(); } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *line = malloc(size + 1U); /* the parser needs a NUL-terminated string */
    if (line == NULL) {
        return 0;
    }
    memcpy(line, data, size);
    line[size] = '\0';

    log_entry_t e;
    memset(&e, 0, sizeof e);
    if (log_parse_line(line, &e) == LOG_OK) {
        CHECK(can_frame_validate(&e.frame) == CAN_OK);
        CHECK(strlen(e.timestamp) < LOG_TS_MAX && strlen(e.iface) < LOG_IFACE_MAX);
        CHECK(e.timestamp[0] != '\0' && e.iface[0] != '\0');
    }
    free(line);
    return 0;
}
