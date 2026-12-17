/*
 * QTest testcase for the RISC-V CBQRI bandwidth controller
 *
 * Copyright (c) 2026 ByteDance
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define CBQRI_BASE             0x01000000
#define BC_CAPABILITIES        0x00
#define BC_ALLOC_CTL           0x18
#define BC_BW_ALLOC            0x20

#define BC_ALLOC_OP_CONFIG_LIMIT 1
#define BC_ALLOC_OP_READ_LIMIT   2

#define BC_ALLOC_STATUS_SUCCESS    1
#define BC_ALLOC_STATUS_INVAL_AT   4
#define BC_ALLOC_STATUS_INVAL_BLKS 5

static QTestState *cbqri_start(bool inactive_entry)
{
    return qtest_initf(
        "-machine virt -nodefaults -display none "
        "-device riscv.cbqri.bandwidth,id=bw,mmio_base=0x%x,max_rcids=8,"
        "nbwblks=16,mrbwb=8,inactive-entry=%s",
        CBQRI_BASE, inactive_entry ? "on" : "off");
}

static QTestState *cbqri_start_code_only(void)
{
    return qtest_initf(
        "-machine virt -nodefaults -display none "
        "-device riscv.cbqri.bandwidth,id=bw,mmio_base=0x%x,max_rcids=8,"
        "nbwblks=16,mrbwb=8,inactive-entry=on,at_data=off,"
        "at_code=on",
        CBQRI_BASE);
}

static uint64_t bw_alloc_value(uint16_t rbwb, uint8_t mweight)
{
    return rbwb | ((uint64_t)mweight << 20);
}

static uint64_t shared_alloc_value(uint8_t shared_at)
{
    return ((uint64_t)shared_at << 28) | (1ULL << 31);
}

static uint64_t unique_alloc_value(uint16_t rbwb, uint8_t mweight,
                                   uint8_t ignored_shared_at)
{
    return bw_alloc_value(rbwb, mweight) |
           ((uint64_t)ignored_shared_at << 28);
}

static uint64_t alloc_ctl_value(uint8_t op, uint16_t rcid, uint8_t at)
{
    return op | ((uint64_t)at << 5) | ((uint64_t)rcid << 8);
}

static uint8_t alloc_status(QTestState *qts)
{
    return (qtest_readq(qts, CBQRI_BASE + BC_ALLOC_CTL) >> 32) & 0x7f;
}

static uint8_t config_limit(QTestState *qts, uint16_t rcid, uint8_t at,
                            uint16_t rbwb, uint8_t mweight)
{
    qtest_writeq(qts, CBQRI_BASE + BC_BW_ALLOC,
                 bw_alloc_value(rbwb, mweight));
    qtest_writeq(qts, CBQRI_BASE + BC_ALLOC_CTL,
                 alloc_ctl_value(BC_ALLOC_OP_CONFIG_LIMIT, rcid, at));
    return alloc_status(qts);
}

static uint8_t config_limit_raw(QTestState *qts, uint16_t rcid, uint8_t at,
                                uint64_t value)
{
    qtest_writeq(qts, CBQRI_BASE + BC_BW_ALLOC, value);
    qtest_writeq(qts, CBQRI_BASE + BC_ALLOC_CTL,
                 alloc_ctl_value(BC_ALLOC_OP_CONFIG_LIMIT, rcid, at));
    return alloc_status(qts);
}

static uint64_t read_limit(QTestState *qts, uint16_t rcid, uint8_t at)
{
    qtest_writeq(qts, CBQRI_BASE + BC_ALLOC_CTL,
                 alloc_ctl_value(BC_ALLOC_OP_READ_LIMIT, rcid, at));
    g_assert_cmpuint(alloc_status(qts), ==, BC_ALLOC_STATUS_SUCCESS);
    return qtest_readq(qts, CBQRI_BASE + BC_BW_ALLOC);
}

static void test_legacy_rejects_zero_rbwb(void)
{
    QTestState *qts = cbqri_start(false);
    uint64_t value;

    value = qtest_readq(qts, CBQRI_BASE + BC_CAPABILITIES);
    g_assert_cmphex(value & 0xff, ==, 0x10);
    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_INVAL_BLKS);
    g_assert_cmpuint(config_limit_raw(qts, 1, 1, shared_alloc_value(0)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    qtest_quit(qts);
}

static void test_inactive_entry(void)
{
    QTestState *qts = cbqri_start(true);
    uint64_t value;

    value = qtest_readq(qts, CBQRI_BASE + BC_CAPABILITIES);
    g_assert_cmphex(value & 0xff, ==, 0x11);
    g_assert_cmpuint(config_limit(qts, 4, 0, 0, 1), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    value = read_limit(qts, 4, 0);
    g_assert_cmphex(value, ==, bw_alloc_value(0, 1));

    g_assert_cmpuint(config_limit_raw(qts, 4, 0,
                     unique_alloc_value(0, 0, 1)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    value = read_limit(qts, 4, 0);
    g_assert_cmphex(value, ==, unique_alloc_value(0, 0, 1));

    g_assert_cmpuint(config_limit(qts, 5, 0, 4, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    value = read_limit(qts, 5, 0);
    g_assert_cmphex(value, ==, bw_alloc_value(4, 0));
    g_assert_cmpuint(config_limit(qts, 5, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    value = read_limit(qts, 5, 0);
    g_assert_cmphex(value, ==, bw_alloc_value(0, 0));

    g_assert_cmpuint(config_limit(qts, 1, 0, 6, 10), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 2, 0, 2, 10), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 3, 0, 1, 10), ==,
                     BC_ALLOC_STATUS_INVAL_BLKS);

    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    value = read_limit(qts, 1, 0);
    g_assert_cmphex(value, ==, bw_alloc_value(0, 0));

    g_assert_cmpuint(config_limit(qts, 3, 0, 6, 10), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    value = read_limit(qts, 3, 0);
    g_assert_cmphex(value, ==, bw_alloc_value(6, 10));

    g_assert_cmpuint(config_limit(qts, 3, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, 0, 6, 10), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    value = read_limit(qts, 1, 0);
    g_assert_cmphex(value, ==, bw_alloc_value(6, 10));

    qtest_quit(qts);
}

static void test_access_types_are_independent(void)
{
    QTestState *qts = cbqri_start(true);

    g_assert_cmpuint(config_limit(qts, 1, 0, 3, 4), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, 1, 2, 4), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);

    g_assert_cmphex(read_limit(qts, 1, 0), ==, bw_alloc_value(0, 0));
    g_assert_cmphex(read_limit(qts, 1, 1), ==, bw_alloc_value(2, 4));

    qtest_quit(qts);
}

static void test_code_only_access_type(void)
{
    QTestState *qts = cbqri_start_code_only();

    g_assert_cmpuint(config_limit(qts, 1, 0, 2, 4), ==,
                     BC_ALLOC_STATUS_INVAL_AT);
    g_assert_cmpuint(config_limit(qts, 1, 1, 2, 4), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(read_limit(qts, 1, 1), ==, bw_alloc_value(2, 4));
    g_assert_cmpuint(config_limit(qts, 1, 1, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(read_limit(qts, 1, 1), ==, bw_alloc_value(0, 0));
    g_assert_cmpuint(config_limit(qts, 1, 1, 2, 4), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    qtest_qmp_assert_success(qts, "{ 'execute': 'system_reset' }");
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(read_limit(qts, 1, 1), ==, 0);
    g_assert_cmphex(read_limit(qts, 0, 1), ==,
                    bw_alloc_value(0, UINT8_MAX));
    qtest_quit(qts);
}


static void cbqri_reset(QTestState *qts)
{
    qtest_qmp_assert_success(qts, "{ 'execute': 'system_reset' }");
    qtest_qmp_eventwait(qts, "RESET");
}

static void assert_nonzero_reset(QTestState *qts)
{
    unsigned int rcid, at;

    g_assert_cmphex(qtest_readq(qts, CBQRI_BASE + BC_ALLOC_CTL), ==, 0);
    for (rcid = 1; rcid < 8; rcid++) {
        for (at = 0; at < 2; at++) {
            g_assert_cmphex(read_limit(qts, rcid, at), ==, 0);
        }
    }
    g_assert_cmphex(read_limit(qts, 0, 0), ==,
                    bw_alloc_value(0, UINT8_MAX));
    g_assert_cmphex(read_limit(qts, 0, 1), ==, shared_alloc_value(0));
}

static void test_bandwidth_reset(void)
{
    QTestState *qts = cbqri_start(true);

    assert_nonzero_reset(qts);
    g_assert_cmpuint(config_limit(qts, 1, 0, 4, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit_raw(qts, 1, 1, shared_alloc_value(0)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 2, 0, 4, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 3, 0, 1, 7), ==,
                     BC_ALLOC_STATUS_INVAL_BLKS);

    cbqri_reset(qts);
    assert_nonzero_reset(qts);
    g_assert_cmphex(qtest_readq(qts, CBQRI_BASE + BC_CAPABILITIES) & 0xff,
                    ==, 0x11);
    g_assert_cmpuint(config_limit(qts, 3, 0, 8, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    qtest_quit(qts);
}

static void test_legacy_reset(void)
{
    QTestState *qts = cbqri_start(false);

    g_assert_cmphex(read_limit(qts, 0, 0), ==,
                    bw_alloc_value(8, UINT8_MAX));
    g_assert_cmphex(read_limit(qts, 0, 1), ==, shared_alloc_value(0));
    g_assert_cmpuint(config_limit(qts, 0, 0, 1, UINT8_MAX), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, 0, 6, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    cbqri_reset(qts);
    g_assert_cmphex(read_limit(qts, 0, 0), ==,
                    bw_alloc_value(8, UINT8_MAX));
    g_assert_cmphex(read_limit(qts, 0, 1), ==, shared_alloc_value(0));
    g_assert_cmphex(qtest_readq(qts, CBQRI_BASE + BC_CAPABILITIES) & 0xff,
                    ==, 0x10);
    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_INVAL_BLKS);
    qtest_quit(qts);
}

static void test_reset_without_at(void)
{
    QTestState *qts = qtest_initf(
        "-machine virt -nodefaults -display none "
        "-device riscv.cbqri.bandwidth,id=bw,mmio_base=0x%x,max_rcids=8,"
        "nbwblks=16,mrbwb=8,inactive-entry=on,at_data=off,at_code=off",
        CBQRI_BASE);
    unsigned int rcid;

    g_assert_cmpuint(config_limit(qts, 1, 0, 4, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    cbqri_reset(qts);
    for (rcid = 1; rcid < 8; rcid++) {
        g_assert_cmphex(read_limit(qts, rcid, 0), ==, 0);
    }
    g_assert_cmphex(read_limit(qts, 0, 0), ==,
                    bw_alloc_value(0, UINT8_MAX));
    qtest_quit(qts);
}


static uint64_t effective_alloc(QTestState *qts, unsigned int rcid,
                                unsigned int at)
{
    g_autofree char *property =
        g_strdup_printf("effective-allocation[%u][%u]", rcid, at);
    QDict *response = qtest_qmp(
        qts, "{ 'execute': 'qom-get', 'arguments': "
        "{ 'path': '/machine/peripheral/bw', 'property': %s } }", property);
    g_assert(qdict_haskey(response, "return"));
    uint64_t value = qdict_get_uint(response, "return");

    qobject_unref(response);
    return value;
}

static void test_shared_entry(unsigned int target, unsigned int sharer)
{
    QTestState *qts = cbqri_start(true);
    uint64_t shared = shared_alloc_value(target) |
                      bw_alloc_value(UINT16_MAX, UINT8_MAX);

    g_assert_cmpuint(config_limit_raw(qts, 1, target,
                     unique_alloc_value(4, 7, sharer)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit_raw(qts, 1, sharer, shared), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(read_limit(qts, 1, sharer), ==, shared);
    g_assert_cmphex(effective_alloc(qts, 1, sharer), ==, bw_alloc_value(4, 7));

    /* The ignored fields in the sharer do not consume any reserved budget. */
    g_assert_cmpuint(config_limit(qts, 2, 0, 4, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 3, 0, 1, 7), ==,
                     BC_ALLOC_STATUS_INVAL_BLKS);
    g_assert_cmpuint(config_limit_raw(qts, 1, target,
                     unique_alloc_value(0, 0, sharer)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(read_limit(qts, 1, sharer), ==, shared);
    g_assert_cmphex(effective_alloc(qts, 1, target), ==, 0);
    g_assert_cmphex(effective_alloc(qts, 1, sharer), ==, 0);
    g_assert_cmpuint(config_limit(qts, 3, 0, 4, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);

    /* Reactivation with no reservation follows the same sharing relation. */
    g_assert_cmpuint(config_limit(qts, 1, target, 0, 3), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, sharer), ==, bw_alloc_value(0, 3));
    g_assert_cmphex(read_limit(qts, 1, sharer), ==, shared);
    g_assert_cmpuint(config_limit(qts, 1, target, 4, 5), ==,
                     BC_ALLOC_STATUS_INVAL_BLKS);
    g_assert_cmphex(effective_alloc(qts, 1, sharer), ==, bw_alloc_value(0, 3));
    g_assert_cmpuint(config_limit(qts, 3, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, target, 4, 5), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, sharer), ==, bw_alloc_value(4, 5));

    /* Detaching the sharer alone leaves the unique target unchanged. */
    g_assert_cmpuint(config_limit_raw(qts, 1, sharer,
                     unique_alloc_value(0, 0, target)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, sharer), ==, 0);
    g_assert_cmphex(effective_alloc(qts, 1, target), ==, bw_alloc_value(4, 5));
    g_assert_cmpuint(config_limit_raw(qts, 1, sharer, shared), ==,
                     BC_ALLOC_STATUS_SUCCESS);

    /* Linux retires DATA before CODE, for either initial sharing direction. */
    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    if (target == 0) {
        g_assert_cmphex(effective_alloc(qts, 1, sharer), ==, 0);
        g_assert_cmphex(read_limit(qts, 1, sharer), ==, shared);
    } else {
        g_assert_cmphex(effective_alloc(qts, 1, target), ==,
                        bw_alloc_value(4, 5));
    }
    g_assert_cmpuint(config_limit(qts, 1, 1, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(read_limit(qts, 1, 0), ==, 0);
    g_assert_cmphex(read_limit(qts, 1, 1), ==, 0);

    /* Reusing the target cannot reactivate a stale alias in the other AT. */
    g_assert_cmpuint(config_limit(qts, 1, target, 4, 5), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, sharer), ==, 0);
    qtest_quit(qts);
}

static void test_code_shares_data(void)
{
    test_shared_entry(0, 1);
}

static void test_data_shares_code(void)
{
    test_shared_entry(1, 0);
}

static void test_undefined_sharing(void)
{
    QTestState *qts = cbqri_start(true);

    /* A shared target, self-reference and unsupported target are undefined. */
    g_assert_cmpuint(config_limit_raw(qts, 1, 0, shared_alloc_value(1)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit_raw(qts, 1, 1, shared_alloc_value(0)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, 0), ==, UINT64_MAX);
    g_assert_cmphex(effective_alloc(qts, 1, 1), ==, UINT64_MAX);
    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, 1), ==, 0);
    g_assert_cmpuint(config_limit_raw(qts, 1, 1, shared_alloc_value(1)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, 1), ==, UINT64_MAX);
    g_assert_cmpuint(config_limit_raw(qts, 1, 1, shared_alloc_value(2)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, 1), ==, UINT64_MAX);
    qtest_quit(qts);
}


static void test_inactive_failure(void)
{
    QTestState *qts = qtest_initf(
        "-machine virt -nodefaults -display none "
        "-device riscv.cbqri.bandwidth,id=bw,mmio_base=0x%x,max_rcids=8,"
        "nbwblks=16,mrbwb=8,inactive-entry=on,fail-inactive-rcid=1,"
        "fail-inactive-at=1,fail-inactive-once=on", CBQRI_BASE);

    g_assert_cmpuint(config_limit(qts, 1, 0, 4, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit_raw(qts, 1, 1, shared_alloc_value(0)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, 1, 0, 0), ==,
                     BC_ALLOC_STATUS_INVAL_BLKS);
    g_assert_cmphex(read_limit(qts, 1, 1), ==, shared_alloc_value(0));
    g_assert_cmphex(effective_alloc(qts, 1, 1), ==, bw_alloc_value(4, 7));
    g_assert_cmpuint(config_limit(qts, 1, 1, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, 1), ==, 0);
    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 2, 0, 8, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    qtest_quit(qts);
}

static void test_repeated_inactive_failure(void)
{
    QTestState *qts = qtest_initf(
        "-machine virt -nodefaults -display none "
        "-device riscv.cbqri.bandwidth,id=bw,mmio_base=0x%x,max_rcids=8,"
        "nbwblks=16,mrbwb=8,inactive-entry=on,fail-inactive-rcid=1,"
        "fail-inactive-at=1,fail-inactive-count=3", CBQRI_BASE);
    unsigned int i;

    /* A mount checking reset entries must leave fault injection armed. */
    g_assert_cmpuint(config_limit(qts, 1, 1, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, 0, 4, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit_raw(qts, 1, 1, shared_alloc_value(0)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    for (i = 0; i < 3; i++) {
        g_assert_cmpuint(config_limit(qts, 1, 1, 0, 0), ==,
                         BC_ALLOC_STATUS_INVAL_BLKS);
        g_assert_cmphex(read_limit(qts, 1, 1), ==, shared_alloc_value(0));
    }
    g_assert_cmpuint(config_limit(qts, 1, 1, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(read_limit(qts, 1, 1), ==, 0);
    qtest_quit(qts);
}

static void test_active_failure(void)
{
    QTestState *qts = qtest_initf(
        "-machine virt -nodefaults -display none "
        "-device riscv.cbqri.bandwidth,id=bw,mmio_base=0x%x,max_rcids=8,"
        "nbwblks=16,mrbwb=8,inactive-entry=on,fail-active-rcid=1,"
        "fail-active-at=1,fail-active-count=2,fail-active-mweight=9",
        CBQRI_BASE);
    unsigned int i;

    g_assert_cmpuint(config_limit(qts, 1, 1, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 1), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, 1, 0, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    for (i = 0; i < 2; i++) {
        g_assert_cmpuint(config_limit(qts, 1, 1, 0, 9), ==,
                         BC_ALLOC_STATUS_INVAL_BLKS);
        g_assert_cmphex(read_limit(qts, 1, 1), ==, bw_alloc_value(0, 7));
    }
    g_assert_cmpuint(config_limit(qts, 1, 1, 0, 9), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, 0), ==, bw_alloc_value(0, 1));
    g_assert_cmphex(effective_alloc(qts, 1, 1), ==, bw_alloc_value(0, 9));
    qtest_quit(qts);
}

static void test_custom_access_type(void)
{
    QTestState *qts = qtest_initf(
        "-machine virt -nodefaults -display none "
        "-device riscv.cbqri.bandwidth,id=bw,mmio_base=0x%x,max_rcids=8,"
        "nbwblks=16,mrbwb=8,inactive-entry=on,at_custom=on", CBQRI_BASE);
    unsigned int rcid;

    g_assert_cmphex(read_limit(qts, 0, 6), ==, shared_alloc_value(0));
    g_assert_cmpuint(config_limit(qts, 1, 0, 4, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, 6, 0, 1), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit_raw(qts, 1, 6, shared_alloc_value(0)), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(effective_alloc(qts, 1, 6), ==, bw_alloc_value(4, 7));
    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 0), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmphex(read_limit(qts, 1, 6), ==, shared_alloc_value(0));
    g_assert_cmphex(effective_alloc(qts, 1, 6), ==, 0);
    cbqri_reset(qts);
    for (rcid = 1; rcid < 8; rcid++) {
        g_assert_cmphex(read_limit(qts, rcid, 6), ==, 0);
    }
    qtest_quit(qts);
}

static void test_failure_after_update(void)
{
    QTestState *qts = qtest_initf(
        "-machine virt -nodefaults -display none "
        "-device riscv.cbqri.bandwidth,id=bw,mmio_base=0x%x,max_rcids=8,"
        "nbwblks=16,mrbwb=8,inactive-entry=on,fail-active-rcid=1,"
        "fail-active-at=0,fail-active-count=1,fail-active-rbwb=4,"
        "fail-active-after-update=on", CBQRI_BASE);

    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 1, 0, 4, 7), ==,
                     BC_ALLOC_STATUS_INVAL_BLKS);
    g_assert_cmphex(read_limit(qts, 1, 0), ==, bw_alloc_value(4, 7));
    g_assert_cmpuint(config_limit(qts, 1, 0, 0, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    g_assert_cmpuint(config_limit(qts, 2, 0, 8, 7), ==,
                     BC_ALLOC_STATUS_SUCCESS);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    if (qtest_has_machine("virt")) {
        qtest_add_func("/riscv/cbqri/failure-after-update",
                       test_failure_after_update);
        qtest_add_func("/riscv/cbqri/custom-access-type",
                       test_custom_access_type);
        qtest_add_func("/riscv/cbqri/active-failure", test_active_failure);
        qtest_add_func("/riscv/cbqri/repeated-inactive-failure",
                       test_repeated_inactive_failure);
        qtest_add_func("/riscv/cbqri/inactive-failure", test_inactive_failure);
        qtest_add_func("/riscv/cbqri/code-shares-data", test_code_shares_data);
        qtest_add_func("/riscv/cbqri/data-shares-code", test_data_shares_code);
        qtest_add_func("/riscv/cbqri/undefined-sharing",
                       test_undefined_sharing);
        qtest_add_func("/riscv/cbqri/reset", test_bandwidth_reset);
        qtest_add_func("/riscv/cbqri/legacy-reset", test_legacy_reset);
        qtest_add_func("/riscv/cbqri/reset-without-at", test_reset_without_at);
        qtest_add_func("/riscv/cbqri/legacy-rejects-zero-rbwb",
                       test_legacy_rejects_zero_rbwb);
        qtest_add_func("/riscv/cbqri/inactive-entry", test_inactive_entry);
        qtest_add_func("/riscv/cbqri/access-types",
                       test_access_types_are_independent);
        qtest_add_func("/riscv/cbqri/code-only-access-type",
                       test_code_only_access_type);
    }

    return g_test_run();
}
