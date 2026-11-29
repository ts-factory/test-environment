/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Tx queues of an interface
 *
 * @defgroup tapi_conf_txq Tx queues
 * @ingroup tapi_conf
 * @{
 *
 * The Tx queues of an interface, @c /agent/interface/tc/txq (see
 * @c doc/cm/cm_tc.yml): every real Tx queue of the interface, with the
 * qdisc the root qdisc attaches to the queue and its counters, the
 * traffic class of the queue, its watchdog timeouts and its XPS CPU mask.
 *
 * The queues are volatile: Configurator synchronizes a volatile instance
 * on every find and get, so each value is read from the agent when it is
 * got. The find of a leaf synchronizes only the leaf, and fails for a
 * queue the database does not have yet (one added by a change of the
 * channels): the functions that read one queue synchronize the list of
 * queues first. Those that read every queue count them with a pattern
 * find, which synchronizes the list itself, and then read the queues one
 * after another, not at one moment: their snapshots suit a comparison
 * before and after a send on an interface that is otherwise idle.
 *
 * The counters are those of the qdisc of the queue. A queue has one only
 * under an mq or mqprio root, the kinds with a class per Tx queue: under
 * a root of another kind (netem, tbf), on a single-queue device or on a
 * device without a qdisc of its own (veth), tapi_cfg_txq_qdisc_get()
 * reads @c "" and the counters read @c 0. The qdiscs of the queues are
 * re-created with the root qdisc, and their counters start from @c 0 then:
 * compare readings taken under one root.
 *
 * The functions that fill vectors take vectors initialized with
 * @c TE_VEC_INIT(uint64_t). They replace the elements, one per
 * queue indexed by the queue number, and leave the vectors empty on
 * failure. The caller frees the vectors with te_vec_free().
 */

#ifndef __TE_TAPI_CFG_TXQ_H__
#define __TE_TAPI_CFG_TXQ_H__

#include "te_defs.h"
#include "te_errno.h"
#include "te_vector.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Get the number of Tx queues of an interface.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[out] n        Number of Tx queues.
 *
 * @return Status code.
 */
extern te_errno tapi_cfg_txq_count(const char *ta, const char *if_name,
                                   unsigned int *n);

/**
 * Get the counters of the qdisc of a Tx queue.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  txq      Queue number.
 * @param[out] packets  Packets sent, or @c NULL.
 * @param[out] bytes    Bytes sent, or @c NULL.
 *
 * @return Status code.
 * @retval TE_ENOENT    The interface has no such queue.
 */
extern te_errno tapi_cfg_txq_stats_get(const char *ta, const char *if_name,
                                       unsigned int txq, uint64_t *packets,
                                       uint64_t *bytes);

/**
 * Get the counters of the qdiscs of every Tx queue, read one queue
 * after another.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[out] packets  Vector of @c uint64_t for the packets sent by
 *                      every queue, or @c NULL.
 * @param[out] bytes    Vector of @c uint64_t for the bytes sent by every
 *                      queue, or @c NULL.
 *
 * @return Status code.
 * @retval TE_EINVAL    A vector is not a vector of @c uint64_t.
 */
extern te_errno tapi_cfg_txq_stats_get_all(const char *ta,
                                           const char *if_name,
                                           te_vec *packets, te_vec *bytes);

/**
 * Get the kind of the qdisc of a Tx queue.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  txq      Queue number.
 * @param[out] kind     Kind, or @c "" if the queue has no qdisc (to be
 *                      freed by the caller).
 *
 * @return Status code.
 * @retval TE_ENOENT    The interface has no such queue.
 */
extern te_errno tapi_cfg_txq_qdisc_get(const char *ta, const char *if_name,
                                       unsigned int txq, char **kind);

/**
 * Get the traffic class of a Tx queue, as sysfs reports it.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  txq      Queue number.
 * @param[out] tc       Traffic class: @c 0 if the device has no traffic
 *                      classes; for a queue of a subordinate device,
 *                      which the kernel reports as
 *                      @c "\<tc\>-\<subordinate\>", its traffic class;
 *                      @c -1 only if the kernel does not report it (a
 *                      single-queue device, a queue outside every traffic
 *                      class).
 *
 * @return Status code.
 * @retval TE_ENOENT    The interface has no such queue.
 */
extern te_errno tapi_cfg_txq_traffic_class_get(const char *ta,
                                               const char *if_name,
                                               unsigned int txq, int *tc);

/**
 * Get the number of transmit watchdog timeouts of a Tx queue.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  txq      Queue number.
 * @param[out] n        Number of timeouts (@c 0 if the kernel does not
 *                      report it).
 *
 * @return Status code.
 * @retval TE_ENOENT    The interface has no such queue.
 */
extern te_errno tapi_cfg_txq_tx_timeout_get(const char *ta,
                                            const char *if_name,
                                            unsigned int txq, uint64_t *n);

/**
 * Get the number of transmit watchdog timeouts of every Tx queue, read
 * one queue after another.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[out] n        Vector of @c uint64_t for the timeouts of every
 *                      queue.
 *
 * @return Status code.
 * @retval TE_EINVAL    @p n is not a vector of @c uint64_t.
 */
extern te_errno tapi_cfg_txq_tx_timeout_get_all(const char *ta,
                                                const char *if_name,
                                                te_vec *n);

/**
 * Get the XPS CPU mask of a Tx queue, as sysfs prints it: groups of up
 * to 8 hexadecimal digits separated by commas, zero-padded per group, so
 * that a mask which maps no CPU is all zeros (@c "0", @c "00",
 * @c "00000000,00000000" depending on the number of CPUs; see
 * tapi_cfg_txq_xps_cpus_is_empty()).
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  txq      Queue number.
 * @param[out] mask     Mask, or @c "" if the kernel does not provide it (a
 *                      single-queue device, no @c CONFIG_XPS, a queue
 *                      outside every traffic class under mqprio); to be
 *                      freed by the caller.
 *
 * @return Status code.
 * @retval TE_ENOENT    The interface has no such queue.
 */
extern te_errno tapi_cfg_txq_xps_cpus_get(const char *ta,
                                          const char *if_name,
                                          unsigned int txq, char **mask);

/**
 * Set the XPS CPU mask of a Tx queue.
 *
 * The mask is not restored by a configuration rollback: the kernel drops
 * every XPS map of a device whenever its number of traffic classes is
 * set (every mqprio add, replace or remove), and a driver sets the maps
 * again only when it rebuilds its queues.
 *
 * @param[in] ta        Test Agent.
 * @param[in] if_name   Interface name.
 * @param[in] txq       Queue number.
 * @param[in] mask      Mask in the sysfs format; @c "0" clears the map, so
 *                      that the kernel chooses the queue of a packet by its
 *                      flow hash within the traffic class.
 *
 * @return Status code.
 * @retval TE_ENOENT    The interface has no such queue, or the kernel
 *                      provides no mask for it (a single-queue device, no
 *                      @c CONFIG_XPS).
 * @retval TE_EINVAL    The queue is outside every traffic class under
 *                      mqprio.
 */
extern te_errno tapi_cfg_txq_xps_cpus_set(const char *ta,
                                          const char *if_name,
                                          unsigned int txq,
                                          const char *mask);

/**
 * Check whether an XPS CPU mask maps no CPU.
 *
 * @param mask      Mask as tapi_cfg_txq_xps_cpus_get() returns it.
 *
 * @return @c true if @p mask is @c NULL, @c "" or made of zeros and
 *         commas.
 */
extern bool tapi_cfg_txq_xps_cpus_is_empty(const char *mask);

/**
 * Clear the XPS CPU maps of every Tx queue of an interface, so that
 * packets spread over the queues of a traffic class by their flow hash.
 * Queues whose mask is already empty are left alone.
 *
 * @param[in] ta        Test Agent.
 * @param[in] if_name   Interface name.
 *
 * @return Status code.
 */
extern te_errno tapi_cfg_txq_xps_clear_all(const char *ta,
                                           const char *if_name);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* !__TE_TAPI_CFG_TXQ_H__ */

/**@} <!-- END tapi_conf_txq --> */
