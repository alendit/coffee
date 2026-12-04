#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "nimble/nimble_npl.h"
#include "os/os_mbuf.h"
#include "os/os_mempool.h"

/* The dispatcher, ATT server handlers and command builder are included from
 * pinned NimBLE sources; the ATT client and GATT client are compiled as
 * separate pinned sources. Only unrelated handlers and lower host/UUID/mbuf
 * transport boundaries are stubbed so this runs without ESP hardware.
 */

struct os_mbuf;
static int att_test_unhandled(uint16_t conn_handle, uint16_t cid,
                              struct os_mbuf **om);

#define ble_att_clt_rx_error att_test_unhandled
#define ble_att_clt_rx_mtu att_test_unhandled
#define ble_att_clt_rx_find_info att_test_unhandled
#define ble_att_clt_rx_find_type_value att_test_unhandled
#define ble_att_clt_rx_read_type att_test_unhandled
#define ble_att_clt_rx_read att_test_unhandled
#define ble_att_clt_rx_read_blob att_test_unhandled
#define ble_att_clt_rx_read_mult att_test_unhandled
#define ble_att_clt_rx_read_mult_var att_test_unhandled
#define ble_att_clt_rx_read_group_type att_test_unhandled
#define ble_att_clt_rx_write att_test_unhandled
#define ble_att_clt_rx_prep_write att_test_unhandled
#define ble_att_clt_rx_exec_write att_test_unhandled
#define ble_att_clt_rx_indicate att_test_unhandled
#define ble_att_svr_rx_find_info att_test_unhandled
#define ble_att_svr_rx_find_type_value att_test_unhandled
#define ble_att_svr_rx_read_type att_test_unhandled
#define ble_att_svr_rx_read att_test_unhandled
#define ble_att_svr_rx_read_blob att_test_unhandled
#define ble_att_svr_rx_read_mult att_test_unhandled
#define ble_att_svr_rx_read_mult_var att_test_unhandled
#define ble_att_svr_rx_write att_test_unhandled
#define ble_att_svr_rx_prep_write att_test_unhandled
#define ble_att_svr_rx_exec_write att_test_unhandled
#define ble_att_svr_rx_indicate att_test_unhandled
#define ble_att_svr_rx_notify_multi att_test_unhandled
#define ble_att_svr_rx_notify att_test_unhandled
#define ble_att_svr_rx_write_no_rsp att_test_unhandled
#define ble_att_svr_rx_signed_write att_test_unhandled

#include NIMBLE_ATT_DISPATCH_SOURCE

#undef ble_att_clt_rx_error
#undef ble_att_clt_rx_mtu
#undef ble_att_clt_rx_find_info
#undef ble_att_clt_rx_find_type_value
#undef ble_att_clt_rx_read_type
#undef ble_att_clt_rx_read
#undef ble_att_clt_rx_read_blob
#undef ble_att_clt_rx_read_mult
#undef ble_att_clt_rx_read_mult_var
#undef ble_att_clt_rx_read_group_type
#undef ble_att_clt_rx_write
#undef ble_att_clt_rx_prep_write
#undef ble_att_clt_rx_exec_write
#undef ble_att_clt_rx_indicate
#undef ble_att_svr_rx_find_info
#undef ble_att_svr_rx_find_type_value
#undef ble_att_svr_rx_read_type
#undef ble_att_svr_rx_read
#undef ble_att_svr_rx_read_blob
#undef ble_att_svr_rx_read_mult
#undef ble_att_svr_rx_read_mult_var
#undef ble_att_svr_rx_write
#undef ble_att_svr_rx_prep_write
#undef ble_att_svr_rx_exec_write
#undef ble_att_svr_rx_indicate
#undef ble_att_svr_rx_notify_multi
#undef ble_att_svr_rx_notify
#undef ble_att_svr_rx_write_no_rsp
#undef ble_att_svr_rx_signed_write

#include "ble_hs_priv.h"
#include "ble_hs_conn_priv.h"
#include "ble_hs_mbuf_priv.h"
#include "ble_att_cmd_priv.h"
#include "ble_att_priv.h"
#include "ble_gap_priv.h"
#include "ble_l2cap_priv.h"
#include "host/ble_store.h"
#include "ble_uuid_priv.h"
#include "os/endian.h"

#ifndef TEST_NIMBLE_GATTS
#error "TEST_NIMBLE_GATTS must select the ATT server build variant"
#endif

typedef struct {
    struct os_mbuf om;
    struct os_mbuf_pkthdr pkthdr;
    uint8_t data[64];
} att_test_mbuf_t;

static struct ble_hs_conn test_conn;
static struct ble_l2cap_chan test_chan;
static struct os_mbuf *current_request;
static struct os_mbuf *original_request;
static uint8_t transmitted[32];
static size_t transmitted_length;
static unsigned transmit_count;
static unsigned freed_count;
static unsigned gattc_mtu_callback_count;
static void *gattc_proc_memory;
static uint32_t gattc_proc_block_size;
static bool gattc_proc_available;

struct ble_hs_cfg ble_hs_cfg;

static struct os_mbuf_pkthdr *test_pkthdr(struct os_mbuf *om) {
    return (struct os_mbuf_pkthdr *)((uint8_t *)&om->om_data + sizeof(*om));
}

static att_test_mbuf_t *test_mbuf_new(const uint8_t *data, size_t length) {
    att_test_mbuf_t *buffer = calloc(1, sizeof(*buffer));
    assert(buffer != NULL);
    buffer->om.om_pkthdr_len = sizeof(buffer->pkthdr);
    buffer->om.om_data = buffer->data;
    buffer->om.om_len = (uint16_t)length;
    test_pkthdr(&buffer->om)->omp_len = (uint16_t)length;
    if (length != 0) memcpy(buffer->data, data, length);
    return buffer;
}

static void test_mbuf_init(att_test_mbuf_t *buffer, const uint8_t *data,
                           size_t length) {
    memset(buffer, 0, sizeof(*buffer));
    buffer->om.om_pkthdr_len = sizeof(buffer->pkthdr);
    buffer->om.om_data = buffer->data;
    buffer->om.om_len = (uint16_t)length;
    test_pkthdr(&buffer->om)->omp_len = (uint16_t)length;
    if (length != 0) memcpy(buffer->data, data, length);
}

static int gattc_mtu_callback(uint16_t conn_handle,
        const struct ble_gatt_error *error, uint16_t mtu, void *argument) {
    (void)conn_handle;
    (void)error;
    (void)mtu;
    (void)argument;
    gattc_mtu_callback_count++;
    return 0;
}

static int att_test_unhandled(uint16_t conn_handle, uint16_t cid,
                             struct os_mbuf **om) {
    (void)conn_handle;
    (void)cid;
    (void)om;
    return BLE_HS_ENOTSUP;
}

static int dispatch_pdu(const uint8_t *pdu, size_t length) {
    att_test_mbuf_t request;
    test_mbuf_init(&request, pdu, length);
    current_request = &request.om;
    original_request = &request.om;
    transmitted_length = 0;
    transmit_count = 0;
    freed_count = 0;
    return ble_att_rx_extended(1, BLE_L2CAP_CID_ATT, &current_request);
}

#if !TEST_NIMBLE_GATTS
static void test_server_off_is_silent(uint8_t opcode) {
    int result;
    const uint8_t mtu_request[] = {0x02, 0xf7, 0x00};
    const uint8_t group_request[] = {0x10, 0x01, 0x00, 0xff,
                                     0xff, 0x00, 0x28};
    if (opcode == 0x02) {
        result = dispatch_pdu(mtu_request, sizeof(mtu_request));
    } else {
        result = dispatch_pdu(group_request, sizeof(group_request));
    }
    assert(result == BLE_HS_ENOTSUP);
    assert(transmit_count == 0);
    assert(freed_count == 1);
}
#endif

#if TEST_NIMBLE_GATTS
static void test_server_on_replies_to_peer_att(void) {
    const uint8_t mtu_request[] = {0x02, 0xf7, 0x00};
    const uint8_t group_request[] = {0x10, 0x01, 0x00, 0xff,
                                     0xff, 0x00, 0x28};
    int result;

    assert(ble_att_svr_init() == 0);
    assert(ble_att_set_preferred_mtu(256) == 0);
    test_chan.conn_handle = 1;
    test_chan.scid = BLE_L2CAP_CID_ATT;
    test_chan.dcid = BLE_L2CAP_CID_ATT;
    test_chan.my_mtu = 256;
    test_chan.peer_mtu = BLE_ATT_MTU_DFLT;

    result = dispatch_pdu(mtu_request, sizeof(mtu_request));
    assert(result == 0);
    assert(transmit_count == 1);
    assert(transmitted_length == 3);
    assert(transmitted[0] == BLE_ATT_OP_MTU_RSP);
    assert(transmitted[1] == 0x00 && transmitted[2] == 0x01);
    assert(ble_att_mtu(1) == 247);
    unsigned server_reply_count = transmit_count;
    assert(ble_gattc_init() == 0);
    result = ble_gattc_exchange_mtu(1, gattc_mtu_callback, NULL);
    assert(result == BLE_HS_EALREADY);
    assert(transmit_count == server_reply_count);
    assert(gattc_mtu_callback_count == 0);

    result = dispatch_pdu(group_request, sizeof(group_request));
    assert(result != 0);
    assert(transmit_count == 1);
    assert(transmitted_length == 5);
    assert(transmitted[0] == BLE_ATT_OP_ERROR_RSP);
    assert(transmitted[1] == BLE_ATT_OP_READ_GROUP_TYPE_REQ);
    assert(transmitted[2] == 0x01 && transmitted[3] == 0x00);
    assert(transmitted[4] == BLE_ATT_ERR_ATTR_NOT_FOUND);
    printf("GATTS=on peer MTU %02x%02x%02x negotiated 247; "
           "client exchange returns EALREADY without callback; group error "
           "%02x%02x%02x%02x%02x passed\n",
           0x03, 0x00, 0x01, 0x01, 0x10, 0x01, 0x00, 0x0a);
}
#endif

int main(void) {
    test_conn.bhc_handle = 1;
    test_chan.my_mtu = 256;
    test_chan.peer_mtu = BLE_ATT_MTU_DFLT;
#if TEST_NIMBLE_GATTS
    test_server_on_replies_to_peer_att();
#else
    test_server_off_is_silent(0x02);
    test_server_off_is_silent(0x10);
    puts("GATTS=off MTU/group requests return 8 with no TX");
#endif
    return 0;
}

#undef os_mbuf_copydata
#undef os_mbuf_adj
#undef os_mbuf_pullup
#undef os_mbuf_free_chain

int os_mbuf_copydata(const struct os_mbuf *om, int offset, int length,
                     void *destination) {
    if (offset < 0 || length < 0 || offset + length > om->om_len) return -1;
    memcpy(destination, om->om_data + offset, (size_t)length);
    return 0;
}

int r_os_mbuf_copydata(const struct os_mbuf *om, int offset, int length,
                       void *destination) {
    return os_mbuf_copydata(om, offset, length, destination);
}

void os_mbuf_adj(struct os_mbuf *om, int length) {
    if (length < 0) return;
    if (length > om->om_len) length = om->om_len;
    om->om_data += length;
    om->om_len -= (uint16_t)length;
    test_pkthdr(om)->omp_len -= (uint16_t)length;
}

void r_os_mbuf_adj(struct os_mbuf *om, int length) {
    os_mbuf_adj(om, length);
}

struct os_mbuf *os_mbuf_pullup(struct os_mbuf *om, uint16_t length) {
    return om->om_len >= length ? om : NULL;
}

struct os_mbuf *r_os_mbuf_pullup(struct os_mbuf *om, uint16_t length) {
    return os_mbuf_pullup(om, length);
}

int os_mbuf_free_chain(struct os_mbuf *om) {
    freed_count++;
    if (om != NULL && om != original_request) free((att_test_mbuf_t *)om);
    return 0;
}

int r_os_mbuf_free_chain(struct os_mbuf *om) {
    return os_mbuf_free_chain(om);
}

struct os_mbuf *ble_hs_mbuf_l2cap_pkt(void) {
    return &test_mbuf_new(NULL, 0)->om;
}

int ble_att_tx(uint16_t conn_handle, uint16_t cid, struct os_mbuf *om) {
    (void)conn_handle;
    (void)cid;
    assert(OS_MBUF_PKTLEN(om) <= sizeof(transmitted));
    transmitted_length = OS_MBUF_PKTLEN(om);
    memcpy(transmitted, om->om_data, transmitted_length);
    transmit_count++;
    if (om != original_request) free((att_test_mbuf_t *)om);
    return 0;
}

int ble_att_tx_with_conn(struct ble_hs_conn *conn, struct ble_l2cap_chan *chan,
                         struct os_mbuf *om) {
    (void)conn;
    (void)chan;
    (void)om;
    return 0;
}

int ble_hs_misc_conn_chan_find(uint16_t conn_handle, uint16_t cid,
                               struct ble_hs_conn **conn,
                               struct ble_l2cap_chan **chan) {
    if (conn_handle != 1 || cid != BLE_L2CAP_CID_ATT) return BLE_HS_ENOTCONN;
    if (conn != NULL) *conn = &test_conn;
    if (chan != NULL) *chan = &test_chan;
    return 0;
}

int ble_hs_misc_conn_chan_find_reqd(uint16_t conn_handle, uint16_t cid,
                                    struct ble_hs_conn **conn,
                                    struct ble_l2cap_chan **chan) {
    return ble_hs_misc_conn_chan_find(conn_handle, cid, conn, chan);
}

struct ble_hs_conn *ble_hs_conn_find(uint16_t conn_handle) {
    return conn_handle == 1 ? &test_conn : NULL;
}

struct ble_hs_conn *ble_hs_conn_find_assert(uint16_t conn_handle) {
    assert(conn_handle == 1);
    return &test_conn;
}

void ble_hs_conn_addrs(const struct ble_hs_conn *conn,
                       struct ble_hs_conn_addrs *addrs) {
    (void)conn;
    memset(addrs, 0, sizeof(*addrs));
}

int ble_hs_mbuf_pullup_base(struct os_mbuf **om, int base_length) {
    return *om != NULL && (*om)->om_len >= base_length ? 0 : BLE_HS_EMSGSIZE;
}

bool ble_l2cap_is_mtu_req_sent(const struct ble_l2cap_chan *chan) {
    (void)chan;
    return false;
}

int ble_store_read_peer_sec(const struct ble_store_key_sec *key,
                            struct ble_store_value_sec *value) {
    (void)key;
    (void)value;
    return BLE_HS_ENOENT;
}

int ble_uuid_flat(const ble_uuid_t *uuid, void *destination) {
    if (uuid->type != BLE_UUID_TYPE_16) return BLE_HS_EINVAL;
    uint16_t value = ((const ble_uuid16_t *)uuid)->value;
    ((uint8_t *)destination)[0] = (uint8_t)value;
    ((uint8_t *)destination)[1] = (uint8_t)(value >> 8);
    return 2;
}

int ble_uuid_init_from_buf(ble_uuid_any_t *uuid, const void *source,
                           size_t length) {
    if (length != 2) return BLE_HS_EINVAL;
    uuid->u16.u.type = BLE_UUID_TYPE_16;
    uuid->u16.value = (uint16_t)((const uint8_t *)source)[0] |
        ((uint16_t)((const uint8_t *)source)[1] << 8);
    return 0;
}

uint16_t ble_uuid_u16(const ble_uuid_t *uuid) {
    return uuid->type == BLE_UUID_TYPE_16 ?
        ((const ble_uuid16_t *)uuid)->value : 0;
}

void *os_mbuf_extend(struct os_mbuf *om, uint16_t length) {
    att_test_mbuf_t *buffer = (att_test_mbuf_t *)om;
    if ((size_t)om->om_len + length > sizeof(buffer->data)) return NULL;
    uint8_t *result = om->om_data + om->om_len;
    om->om_len += length;
    test_pkthdr(om)->omp_len += length;
    return result;
}

void *r_os_mbuf_extend(struct os_mbuf *om, uint16_t length) {
    return os_mbuf_extend(om, length);
}

void put_le16(void *destination, uint16_t value) {
    ((uint8_t *)destination)[0] = (uint8_t)value;
    ((uint8_t *)destination)[1] = (uint8_t)(value >> 8);
}

void r_put_le16(void *destination, uint16_t value) {
    put_le16(destination, value);
}

void ble_hs_lock(void) {}
void ble_hs_unlock(void) {}
void ble_hs_timer_resched(void) {}

ble_npl_time_t ble_npl_time_get(void) { return 1; }
ble_npl_time_t ble_npl_time_ms_to_ticks32(uint32_t ms) { return ms; }

os_error_t os_mempool_init(struct os_mempool *pool, uint16_t blocks,
                           uint32_t block_size, void *memory,
                           const char *name) {
    (void)pool;
    (void)name;
    if (blocks == 0 || memory == NULL || block_size == 0) return -1;
    gattc_proc_memory = memory;
    gattc_proc_block_size = block_size;
    gattc_proc_available = true;
    return 0;
}

void *os_memblock_get(struct os_mempool *pool) {
    (void)pool;
    if (!gattc_proc_available) return NULL;
    gattc_proc_available = false;
    return gattc_proc_memory;
}

os_error_t os_memblock_put(struct os_mempool *pool, void *block) {
    (void)pool;
    if (block != gattc_proc_memory || gattc_proc_block_size == 0) return -1;
    gattc_proc_available = true;
    return 0;
}

void ble_gap_mtu_event(uint16_t conn_handle, uint16_t cid, uint16_t mtu) {
    (void)conn_handle;
    (void)cid;
    (void)mtu;
}

#if MYNEWT_VAL(BT_NIMBLE_MEM_OPTIMIZATION)
uint8_t ble_gap_authorize_event(uint16_t conn_handle, uint16_t attr_handle,
                                uint8_t is_read) {
#else
int ble_gap_authorize_event(uint16_t conn_handle, uint16_t attr_handle,
                            int is_read) {
#endif
    (void)conn_handle;
    (void)attr_handle;
    (void)is_read;
    return 0;
}

int ble_uuid_init_from_att_mbuf(ble_uuid_any_t *uuid, struct os_mbuf *om,
                                int offset, int length) {
    uint8_t bytes[2];
    if (length != 2 || os_mbuf_copydata(om, offset, 2, bytes) != 0) return -1;
    uuid->u16.u.type = BLE_UUID_TYPE_16;
    uuid->u16.value = (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
    return 0;
}

int ble_uuid_cmp(const ble_uuid_t *left, const ble_uuid_t *right) {
    if (left->type != right->type) return left->type < right->type ? -1 : 1;
    if (left->type == BLE_UUID_TYPE_16) {
        const ble_uuid16_t *a = (const ble_uuid16_t *)left;
        const ble_uuid16_t *b = (const ble_uuid16_t *)right;
        return a->value == b->value ? 0 : (a->value < b->value ? -1 : 1);
    }
    return -1;
}
