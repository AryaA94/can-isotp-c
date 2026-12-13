/**
 * @file dbc.h
 * @brief Parser for a small DBC subset: BO_ (message) and SG_ (signal) lines.
 *
 * Host-side code: it allocates memory (the core library libcan does not).
 * Every other DBC line (VERSION, NS_, BU_, CM_, VAL_, BA_, ...) is ignored.
 * Vector's pseudo-message VECTOR__INDEPENDENT_SIG_MSG (signals that are on no frame) is skipped
 * together with its signals.
 * Not supported, reported as errors: multiplexed signals, float/double signals
 * (SIG_VALTYPE_ 1 or 2), messages with dlc > 8, duplicate message ids, signals that
 * do not fit their message.
 */
#ifndef CANDECODE_DBC_H
#define CANDECODE_DBC_H

#include <stddef.h>
#include <stdint.h>

#include "libcan/can.h"

typedef struct {
    char        *name;
    char        *unit;
    can_signal_t sig;
} dbc_signal_t;

typedef struct {
    uint32_t      id; /* identifier without the DBC extended-flag bit */
    bool          extended;
    char         *name;
    uint8_t       dlc;
    dbc_signal_t *signals;
    size_t        n_signals;
    size_t        cap_signals;
} dbc_message_t;

typedef struct {
    dbc_message_t *messages;
    size_t         n_messages;
    size_t         cap_messages;
} dbc_db_t;

typedef enum {
    DBC_OK = 0,
    DBC_ERR_NOMEM,
    DBC_ERR_SYNTAX,   /**< malformed BO_ / SG_ line */
    DBC_ERR_UNSUPPORTED, /**< valid DBC, but outside the supported subset */
    DBC_ERR_SEMANTIC  /**< e.g. signal does not fit message, duplicate id */
} dbc_status_t;

typedef struct {
    size_t line;      /**< 1-based line number of the problem, 0 if none */
    char   msg[128];  /**< short description */
} dbc_diag_t;

/** Initialise an empty database. */
void dbc_init(dbc_db_t *db);

/**
 * Parse `len` bytes of DBC text. On failure *db is left empty and `diag`
 * (optional) describes the first problem. Embedded NUL bytes end the line they
 * are on. Safe on arbitrary input.
 */
dbc_status_t dbc_parse(const char *text, size_t len, dbc_db_t *db, dbc_diag_t *diag);

/** Look up a message; returns NULL if absent. */
const dbc_message_t *dbc_find(const dbc_db_t *db, uint32_t id, bool extended);

/** Release everything dbc_parse allocated. Safe on an initialised/empty db. */
void dbc_free(dbc_db_t *db);

#endif
