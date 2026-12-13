/**
 * @file uds.h
 * @brief Simulated UDS server (ECU) answering service 0x22, ReadDataByIdentifier.
 *
 * This is a teaching/simulation model, not a production diagnostic stack. It answers
 * exactly one service and holds a fixed table of read-only data identifiers (DIDs).
 *
 * Message format (carried over ISO-TP, see isotp.h):
 *   request          22 <DID hi> <DID lo> [<DID hi> <DID lo> ...]
 *   positive reply   62 <DID hi> <DID lo> <data...> [<DID hi> <DID lo> <data...> ...]
 *   negative reply   7F <request service id> <NRC>
 *
 * Negative response codes (NRC) produced here, checked in this order:
 *   0x11 serviceNotSupported                  the service id is not 0x22
 *   0x13 incorrectMessageLengthOrInvalidFormat fewer than one DID, or a half DID
 *   0x31 requestOutOfRange                    some DID is not in the table
 *   0x14 responseTooLong                      the reply would not fit the response buffer
 *
 * Simplifications (so they are not claimed to follow ISO 14229-1 in every detail):
 *   - every unknown DID is answered with 0x31, with no session or security model;
 *   - the check order above is my own choice, not taken from the standard;
 *   - a request is rejected as a whole: no partial replies;
 *   - no 0x10/0x3E/0x27 services, no suppress-positive-response bit, no 0x78 "pending".
 *
 * Like the rest of libcan: no malloc, no recursion, caller-supplied buffers, every
 * function returns a status. All data in the example tables is synthetic.
 */
#ifndef LIBCAN_UDS_H
#define LIBCAN_UDS_H

#include "libcan/isotp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UDS_SID_READ_DATA_BY_ID 0x22U
#define UDS_POSITIVE_RESPONSE_OFFSET 0x40U
#define UDS_NEGATIVE_RESPONSE_SID 0x7FU

#define UDS_NRC_SERVICE_NOT_SUPPORTED 0x11U
#define UDS_NRC_INCORRECT_LENGTH 0x13U
#define UDS_NRC_RESPONSE_TOO_LONG 0x14U
#define UDS_NRC_REQUEST_OUT_OF_RANGE 0x31U

typedef enum {
    UDS_OK = 0,
    UDS_ERR_NULL_ARG,
    UDS_ERR_INVALID_CONFIG, /**< bad table or buffer sizes, or request buffer smaller than the link's */
    UDS_ERR_INVALID_LENGTH, /**< empty request (cannot come from ISO-TP) */
    UDS_ERR_TRANSPORT       /**< isotp_receive()/isotp_send() failed; see ecu->last_transport */
} uds_status_t;

/** One read-only data identifier. `data` is not copied and must stay valid. */
typedef struct {
    const uint8_t *data;
    uint16_t       did;
    uint16_t       len; /**< 1..4092 (a reply is 1 + 2 + len bytes; this simulation caps a reply at 4095) */
} uds_did_t;

typedef struct {
    const uds_did_t *dids;
    uint16_t         n_dids;
    uint8_t         *req; /**< buffer a received request is copied into */
    uint16_t         req_cap;
    uint8_t         *resp; /**< buffer the reply is built in; also what isotp_send() reads from */
    uint16_t         resp_cap;
    uint32_t         n_requests, n_negative; /**< counters, updated by uds_ecu_service() */
    isotp_status_t   last_transport;         /**< last failing ISO-TP status, if any */
} uds_ecu_t;

const char *uds_strerror(uds_status_t status);

/**
 * Validate the table and buffers and fill `ecu`.
 * Rejects: NULL pointers, n_dids > 0 with a NULL table, a DID with NULL data or len 0 or
 * len > 4092, duplicate DIDs, req_cap == 0, resp_cap < 3 or > 4095.
 */
uds_status_t uds_ecu_init(uds_ecu_t *ecu, const uds_did_t *dids, uint16_t n_dids, uint8_t *req,
                          uint16_t req_cap, uint8_t *resp, uint16_t resp_cap);

/**
 * Turn one request into one reply, written to ecu->resp. *resp_len is 1..resp_cap.
 * Protocol problems are NOT errors here: they become negative replies (7F 22 NRC).
 * Errors: NULL_ARG, INVALID_LENGTH (req_len == 0). On error *resp_len is left unchanged.
 */
uds_status_t uds_handle_request(const uds_ecu_t *ecu, const uint8_t *req, uint16_t req_len,
                                uint16_t *resp_len);

/**
 * Serve one request through an ISO-TP link, if one is waiting and the link is free to
 * answer: receives it, builds the reply, starts isotp_send() from ecu->resp. Call it
 * regularly (after isotp_on_frame / isotp_poll). *handled tells whether a request was served.
 * Requires ecu->req_cap >= the link's receive capacity, otherwise INVALID_CONFIG.
 */
uds_status_t uds_ecu_service(uds_ecu_t *ecu, isotp_link_t *link, uint32_t now_ms, bool *handled);

#ifdef __cplusplus
}
#endif

#endif /* LIBCAN_UDS_H */
