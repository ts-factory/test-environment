/* SPDX-License-Identifier: Apache-2.0 */
/** @file
 * @brief Unix TA Traffic Control qdisc configuration support
 *
 * Root and clsact qdisc instances of an interface: the kernel state read
 * once per configuration group, the pending changes of a group and the
 * kinds the agent can create.
 *
 * Copyright (C) 2018-2022 OKTET Labs Ltd. All rights reserved.
 */

#ifndef __TE_AGENTS_UNIX_CONF_CONF_QDISC_H_
#define __TE_AGENTS_UNIX_CONF_CONF_QDISC_H_

#include "te_config.h"
#include "te_defs.h"
#include "te_errno.h"
#include "te_kvpair.h"
#include "te_vector.h"
#include "rcf_common.h"
#include "rcf_pch_tree.h"

#include <netlink/route/qdisc.h>

/** Parents of the qdiscs managed by the agent (instance names) */
typedef enum conf_qdisc_parent {
    /** "root" */
    CONF_QDISC_PARENT_ROOT,
    /** "clsact" */
    CONF_QDISC_PARENT_CLSACT,
    /** Number of supported qdisc parents */
    CONF_QDISC_PARENT_NUM,
} conf_qdisc_parent;

/** Number of priorities of the mqprio map (TC_QOPT_BITMASK + 1) */
#define CONF_MQPRIO_PRIOS   16

/** Maximum number of mqprio traffic classes (TC_QOPT_MAX_QUEUE) */
#define CONF_MQPRIO_MAX_TC  16

/** mqprio mode (TCA_MQPRIO_MODE) */
typedef enum conf_mqprio_mode {
    /** Not sent */
    CONF_MQPRIO_MODE_NONE,
    /** TC_MQPRIO_MODE_DCB */
    CONF_MQPRIO_MODE_DCB,
    /** TC_MQPRIO_MODE_CHANNEL */
    CONF_MQPRIO_MODE_CHANNEL,
} conf_mqprio_mode;

/** mqprio shaper (TCA_MQPRIO_SHAPER) */
typedef enum conf_mqprio_shaper {
    /** Not sent */
    CONF_MQPRIO_SHAPER_NONE,
    /** TC_MQPRIO_SHAPER_DCB */
    CONF_MQPRIO_SHAPER_DCB,
    /** TC_MQPRIO_SHAPER_BW_RATE */
    CONF_MQPRIO_SHAPER_BW_RLIMIT,
} conf_mqprio_shaper;

/**
 * mqprio configuration of a root qdisc. All zeros is the state of a qdisc
 * of another kind: no TCs; mode, shaper and rates not sent.
 */
typedef struct conf_mqprio {
    /** Hardware offload: requested, or read, what the driver left */
    bool hw;
    /** Mode */
    conf_mqprio_mode mode;
    /** Shaper */
    conf_mqprio_shaper shaper;
    /** Number of TCs */
    uint8_t num_tc;
    /** TC of a priority */
    uint8_t map[CONF_MQPRIO_PRIOS];
    /** Number of Tx queues of a TC */
    uint16_t count[CONF_MQPRIO_MAX_TC];
    /** First Tx queue of a TC */
    uint16_t offset[CONF_MQPRIO_MAX_TC];
    /** Minimum rates are sent */
    bool send_min_rate;
    /** Maximum rates are sent */
    bool send_max_rate;
    /** Minimum rates of TCs, bytes/s */
    uint64_t min_rate[CONF_MQPRIO_MAX_TC];
    /** Maximum rates of TCs, bytes/s */
    uint64_t max_rate[CONF_MQPRIO_MAX_TC];
} conf_mqprio;

/** State of one qdisc instance: read from the kernel, or pending */
typedef struct conf_qdisc {
    /**
     * Read: the qdisc exists and is not the kernel default; pending: it
     * is wanted
     */
    bool present;
    /** Pending: delete it */
    bool del;
    /**
     * Pending: added after a delete in the same group, so the current
     * qdisc is replaced, never changed. Configurator never sends a local
     * delete and add in one group (it refuses the delete because of the
     * read-only children), so only a hand-made RCF group gets here;
     * untested
     */
    bool fresh;
    /** Kind (instance value) */
    char kind[RCF_MAX_NAME];
    /** Kernel handle (@c 0: default root, or not created yet) */
    uint32_t handle;
    /**
     * Read: libnl object of the dump (@c NULL if it cannot be copied);
     * pending: @c NULL, the commit dumps again
     */
    struct rtnl_qdisc *nl;
    /**
     * Parameter name -> value: read, the kernel values of every parameter
     * of the kind; pending, those values with the ones set in the group
     */
    te_kvpair_h params;
    /**
     * mqprio configuration: read, as the kernel reports it (zeros for
     * other kinds); pending, with the values set in the group, whatever
     * the kind (it is checked at commit)
     */
    conf_mqprio mqprio;
} conf_qdisc;

/** A qdisc attached below the root qdisc (e.g. one per Tx queue) */
typedef struct conf_qdisc_child {
    /** Parent class handle */
    uint32_t parent;
    /** Kind */
    char kind[RCF_MAX_NAME];
    /** Packets sent (TCA_STATS2) */
    uint64_t packets;
    /** Bytes sent (TCA_STATS2) */
    uint64_t bytes;
} conf_qdisc_child;

/** Qdiscs of an interface read in one configuration group */
typedef struct conf_qdisc_read {
    /** Status of the read */
    te_errno rc;
    /** Root and clsact */
    conf_qdisc qdisc[CONF_QDISC_PARENT_NUM];
    /**
     * conf_qdisc_child of every dumped qdisc whose parent major is the
     * root's
     */
    te_vec children;
} conf_qdisc_read;

/**
 * Build the libnl qdisc of a create or change request from a pending
 * state.
 *
 * @param q         Pending state.
 * @param if_name   Interface name.
 * @param cur       Kernel qdisc that is changed or replaced (parameters
 *                  equal to its values are not changes), or @c NULL.
 * @param lenient   The kind of @p cur is switched: parameters that do not
 *                  belong to the new kind are skipped, as they are left
 *                  from the old kind.
 * @param[out] nl   New libnl qdisc (to be put by the caller).
 *
 * @return Status code.
 */
typedef te_errno conf_qdisc_build_fn(const conf_qdisc *q, const char *if_name,
                                     const conf_qdisc *cur, bool lenient,
                                     struct rtnl_qdisc **nl);

/** A qdisc kind the agent can create */
typedef struct conf_qdisc_kind_ops {
    /** Kind */
    const char *name;
    /** Where it can be created */
    conf_qdisc_parent parent;
    /** The kernel changes it in place (the kind has a change operation) */
    bool can_change;
    /** Request builder */
    conf_qdisc_build_fn *build;
} conf_qdisc_kind_ops;

/**
 * Find the operations of a qdisc kind.
 *
 * @param kind      Kind.
 * @param parent    Where the qdisc is.
 *
 * @return Operations, or @c NULL if the agent cannot create the kind
 *         there.
 */
extern const conf_qdisc_kind_ops *conf_qdisc_kind_ops_find(
                                      const char *kind,
                                      conf_qdisc_parent parent);

/**
 * Get the qdiscs of an interface, reading them from the kernel once per
 * configuration group.
 *
 * @param gid       Group identifier.
 * @param if_name   Interface name.
 * @param[out] r    Location for the qdiscs (owned by the group).
 *
 * @return Status code of the read.
 * @retval TE_ENOENT    The interface does not exist.
 */
extern te_errno conf_qdisc_read_group(unsigned int gid, const char *if_name,
                                      conf_qdisc_read **r);

/**
 * Forget the qdiscs of an interface read in a group, so that the next
 * conf_qdisc_read_group() reads them again.
 *
 * @param gid       Group identifier.
 * @param if_name   Interface name.
 */
extern void conf_qdisc_read_invalidate(unsigned int gid, const char *if_name);

/**
 * Get the state of a qdisc instance: the pending one if the instance is
 * changed in this group, else the kernel's.
 *
 * @param ctx       Context of a request to the instance or to a node
 *                  below it.
 * @param[out] q    Location for the state (owned by the group).
 *
 * @return Status code.
 * @retval TE_ENOENT    The qdisc does not exist, is not being added or
 *                      is being deleted.
 */
extern te_errno conf_qdisc_current(const ta_conf_ctx *ctx,
                                   const conf_qdisc **q);

/**
 * Get the pending state of a qdisc instance for modification, starting
 * it as a copy of the kernel state if the instance has not been changed
 * in this group yet. Nothing is sent to the kernel until the commit of
 * the instance.
 *
 * @param ctx       Context of a request to the instance or to a node
 *                  below it.
 * @param[out] q    Location for the pending state (owned by the group).
 *
 * @return Status code.
 * @retval TE_ENOENT    The qdisc does not exist and is not being added,
 *                      or is being deleted.
 */
extern te_errno conf_qdisc_pending(const ta_conf_ctx *ctx, conf_qdisc **q);

/**
 * Register the Traffic Control subtree of interfaces with its qdisc
 * instances.
 *
 * @return Status code.
 */
extern te_errno conf_qdisc_init(void);

#endif /* __TE_AGENTS_UNIX_CONF_CONF_QDISC_H_ */
