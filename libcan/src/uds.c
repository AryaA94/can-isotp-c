#include "libcan/uds.h"

#include <string.h>

#define UDS_MAX_RESPONSE 4095U /* this simulation caps a reply at 4095 bytes (the 12-bit ISO-TP length) */
#define UDS_MAX_DID_DATA (UDS_MAX_RESPONSE - 3U)

const char *uds_strerror(uds_status_t status)
{
    switch (status) {
    case UDS_OK: return "ok";
    case UDS_ERR_NULL_ARG: return "null argument";
    case UDS_ERR_INVALID_CONFIG: return "invalid ECU configuration";
    case UDS_ERR_INVALID_LENGTH: return "empty request";
    case UDS_ERR_TRANSPORT: return "ISO-TP transport error";
    default: return "unknown status";
    }
}

uds_status_t uds_ecu_init(uds_ecu_t *ecu, const uds_did_t *dids, uint16_t n_dids, uint8_t *req,
                          uint16_t req_cap, uint8_t *resp, uint16_t resp_cap)
{
    if (ecu == NULL || req == NULL || resp == NULL || (n_dids > 0U && dids == NULL)) {
        return UDS_ERR_NULL_ARG;
    }
    if (req_cap == 0U || resp_cap < 3U || resp_cap > UDS_MAX_RESPONSE) {
        return UDS_ERR_INVALID_CONFIG;
    }
    for (uint16_t i = 0; i < n_dids; i++) {
        if (dids[i].data == NULL || dids[i].len == 0U || dids[i].len > UDS_MAX_DID_DATA) {
            return UDS_ERR_INVALID_CONFIG;
        }
        for (uint16_t j = 0; j < i; j++) {
            if (dids[j].did == dids[i].did) {
                return UDS_ERR_INVALID_CONFIG;
            }
        }
    }
    ecu->dids           = dids;
    ecu->n_dids         = n_dids;
    ecu->req            = req;
    ecu->req_cap        = req_cap;
    ecu->resp           = resp;
    ecu->resp_cap       = resp_cap;
    ecu->n_requests     = 0;
    ecu->n_negative     = 0;
    ecu->last_transport = ISOTP_OK;
    return UDS_OK;
}

static const uds_did_t *find_did(const uds_ecu_t *ecu, uint16_t did)
{
    for (uint16_t i = 0; i < ecu->n_dids; i++) {
        if (ecu->dids[i].did == did) {
            return &ecu->dids[i];
        }
    }
    return NULL;
}

static uint16_t did_at(const uint8_t *req, uint16_t idx)
{
    return (uint16_t)(((uint16_t)req[1U + 2U * idx] << 8) | req[2U + 2U * idx]);
}

static void negative(const uds_ecu_t *ecu, uint8_t sid, uint8_t nrc, uint16_t *resp_len)
{
    ecu->resp[0] = UDS_NEGATIVE_RESPONSE_SID;
    ecu->resp[1] = sid;
    ecu->resp[2] = nrc;
    *resp_len    = 3U;
}

uds_status_t uds_handle_request(const uds_ecu_t *ecu, const uint8_t *req, uint16_t req_len,
                                uint16_t *resp_len)
{
    if (ecu == NULL || req == NULL || resp_len == NULL) {
        return UDS_ERR_NULL_ARG;
    }
    if (req_len == 0U) {
        return UDS_ERR_INVALID_LENGTH;
    }
    const uint8_t sid = req[0];
    if (sid != UDS_SID_READ_DATA_BY_ID) {
        negative(ecu, sid, UDS_NRC_SERVICE_NOT_SUPPORTED, resp_len);
        return UDS_OK;
    }
    /* service id + at least one whole 2-byte DID: length must be odd and >= 3 */
    if (req_len < 3U || (req_len % 2U) == 0U) {
        negative(ecu, sid, UDS_NRC_INCORRECT_LENGTH, resp_len);
        return UDS_OK;
    }
    const uint16_t n = (uint16_t)((req_len - 1U) / 2U);

    /* pass 1: every DID must exist, and the whole reply must fit; nothing is written yet */
    uint32_t total = 1U;
    for (uint16_t i = 0; i < n; i++) {
        const uds_did_t *d = find_did(ecu, did_at(req, i));
        if (d == NULL) {
            negative(ecu, sid, UDS_NRC_REQUEST_OUT_OF_RANGE, resp_len);
            return UDS_OK;
        }
        total += 2U + d->len;
    }
    if (total > ecu->resp_cap) {
        negative(ecu, sid, UDS_NRC_RESPONSE_TOO_LONG, resp_len);
        return UDS_OK;
    }

    /* pass 2: build the reply in request order */
    uint16_t pos     = 0;
    ecu->resp[pos++] = (uint8_t)(UDS_SID_READ_DATA_BY_ID + UDS_POSITIVE_RESPONSE_OFFSET);
    for (uint16_t i = 0; i < n; i++) {
        const uint16_t   did = did_at(req, i);
        const uds_did_t *d   = find_did(ecu, did);
        if (d == NULL) { /* cannot happen after pass 1; keeps the copy provably in bounds */
            negative(ecu, sid, UDS_NRC_REQUEST_OUT_OF_RANGE, resp_len);
            return UDS_OK;
        }
        ecu->resp[pos++] = (uint8_t)(did >> 8);
        ecu->resp[pos++] = (uint8_t)(did & 0xFFU);
        memcpy(&ecu->resp[pos], d->data, d->len);
        pos = (uint16_t)(pos + d->len);
    }
    *resp_len = pos;
    return UDS_OK;
}

uds_status_t uds_ecu_service(uds_ecu_t *ecu, isotp_link_t *link, uint32_t now_ms, bool *handled)
{
    if (ecu == NULL || link == NULL || handled == NULL) {
        return UDS_ERR_NULL_ARG;
    }
    *handled = false;
    if (ecu->req_cap < link->rx_cap) {
        return UDS_ERR_INVALID_CONFIG; /* a request could arrive that isotp_receive() cannot copy */
    }
    if (!isotp_rx_ready(link) || isotp_tx_busy(link)) {
        return UDS_OK; /* nothing to do yet; a waiting request stays queued in the link */
    }
    uint32_t       got     = 0;
    isotp_status_t st      = isotp_receive(link, ecu->req, ecu->req_cap, &got);
    if (st != ISOTP_OK) {
        ecu->last_transport = st;
        return UDS_ERR_TRANSPORT;
    }
    uint16_t     resp_len = 0;
    /* got <= req_cap, a uint16_t, because isotp_receive() copies at most req_cap bytes */
    uds_status_t us       = uds_handle_request(ecu, ecu->req, (uint16_t)got, &resp_len);
    if (us != UDS_OK) {
        return us;
    }
    st = isotp_send(link, ecu->resp, resp_len, now_ms);
    if (st != ISOTP_OK) {
        ecu->last_transport = st;
        return UDS_ERR_TRANSPORT;
    }
    ecu->n_requests++;
    if (ecu->resp[0] == UDS_NEGATIVE_RESPONSE_SID) {
        ecu->n_negative++;
    }
    *handled = true;
    return UDS_OK;
}
