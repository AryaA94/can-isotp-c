/*
 * libFuzzer target for the DBC subset parser. For every database that parses,
 * decode a frame with each signal and check the parser's guarantees:
 * every accepted signal is valid and fits its message's dlc.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dbc.h"

#define CHECK(c) do { if (!(c)) abort(); } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    dbc_db_t   db;
    dbc_diag_t diag;
    if (dbc_parse((const char *)data, size, &db, &diag) == DBC_OK) {
        for (size_t i = 0; i < db.n_messages; i++) {
            const dbc_message_t *m = &db.messages[i];
            CHECK(m->name != NULL && m->dlc <= CAN_MAX_DLC);
            CHECK(dbc_find(&db, m->id, m->extended) != NULL);
            can_frame_t f;
            memset(&f, 0xA5, sizeof f);
            f.id       = m->id;
            f.extended = m->extended;
            f.fd       = false;
            f.brs      = false; /* every field set: the 0xA5 fill above is there to expose any that is not */
            f.dlc      = m->dlc;
            for (size_t k = 0; k < m->n_signals; k++) {
                const dbc_signal_t *s = &m->signals[k];
                CHECK(s->name != NULL && s->unit != NULL);
                CHECK(can_signal_validate(&s->sig) == CAN_OK);
                double v = 0.0;
                CHECK(can_signal_decode(&f, &s->sig, &v) == CAN_OK); /* fits its message */
            }
        }
        dbc_free(&db);
    } else {
        CHECK(db.n_messages == 0U && db.messages == NULL); /* failure leaves it empty */
        CHECK(diag.msg[sizeof diag.msg - 1U] == '\0');
    }
    return 0;
}
