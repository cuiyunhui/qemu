/*
 * RISC-V Capacity and Bandwidth QoS Register Interface
 * URL: https://github.com/riscv-non-isa/riscv-cbqri/releases/tag/v1.0
 *
 * Copyright (c) 2023 BayLibre SAS
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * This file contains the Bandwidth-controller QoS Register Interface.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2 or later, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "target/riscv/cpu.h"
#include "hw/riscv/cbqri.h"

#define CBQRI_INACTIVE_ENTRY_VERSION 0x11

/* Encodings of `AT` field */
enum {
    BC_AT_DATA = 0,
    BC_AT_CODE = 1,
    BC_AT_CUSTOM = 6,
};

/* Capabilities */
REG64(BC_CAPABILITIES, 0);
FIELD(BC_CAPABILITIES, VER, 0, 8);
FIELD(BC_CAPABILITIES, VER_MINOR, 0, 4);
FIELD(BC_CAPABILITIES, VER_MAJOR, 4, 4);
FIELD(BC_CAPABILITIES, NBWBLKS, 8, 16);
FIELD(BC_CAPABILITIES, RPFX, 24, 1);
FIELD(BC_CAPABILITIES, P, 25, 4);
FIELD(BC_CAPABILITIES, MRBWB, 32, 16);

/* Usage monitoring control */
REG64(BC_MON_CTL, 8);
FIELD(BC_MON_CTL, OP, 0, 5);
FIELD(BC_MON_CTL, AT, 5, 3);
FIELD(BC_MON_CTL, MCID, 8, 12);
FIELD(BC_MON_CTL, EVT_ID, 20, 8);
FIELD(BC_MON_CTL, ATV, 28, 1);
FIELD(BC_MON_CTL, STATUS, 32, 7);
FIELD(BC_MON_CTL, BUSY, 39, 1);

/* Usage monitoring operations */
enum {
    BC_MON_OP_CONFIG_EVENT = 1,
    BC_MON_OP_READ_COUNTER = 2,
};

/* Bandwidth monitoring event ID */
enum {
    BC_EVT_ID_None = 0,
    BC_EVT_ID_RDWR_count = 1,
    BC_EVT_ID_RDONLY_count = 2,
    BC_EVT_ID_WRONLY_count = 3,
};

/* BC_MON_CTL.STATUS field encodings */
enum {
    BC_MON_CTL_STATUS_SUCCESS = 1,
    BC_MON_CTL_STATUS_INVAL_OP = 2,
    BC_MON_CTL_STATUS_INVAL_MCID = 3,
    BC_MON_CTL_STATUS_INVAL_EVT_ID = 4,
    BC_MON_CTL_STATUS_INVAL_AT = 5,
};

/* Monitoring counter value */
REG64(BC_MON_CTR_VAL, 16);
FIELD(BC_MON_CTR_VAL, CTR, 0, 62);
FIELD(BC_MON_CTR_VAL, INVALID, 62, 1);
FIELD(BC_MON_CTR_VAL, OVF, 63, 1);

/* Bandwidth Allocation control */
REG64(BC_ALLOC_CTL, 24);
FIELD(BC_ALLOC_CTL, OP, 0, 5);
FIELD(BC_ALLOC_CTL, AT, 5, 3);
FIELD(BC_ALLOC_CTL, RCID, 8, 12);
FIELD(BC_ALLOC_CTL, STATUS, 32, 7);
FIELD(BC_ALLOC_CTL, BUSY, 39, 1);

/* Bandwidth allocation operations */
enum {
    BC_ALLOC_OP_CONFIG_LIMIT = 1,
    BC_ALLOC_OP_READ_LIMIT = 2,
};

/* BC_ALLOC_CTL.STATUS field encodings */
enum {
    BC_ALLOC_STATUS_SUCCESS = 1,
    BC_ALLOC_STATUS_INVAL_OP = 2,
    BC_ALLOC_STATUS_INVAL_RCID = 3,
    BC_ALLOC_STATUS_INVAL_AT = 4,
    BC_ALLOC_STATUS_INVAL_BLKS = 5,
};

/* Bandwidth allocation */
REG64(BC_BW_ALLOC, 32);
FIELD(BC_BW_ALLOC, Rbwb, 0, 16);
FIELD(BC_BW_ALLOC, Mweight, 20, 8);
FIELD(BC_BW_ALLOC, sharedAT, 28, 3);
FIELD(BC_BW_ALLOC, useShared, 31, 1);


typedef struct MonitorCounter {
    uint64_t ctr_val;
    int at;
    int evt_id;
    bool active;
} MonitorCounter;

typedef struct BandwidthAllocation {
    uint32_t Rbwb:16;
    uint32_t Mweight:8;
    uint32_t sharedAT:3;
    bool useShared:1;
} BandwidthAllocation;

typedef struct RiscvCbqriBandwidthState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;

    /* cached value of some registers */
    uint64_t bc_mon_ctl;
    uint64_t bc_mon_ctr_val;
    uint64_t bc_alloc_ctl;
    uint64_t bc_bw_alloc;

    MonitorCounter *mon_counters;
    BandwidthAllocation *bw_allocations;

    /* properties */

    uint64_t mmio_base;
    char *target;
    uint16_t nb_mcids;
    uint16_t nb_rcids;

    uint16_t nbwblks;
    uint16_t mrbwb;

    bool supports_at_data;
    bool supports_at_code;
    bool supports_at_custom;
    uint8_t rqsc_resource_copies;

    bool supports_alloc_op_config_limit;
    bool supports_alloc_op_read_limit;

    bool supports_inactive_entry;

    /* Disabled-by-default CONFIG_LIMIT failure injection for PoC testing. */
    uint16_t fail_inactive_rcid;
    uint8_t fail_inactive_at;
    bool fail_inactive_once;
    uint32_t fail_inactive_count;
    uint16_t fail_active_rcid;
    uint8_t fail_active_at;
    uint32_t fail_active_count;
    uint32_t fail_active_rbwb;
    uint32_t fail_active_mweight;
    bool fail_active_after_update;

    bool supports_mon_op_config_event;
    bool supports_mon_op_read_counter;

    bool supports_mon_evt_id_none;
    bool supports_mon_evt_id_rdwr_count;
    bool supports_mon_evt_id_rdonly_count;
    bool supports_mon_evt_id_wronly_count;
} RiscvCbqriBandwidthState;

#define RISCV_CBQRI_BC(obj) \
    OBJECT_CHECK(RiscvCbqriBandwidthState, (obj), TYPE_RISCV_CBQRI_BC)

static unsigned int get_num_ats(RiscvCbqriBandwidthState *bc)
{
    if (bc->supports_at_custom) {
        return BC_AT_CUSTOM + 1;
    }
    if (bc->supports_at_code) {
        return BC_AT_CODE + 1;
    }
    return 1;
}

static BandwidthAllocation *get_bw_alloc(RiscvCbqriBandwidthState *bc,
                                         uint32_t rcid, uint32_t at)
{
    /*
     * All bandwidth allocation records are contiguous to simplify
     * allocation. The first one is used to hold the BC_BW_ALLOC register
     * content, followed by respective records for each AT per RCID.
     */
    unsigned int nb_ats = get_num_ats(bc);

    assert(at < nb_ats);

    return &bc->bw_allocations[1 + rcid * nb_ats + at];
}

static uint64_t bandwidth_reserved_sum(RiscvCbqriBandwidthState *bc)
{
    unsigned int nb_ats = get_num_ats(bc);
    uint64_t total = 0;
    uint32_t rcid;
    uint32_t at;

    for (rcid = 0; rcid < bc->nb_rcids; rcid++) {
        for (at = 0; at < nb_ats; at++) {
            BandwidthAllocation *alloc = get_bw_alloc(bc, rcid, at);

            if (!alloc->useShared) {
                total += alloc->Rbwb;
            }
        }
    }

    return total;
}

static uint32_t bandwidth_config(RiscvCbqriBandwidthState *bc,
                                 uint32_t rcid, uint32_t at,
                                 bool *busy)
{
    BandwidthAllocation *bw_alloc = get_bw_alloc(bc, rcid, at);
    BandwidthAllocation *new_alloc = &bc->bw_allocations[0];
    uint64_t reserved = bandwidth_reserved_sum(bc);

    /*
     * Bandwidth is allocated in multiples of bandwidth blocks.  A unique
     * allocation must reserve at least one block unless this controller
     * supports zero-reserved entries.  With that extension, Mweight == 0
     * selects an inactive entry and Mweight > 0 selects an active entry that
     * competes only for non-reserved or unused bandwidth.  Rbwb is ignored
     * for shared allocations.
     */
    if (!new_alloc->useShared && new_alloc->Rbwb == 0 &&
        !bc->supports_inactive_entry) {
        return BC_ALLOC_STATUS_INVAL_BLKS;
    }

    if (!bw_alloc->useShared) {
        reserved -= bw_alloc->Rbwb;
    }
    if (!new_alloc->useShared) {
        if (new_alloc->Rbwb > bc->mrbwb) {
            return BC_ALLOC_STATUS_INVAL_BLKS;
        }

        reserved += new_alloc->Rbwb;
        if (reserved > bc->mrbwb) {
            return BC_ALLOC_STATUS_INVAL_BLKS;
        }
    }

    if (bc->fail_active_count && rcid == bc->fail_active_rcid &&
        at == bc->fail_active_at && !new_alloc->useShared &&
        (new_alloc->Rbwb || new_alloc->Mweight) &&
        (bc->fail_active_rbwb == UINT32_MAX ||
         bc->fail_active_rbwb == new_alloc->Rbwb) &&
        (bc->fail_active_mweight == UINT32_MAX ||
         bc->fail_active_mweight == new_alloc->Mweight)) {
        bc->fail_active_count--;
        if (bc->fail_active_after_update) {
            *bw_alloc = *new_alloc;
        }
        return BC_ALLOC_STATUS_INVAL_BLKS;
    }

    /* Do not consume the fault when checking an already inactive entry. */
    if ((bc->fail_inactive_once || bc->fail_inactive_count) &&
        rcid == bc->fail_inactive_rcid && at == bc->fail_inactive_at &&
        !new_alloc->useShared && new_alloc->Rbwb == 0 &&
        new_alloc->Mweight == 0 &&
        (bw_alloc->useShared || bw_alloc->Rbwb || bw_alloc->Mweight)) {
        bc->fail_inactive_once = false;
        if (bc->fail_inactive_count) {
            bc->fail_inactive_count--;
        }
        return BC_ALLOC_STATUS_INVAL_BLKS;
    }

    /* Save contents of BC_BW_ALLOC register for this rcid and at */
    *bw_alloc = *new_alloc;
    return BC_ALLOC_STATUS_SUCCESS;
}

static uint32_t bandwidth_read(RiscvCbqriBandwidthState *bc,
                               uint32_t rcid, uint32_t at,
                               bool *busy)
{
    BandwidthAllocation *bw_alloc = get_bw_alloc(bc, rcid, at);

    /* Populate BC_BW_ALLOC register with selected content */
    bc->bw_allocations[0] = *bw_alloc;
    return BC_ALLOC_STATUS_SUCCESS;
}

static bool is_valid_at(RiscvCbqriBandwidthState *bc, uint32_t at)
{
    switch (at) {
    case BC_AT_DATA:
        return bc->supports_at_data;
    case BC_AT_CODE:
        return bc->supports_at_code;
    case BC_AT_CUSTOM:
        return bc->supports_at_custom;
    default:
        return false;
    }
}


static bool bandwidth_at_supported(RiscvCbqriBandwidthState *bc, uint32_t at)
{
    return is_valid_at(bc, at) ||
           (at == BC_AT_DATA && !bc->supports_at_data &&
            !bc->supports_at_code);
}

static const BandwidthAllocation *
bandwidth_effective_alloc(RiscvCbqriBandwidthState *bc, uint32_t rcid,
                          uint32_t at)
{
    const BandwidthAllocation *alloc;

    if (rcid >= bc->nb_rcids || !bandwidth_at_supported(bc, at)) {
        return NULL;
    }
    alloc = get_bw_alloc(bc, rcid, at);
    if (alloc->useShared) {
        if (!bandwidth_at_supported(bc, alloc->sharedAT)) {
            return NULL;
        }
        alloc = get_bw_alloc(bc, rcid, alloc->sharedAT);
        if (alloc->useShared) {
            return NULL;
        }
    }
    if (!bc->supports_inactive_entry && alloc->Rbwb == 0) {
        return NULL;
    }
    return alloc;
}

/*
 * Read-only QOM diagnostics for the control-plane PoC. READ_LIMIT continues
 * to return the stored entry. This does not model bandwidth arbitration.
 * UINT64_MAX denotes an undefined allocation (invalid sharing target).
 */
static void bandwidth_get_effective_alloc(Object *obj, Visitor *v,
                                         const char *name, void *opaque,
                                         Error **errp)
{
    RiscvCbqriBandwidthState *bc = RISCV_CBQRI_BC(obj);
    unsigned int index = GPOINTER_TO_UINT(opaque);
    unsigned int num_ats = get_num_ats(bc);
    const BandwidthAllocation *alloc;
    uint64_t value = UINT64_MAX;

    alloc = bandwidth_effective_alloc(bc, index / num_ats, index % num_ats);
    if (alloc) {
        value = FIELD_DP64(0, BC_BW_ALLOC, Rbwb, alloc->Rbwb);
        value = FIELD_DP64(value, BC_BW_ALLOC, Mweight, alloc->Mweight);
    }
    visit_type_uint64(v, name, &value, errp);
}

static void riscv_cbqri_bc_write_mon_ctl(RiscvCbqriBandwidthState *bc,
                                         uint64_t value)
{
    if (!bc->supports_mon_op_config_event &&
        !bc->supports_mon_op_read_counter) {
        /* monitoring not supported: leave mon_ctl set to 0 */
        return;
    }

    /* extract writable fields */
    uint32_t op = FIELD_EX64(value, BC_MON_CTL, OP);
    uint32_t at = FIELD_EX64(value, BC_MON_CTL, AT);
    uint32_t mcid = FIELD_EX64(value, BC_MON_CTL, MCID);
    uint32_t evt_id = FIELD_EX64(value, BC_MON_CTL, EVT_ID);
    bool atv = FIELD_EX64(value, BC_MON_CTL, ATV);

    /* extract read-only fields */
    uint32_t status = FIELD_EX64(bc->bc_mon_ctl, BC_MON_CTL, STATUS);
    bool busy = FIELD_EX64(bc->bc_mon_ctl, BC_MON_CTL, BUSY);

    if (busy) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: busy flag still set, ignored",
                      __func__);
        return;
    }

    if (!bc->supports_at_data &&
        !bc->supports_at_code) {
        /* AT not supported: hardwire to 0 */
        at = 0;
        atv = false;
    }

    if (mcid >= bc->nb_mcids) {
        status = BC_MON_CTL_STATUS_INVAL_MCID;
    } else if (op == BC_MON_OP_CONFIG_EVENT &&
               bc->supports_mon_op_config_event) {
        if (evt_id == BC_EVT_ID_None &&
            bc->supports_mon_evt_id_none) {
            bc->mon_counters[mcid].active = false;
            status = BC_MON_CTL_STATUS_SUCCESS;
        } else if ((evt_id == BC_EVT_ID_RDWR_count &&
                    bc->supports_mon_evt_id_rdwr_count) ||
                   (evt_id == BC_EVT_ID_RDONLY_count &&
                    bc->supports_mon_evt_id_rdonly_count) ||
                   (evt_id == BC_EVT_ID_WRONLY_count &&
                    bc->supports_mon_evt_id_wronly_count)) {
            if (atv && !is_valid_at(bc, at)) {
                status = BC_MON_CTL_STATUS_INVAL_AT;
            } else {
                bc->mon_counters[mcid].ctr_val =
                    FIELD_DP64(0, BC_MON_CTR_VAL, INVALID, 1);
                bc->mon_counters[mcid].evt_id = evt_id;
                bc->mon_counters[mcid].at = atv ? at : -1;
                bc->mon_counters[mcid].active = true;
                status = BC_MON_CTL_STATUS_SUCCESS;
            }
        } else {
            status = BC_MON_CTL_STATUS_INVAL_EVT_ID;
        }
    } else if (op == BC_MON_OP_READ_COUNTER &&
               bc->supports_mon_op_read_counter) {
        bc->bc_mon_ctr_val = bc->mon_counters[mcid].ctr_val;
        status = BC_MON_CTL_STATUS_SUCCESS;
    } else {
        status = BC_MON_CTL_STATUS_INVAL_OP;
    }

    /* reconstruct updated register value */
    value = 0;
    value = FIELD_DP64(value, BC_MON_CTL, OP, op);
    value = FIELD_DP64(value, BC_MON_CTL, AT, at);
    value = FIELD_DP64(value, BC_MON_CTL, MCID, mcid);
    value = FIELD_DP64(value, BC_MON_CTL, EVT_ID, evt_id);
    value = FIELD_DP64(value, BC_MON_CTL, ATV, atv);
    value = FIELD_DP64(value, BC_MON_CTL, STATUS, status);
    value = FIELD_DP64(value, BC_MON_CTL, BUSY, busy);
    bc->bc_mon_ctl = value;
}

static void riscv_cbqri_bc_write_alloc_ctl(RiscvCbqriBandwidthState *bc,
                                           uint64_t value)
{
    if (bc->nbwblks == 0 ||
        (!bc->supports_alloc_op_config_limit &&
         !bc->supports_alloc_op_read_limit)) {
        /* capacity allocation not supported: leave bc_alloc_ctl set to 0 */
        return;
    }

    /* extract writable fields */
    uint32_t op = FIELD_EX64(value, BC_ALLOC_CTL, OP);
    uint32_t at = FIELD_EX64(value, BC_ALLOC_CTL, AT);
    uint32_t rcid = FIELD_EX64(value, BC_ALLOC_CTL, RCID);

    /* extract read-only fields */
    uint32_t status = FIELD_EX64(bc->bc_alloc_ctl, BC_ALLOC_CTL, STATUS);
    bool busy = FIELD_EX64(bc->bc_alloc_ctl, BC_ALLOC_CTL, BUSY);

    if (busy) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: busy flag still set, ignored",
                      __func__);
        return;
    }

    bool atv = true;
    if (!bc->supports_at_data &&
        !bc->supports_at_code) {
        /* AT not supported: hardwire to 0 */
        at = 0;
        atv = false;
    }

    if (rcid >= bc->nb_rcids) {
        status = BC_ALLOC_STATUS_INVAL_RCID;
    } else if (atv && !is_valid_at(bc, at)) {
        status = BC_ALLOC_STATUS_INVAL_AT;
    } else if (op == BC_ALLOC_OP_CONFIG_LIMIT &&
               bc->supports_alloc_op_config_limit) {
        status = bandwidth_config(bc, rcid, at, &busy);
    } else if (op == BC_ALLOC_OP_READ_LIMIT &&
               bc->supports_alloc_op_read_limit) {
        status = bandwidth_read(bc, rcid, at, &busy);
    } else {
        status = BC_ALLOC_STATUS_INVAL_OP;
    }

    /* reconstruct updated register value */
    value = 0;
    value = FIELD_DP64(value, BC_ALLOC_CTL, OP, op);
    value = FIELD_DP64(value, BC_ALLOC_CTL, AT, at);
    value = FIELD_DP64(value, BC_ALLOC_CTL, RCID, rcid);
    value = FIELD_DP64(value, BC_ALLOC_CTL, STATUS, status);
    value = FIELD_DP64(value, BC_ALLOC_CTL, BUSY, busy);
    bc->bc_alloc_ctl = value;
}

static void riscv_cbqri_bc_write_bw_alloc(RiscvCbqriBandwidthState *bc,
                                          uint64_t value)
{
    if (bc->nbwblks == 0) {
        /* capacity allocation not supported: leave bw_alloc set to 0 */
        return;
    }

    BandwidthAllocation *bc_bw_alloc = &bc->bw_allocations[0];

    /* extract writable fields */
    bc_bw_alloc->Rbwb = FIELD_EX64(value, BC_BW_ALLOC, Rbwb);
    bc_bw_alloc->Mweight = FIELD_EX64(value, BC_BW_ALLOC, Mweight);
    bc_bw_alloc->sharedAT = FIELD_EX64(value, BC_BW_ALLOC, sharedAT);
    bc_bw_alloc->useShared = FIELD_EX64(value, BC_BW_ALLOC, useShared);

    if (!bc->supports_at_data &&
        !bc->supports_at_code) {
        /* AT not supported: hardwire to 0 */
        bc_bw_alloc->sharedAT = 0;
        bc_bw_alloc->useShared = false;
    }
}

static void riscv_cbqri_bc_write(void *opaque, hwaddr addr,
                                 uint64_t value, unsigned size)
{
    RiscvCbqriBandwidthState *bc = opaque;

    assert((addr % 8) == 0);

    switch (addr) {
    case A_BC_CAPABILITIES:
        /* read-only register */
        break;
    case A_BC_MON_CTL:
        riscv_cbqri_bc_write_mon_ctl(bc, value);
        break;
    case A_BC_MON_CTR_VAL:
        /* read-only register */
        break;
    case A_BC_ALLOC_CTL:
        riscv_cbqri_bc_write_alloc_ctl(bc, value);
        break;
    case A_BC_BW_ALLOC:
        riscv_cbqri_bc_write_bw_alloc(bc, value);
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: out of bounds (addr=0x%x)",
                      __func__, (uint32_t)addr);
    }
}

static uint64_t riscv_cbqri_bc_read(void *opaque, hwaddr addr, unsigned size)
{
    RiscvCbqriBandwidthState *bc = opaque;
    uint64_t value = 0;

    assert((addr % 8) == 0);

    switch (addr) {
    case A_BC_CAPABILITIES:
        if (bc->supports_inactive_entry) {
            value = FIELD_DP64(value, BC_CAPABILITIES, VER,
                               CBQRI_INACTIVE_ENTRY_VERSION);
        } else {
            value = FIELD_DP64(value, BC_CAPABILITIES, VER_MAJOR,
                               RISCV_CBQRI_VERSION_MAJOR);
            value = FIELD_DP64(value, BC_CAPABILITIES, VER_MINOR,
                               RISCV_CBQRI_VERSION_MINOR);
        }
        value = FIELD_DP64(value, BC_CAPABILITIES, RPFX, 0);
        value = FIELD_DP64(value, BC_CAPABILITIES, P, 0);
        value = FIELD_DP64(value, BC_CAPABILITIES, NBWBLKS, bc->nbwblks);
        value = FIELD_DP64(value, BC_CAPABILITIES, MRBWB, bc->mrbwb);
        break;
    case A_BC_MON_CTL:
        value = bc->bc_mon_ctl;
        break;
    case A_BC_MON_CTR_VAL:
        value = bc->bc_mon_ctr_val;
        break;
    case A_BC_ALLOC_CTL:
        value = bc->bc_alloc_ctl;
        break;
    case A_BC_BW_ALLOC:
        BandwidthAllocation *bc_bw_alloc = &bc->bw_allocations[0];
        value = FIELD_DP64(value, BC_BW_ALLOC, Rbwb, bc_bw_alloc->Rbwb);
        value = FIELD_DP64(value, BC_BW_ALLOC, Mweight, bc_bw_alloc->Mweight);
        value = FIELD_DP64(value, BC_BW_ALLOC, sharedAT, bc_bw_alloc->sharedAT);
        value = FIELD_DP64(value, BC_BW_ALLOC, useShared,
                           bc_bw_alloc->useShared);
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR,
                      "%s: out of bounds (addr=0x%x)",
                      __func__, (uint32_t)addr);
    }

    return value;
}

static uint64_t riscv_cbqri_bc_read_wrapper(void *opaque, hwaddr addr,
                                            unsigned size)
{
    uint64_t value = riscv_cbqri_bc_read(opaque, addr & ~0x7UL, 8);
    if (size == 4) {
        if (addr & 0x7) {
            return value >> 32;
        } else {
            return value & 0xffffffff;
        }
    }
    return value;
}

static void riscv_cbqri_bc_write_wrapper(void *opaque, hwaddr addr,
                                             uint64_t value, unsigned size)
{
    if (size == 4) {
        uint64_t reg = riscv_cbqri_bc_read(opaque, addr & ~0x7UL, 8);
        if (addr & 0x7) {
            value = value << 32 | (reg & 0xffffffff);
        } else {
            value = value | (reg & ~0xffffffffUL);
        }
    }
    riscv_cbqri_bc_write(opaque, addr & ~0x7UL, value, 8);
}


static const MemoryRegionOps riscv_cbqri_bc_ops = {
    .read = riscv_cbqri_bc_read_wrapper,
    .write = riscv_cbqri_bc_write_wrapper,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 8,
    .impl.min_access_size = 4,
    .impl.max_access_size = 8,
};

static void riscv_cbqri_bc_realize(DeviceState *dev, Error **errp)
{
    RiscvCbqriBandwidthState *bc = RISCV_CBQRI_BC(dev);
    unsigned int bw_alloc_size;
    unsigned int rcid, at;

    if (!bc->nb_rcids) {
        error_setg(errp, "max_rcids must be at least 1");
        return;
    }

    if (!bc->rqsc_resource_copies) {
        error_setg(errp, "rqsc-resource-copies must be nonzero");
        return;
    }
    if (bc->supports_at_custom && !bc->supports_at_data) {
        error_setg(errp, "at_custom requires at_data");
        return;
    }

    if (!bc->mmio_base) {
        error_setg(errp, "mmio_base property not set");
        return;
    }

    assert(bc->mon_counters == NULL);
    bc->mon_counters = g_new0(MonitorCounter, bc->nb_mcids);

    assert(bc->bw_allocations == NULL);
    bw_alloc_size = 1 + bc->nb_rcids * get_num_ats(bc);
    bc->bw_allocations = g_new0(BandwidthAllocation, bw_alloc_size);

    for (rcid = 0; rcid < bc->nb_rcids; rcid++) {
        for (at = 0; at < get_num_ats(bc); at++) {
            g_autofree char *name = NULL;
            unsigned int index = rcid * get_num_ats(bc) + at;

            if (!bandwidth_at_supported(bc, at)) {
                continue;
            }
            name = g_strdup_printf("effective-allocation[%u][%u]", rcid, at);
            object_property_add(OBJECT(dev), name, "uint64",
                                bandwidth_get_effective_alloc, NULL, NULL,
                                GUINT_TO_POINTER(index));
        }
    }

    memory_region_init_io(&bc->mmio, OBJECT(dev), &riscv_cbqri_bc_ops,
                          bc, TYPE_RISCV_CBQRI_BC".mmio", 4 * 1024);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &bc->mmio);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, bc->mmio_base);
}

static void riscv_cbqri_bc_reset(DeviceState *dev)
{
    RiscvCbqriBandwidthState *bc = RISCV_CBQRI_BC(dev);

    BandwidthAllocation *root;
    unsigned int num_ats = get_num_ats(bc);
    uint32_t default_at;

    bc->bc_mon_ctl = 0;
    bc->bc_alloc_ctl = 0;
    memset(bc->bw_allocations, 0,
           (1 + bc->nb_rcids * num_ats) * sizeof(*bc->bw_allocations));

    /*
     * Non-zero RCIDs reset to unique inactive entries in extension mode.
     * Their reset state remains UNSPECIFIED in CBQRI 1.0 mode.
     *
     * Keep RCID 0 active. It is the only competitor at reset and can use
     * all bandwidth. A legacy controller also reserves its full budget.
     */
    default_at = bc->supports_at_code && !bc->supports_at_data ?
                 BC_AT_CODE : BC_AT_DATA;
    root = get_bw_alloc(bc, 0, default_at);
    root->Rbwb = bc->supports_inactive_entry ? 0 : bc->mrbwb;
    root->Mweight = UINT8_MAX;
    if (bc->supports_at_data && bc->supports_at_code) {
        root = get_bw_alloc(bc, 0, BC_AT_CODE);
        root->useShared = true;
        root->sharedAT = BC_AT_DATA;
    }
    if (bc->supports_at_custom) {
        root = get_bw_alloc(bc, 0, BC_AT_CUSTOM);
        root->useShared = true;
        root->sharedAT = BC_AT_DATA;
    }
}

static const Property riscv_cbqri_bc_properties[] = {
    DEFINE_PROP_UINT64("mmio_base", RiscvCbqriBandwidthState, mmio_base, 0),
    DEFINE_PROP_STRING("target", RiscvCbqriBandwidthState, target),

    DEFINE_PROP_UINT16("max_mcids", RiscvCbqriBandwidthState, nb_mcids, 256),
    DEFINE_PROP_UINT16("max_rcids", RiscvCbqriBandwidthState, nb_rcids, 64),
    DEFINE_PROP_UINT16("nbwblks", RiscvCbqriBandwidthState, nbwblks, 1024),
    DEFINE_PROP_UINT16("mrbwb", RiscvCbqriBandwidthState, mrbwb, 819),

    DEFINE_PROP_BOOL("at_data", RiscvCbqriBandwidthState,
                     supports_at_data, true),
    DEFINE_PROP_BOOL("at_code", RiscvCbqriBandwidthState,
                     supports_at_code, true),
    DEFINE_PROP_UINT8("rqsc-resource-copies", RiscvCbqriBandwidthState,
                      rqsc_resource_copies, 1),
    DEFINE_PROP_BOOL("at_custom", RiscvCbqriBandwidthState,
                     supports_at_custom, false),

    DEFINE_PROP_BOOL("alloc_op_config_limit", RiscvCbqriBandwidthState,
                     supports_alloc_op_config_limit, true),
    DEFINE_PROP_BOOL("alloc_op_read_limit", RiscvCbqriBandwidthState,
                     supports_alloc_op_read_limit, true),

    DEFINE_PROP_BOOL("inactive-entry", RiscvCbqriBandwidthState,
                     supports_inactive_entry, false),
    DEFINE_PROP_UINT16("fail-inactive-rcid", RiscvCbqriBandwidthState,
                       fail_inactive_rcid, UINT16_MAX),
    DEFINE_PROP_UINT8("fail-inactive-at", RiscvCbqriBandwidthState,
                      fail_inactive_at, BC_AT_CODE),
    DEFINE_PROP_BOOL("fail-inactive-once", RiscvCbqriBandwidthState,
                     fail_inactive_once, false),
    DEFINE_PROP_UINT32("fail-inactive-count", RiscvCbqriBandwidthState,
                      fail_inactive_count, 0),
    DEFINE_PROP_UINT16("fail-active-rcid", RiscvCbqriBandwidthState,
                      fail_active_rcid, UINT16_MAX),
    DEFINE_PROP_UINT8("fail-active-at", RiscvCbqriBandwidthState,
                     fail_active_at, BC_AT_CODE),
    DEFINE_PROP_UINT32("fail-active-count", RiscvCbqriBandwidthState,
                      fail_active_count, 0),
    DEFINE_PROP_UINT32("fail-active-rbwb", RiscvCbqriBandwidthState,
                      fail_active_rbwb, UINT32_MAX),
    DEFINE_PROP_UINT32("fail-active-mweight", RiscvCbqriBandwidthState,
                      fail_active_mweight, UINT32_MAX),
    DEFINE_PROP_BOOL("fail-active-after-update", RiscvCbqriBandwidthState,
                     fail_active_after_update, false),

    DEFINE_PROP_BOOL("mon_op_config_event", RiscvCbqriBandwidthState,
                     supports_mon_op_config_event, true),
    DEFINE_PROP_BOOL("mon_op_read_counter", RiscvCbqriBandwidthState,
                     supports_mon_op_read_counter, true),

    DEFINE_PROP_BOOL("mon_evt_id_none", RiscvCbqriBandwidthState,
                     supports_mon_evt_id_none, true),
    DEFINE_PROP_BOOL("mon_evt_id_rdwr_count", RiscvCbqriBandwidthState,
                     supports_mon_evt_id_rdwr_count, true),
    DEFINE_PROP_BOOL("mon_evt_id_rdonly_count", RiscvCbqriBandwidthState,
                     supports_mon_evt_id_rdonly_count, true),
    DEFINE_PROP_BOOL("mon_evt_id_wronly_count", RiscvCbqriBandwidthState,
                     supports_mon_evt_id_wronly_count, true),
};

static void riscv_cbqri_bc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    dc->realize = riscv_cbqri_bc_realize;
    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
    dc->desc = "RISC-V CBQRI Bandwidth Controller";
    device_class_set_props(dc, riscv_cbqri_bc_properties);
    device_class_set_legacy_reset(dc, riscv_cbqri_bc_reset);
    dc->user_creatable = true;
}

static const TypeInfo riscv_cbqri_bc_info = {
    .name          = TYPE_RISCV_CBQRI_BC,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(RiscvCbqriBandwidthState),
    .class_init    = riscv_cbqri_bc_class_init,
};

static void riscv_cbqri_bc_register_types(void)
{
    type_register_static(&riscv_cbqri_bc_info);
}

DeviceState *riscv_cbqri_bc_create(hwaddr addr,
                                   const RiscvCbqriBandwidthCaps *caps,
                                   const char *target_name)
{
    DeviceState *dev = qdev_new(TYPE_RISCV_CBQRI_BC);

    qdev_prop_set_uint64(dev, "mmio_base", addr);
    qdev_prop_set_string(dev, "target", target_name);
    qdev_prop_set_uint16(dev, "max_mcids", caps->nb_mcids);
    qdev_prop_set_uint16(dev, "max_rcids", caps->nb_rcids);
    qdev_prop_set_uint16(dev, "mrbwb", caps->mrbwb);
    qdev_prop_set_uint16(dev, "nbwblks", caps->nbwblks);

    qdev_prop_set_bit(dev, "at_data",
                      caps->supports_at_data);
    qdev_prop_set_bit(dev, "at_code",
                      caps->supports_at_code);
    qdev_prop_set_bit(dev, "alloc_op_config_limit",
                      caps->supports_alloc_op_config_limit);
    qdev_prop_set_bit(dev, "alloc_op_read_limit",
                      caps->supports_alloc_op_read_limit);
    qdev_prop_set_bit(dev, "inactive-entry",
                      caps->supports_inactive_entry);
    qdev_prop_set_bit(dev, "mon_op_config_event",
                      caps->supports_mon_op_config_event);
    qdev_prop_set_bit(dev, "mon_op_read_counter",
                      caps->supports_mon_op_read_counter);
    qdev_prop_set_bit(dev, "mon_evt_id_none",
                      caps->supports_mon_evt_id_none);
    qdev_prop_set_bit(dev, "mon_evt_id_rdwr_count",
                      caps->supports_mon_evt_id_rdwr_count);
    qdev_prop_set_bit(dev, "mon_evt_id_rdonly_count",
                      caps->supports_mon_evt_id_rdonly_count);
    qdev_prop_set_bit(dev, "mon_evt_id_wronly_count",
                      caps->supports_mon_evt_id_wronly_count);

    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);

    return dev;
}

void get_bc_details(DeviceState *ds, const char *type, RQSC *rqsc)
{
    if (strcmp(type, TYPE_RISCV_CBQRI_BC) == 0) {
        RiscvCbqriBandwidthState *bcs = RISCV_CBQRI_BC(ds);
        (rqsc)->controllerType = 1;
        (rqsc)->mmio_base = bcs->mmio_base;
        (rqsc)->rcidCount = bcs->nb_rcids;
        (rqsc)->mcidCount = bcs->nb_mcids;
        rqsc->resource_count = bcs->rqsc_resource_copies;
    }
}

type_init(riscv_cbqri_bc_register_types)
