/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Tx queues of an interface
 *
 * Tx queues of an interface: the qdisc counters, traffic class, watchdog
 * timeouts and XPS CPU mask of every queue.
 */

#define TE_LGR_USER     "TAPI CFG txq"

#include "te_config.h"

#include "conf_api.h"
#include "logger_api.h"
#include "te_vector.h"

#include "tapi_cfg_txq.h"

/** OID format of the Tx queues of an interface (Test Agent, interface) */
#define TXQ_ALL_FMT     "/agent:%s/interface:%s/tc:/txq:"

/** OID format of a Tx queue (Test Agent, interface, queue) */
#define TXQ_FMT         TXQ_ALL_FMT "%u"

/**
 * Synchronize the list of Tx queues of an interface, with their leaves,
 * before a get from one queue: the find of a leaf synchronizes only the
 * leaf, and fails if the database does not have its queue yet. The
 * instance names must match: an empty one matches nothing.
 *
 * @param ta        Test Agent.
 * @param if_name   Interface name.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_txq_sync(const char *ta, const char *if_name)
{
    te_errno rc;

    rc = cfg_synchronize_fmt(true, TXQ_ALL_FMT "*", ta, if_name);
    if (rc != 0)
    {
        ERROR("Failed to synchronize the Tx queues of %s on %s: %r",
              if_name, ta, rc);
    }

    return rc;
}

/**
 * Check that a vector, if any, is a vector of @c uint64_t and remove its
 * elements.
 *
 * @param vec       Vector or @c NULL.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_txq_vec_reset(te_vec *vec)
{
    if (vec == NULL)
        return 0;

    if (vec->element_size != sizeof(uint64_t))
    {
        ERROR("%s(): the vector is not initialized for uint64_t", __func__);
        return TE_RC(TE_TAPI, TE_EINVAL);
    }

    te_vec_reset(vec);
    return 0;
}

/**
 * Get the counters of the qdisc of a Tx queue the Configurator database
 * has.
 *
 * @param[in]  ta       Test Agent.
 * @param[in]  if_name  Interface name.
 * @param[in]  txq      Queue number.
 * @param[out] packets  Packets sent, or @c NULL.
 * @param[out] bytes    Bytes sent, or @c NULL.
 *
 * @return Status code.
 */
static te_errno
tapi_cfg_txq_stats_read(const char *ta, const char *if_name, unsigned int txq,
                        uint64_t *packets, uint64_t *bytes)
{
    te_errno rc = 0;

    if (packets != NULL)
        rc = cfg_get_uint64(packets, TXQ_FMT "/packets:", ta, if_name, txq);
    if (rc == 0 && bytes != NULL)
        rc = cfg_get_uint64(bytes, TXQ_FMT "/bytes:", ta, if_name, txq);

    return rc;
}

/* See the description in tapi_cfg_txq.h */
te_errno
tapi_cfg_txq_count(const char *ta, const char *if_name, unsigned int *n)
{
    cfg_handle *handles = NULL;
    unsigned int num = 0;
    te_errno rc;

    if (ta == NULL || if_name == NULL || n == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    /* The queues are volatile: the pattern find synchronizes their list */
    rc = cfg_find_pattern_fmt(&num, &handles, TXQ_ALL_FMT "*", ta, if_name);
    free(handles);
    if (TE_RC_GET_ERROR(rc) == TE_ENOENT)
        num = 0;
    else if (rc != 0)
        return rc;

    *n = num;
    return 0;
}

/* See the description in tapi_cfg_txq.h */
te_errno
tapi_cfg_txq_stats_get(const char *ta, const char *if_name, unsigned int txq,
                       uint64_t *packets, uint64_t *bytes)
{
    te_errno rc;

    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_txq_sync(ta, if_name);
    if (rc != 0)
        return rc;

    return tapi_cfg_txq_stats_read(ta, if_name, txq, packets, bytes);
}

/* See the description in tapi_cfg_txq.h */
te_errno
tapi_cfg_txq_stats_get_all(const char *ta, const char *if_name,
                           te_vec *packets, te_vec *bytes)
{
    unsigned int n;
    unsigned int i;
    uint64_t queue_packets;
    uint64_t queue_bytes;
    te_errno rc;

    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_txq_vec_reset(packets);
    if (rc == 0)
        rc = tapi_cfg_txq_vec_reset(bytes);
    if (rc != 0)
        return rc;

    rc = tapi_cfg_txq_count(ta, if_name, &n);
    for (i = 0; rc == 0 && i < n; i++)
    {
        rc = tapi_cfg_txq_stats_read(ta, if_name, i,
                                     packets == NULL ? NULL : &queue_packets,
                                     bytes == NULL ? NULL : &queue_bytes);
        if (rc == 0 && packets != NULL)
            TE_VEC_APPEND(packets, queue_packets);
        if (rc == 0 && bytes != NULL)
            TE_VEC_APPEND(bytes, queue_bytes);
    }

    if (rc != 0)
    {
        tapi_cfg_txq_vec_reset(packets);
        tapi_cfg_txq_vec_reset(bytes);
    }

    return rc;
}

/* See the description in tapi_cfg_txq.h */
te_errno
tapi_cfg_txq_qdisc_get(const char *ta, const char *if_name, unsigned int txq,
                       char **kind)
{
    te_errno rc;

    if (ta == NULL || if_name == NULL || kind == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_txq_sync(ta, if_name);
    if (rc != 0)
        return rc;

    return cfg_get_string(kind, TXQ_FMT "/qdisc:", ta, if_name, txq);
}

/* See the description in tapi_cfg_txq.h */
te_errno
tapi_cfg_txq_traffic_class_get(const char *ta, const char *if_name,
                               unsigned int txq, int *tc)
{
    int32_t val;
    te_errno rc;

    if (ta == NULL || if_name == NULL || tc == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_txq_sync(ta, if_name);
    if (rc != 0)
        return rc;

    rc = cfg_get_int32(&val, TXQ_FMT "/traffic_class:", ta, if_name, txq);
    if (rc != 0)
        return rc;

    *tc = val;
    return 0;
}

/* See the description in tapi_cfg_txq.h */
te_errno
tapi_cfg_txq_tx_timeout_get(const char *ta, const char *if_name,
                            unsigned int txq, uint64_t *n)
{
    te_errno rc;

    if (ta == NULL || if_name == NULL || n == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_txq_sync(ta, if_name);
    if (rc != 0)
        return rc;

    return cfg_get_uint64(n, TXQ_FMT "/tx_timeout:", ta, if_name, txq);
}

/* See the description in tapi_cfg_txq.h */
te_errno
tapi_cfg_txq_tx_timeout_get_all(const char *ta, const char *if_name,
                                te_vec *n)
{
    unsigned int num;
    unsigned int i;
    uint64_t val;
    te_errno rc;

    if (ta == NULL || if_name == NULL || n == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_txq_vec_reset(n);
    if (rc != 0)
        return rc;

    rc = tapi_cfg_txq_count(ta, if_name, &num);
    for (i = 0; rc == 0 && i < num; i++)
    {
        rc = cfg_get_uint64(&val, TXQ_FMT "/tx_timeout:", ta, if_name, i);
        if (rc == 0)
            TE_VEC_APPEND(n, val);
    }

    if (rc != 0)
        te_vec_reset(n);

    return rc;
}

/* See the description in tapi_cfg_txq.h */
te_errno
tapi_cfg_txq_xps_cpus_get(const char *ta, const char *if_name,
                          unsigned int txq, char **mask)
{
    te_errno rc;

    if (ta == NULL || if_name == NULL || mask == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_txq_sync(ta, if_name);
    if (rc != 0)
        return rc;

    return cfg_get_string(mask, TXQ_FMT "/xps_cpus:", ta, if_name, txq);
}

/* See the description in tapi_cfg_txq.h */
te_errno
tapi_cfg_txq_xps_cpus_set(const char *ta, const char *if_name,
                          unsigned int txq, const char *mask)
{
    te_errno rc;

    if (ta == NULL || if_name == NULL || mask == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_txq_sync(ta, if_name);
    if (rc != 0)
        return rc;

    rc = cfg_set_instance_fmt(CFG_VAL(STRING, mask), TXQ_FMT "/xps_cpus:",
                              ta, if_name, txq);
    if (rc != 0)
    {
        ERROR("Failed to set the XPS CPU mask of Tx queue %u of %s on %s "
              "to '%s': %r", txq, if_name, ta, mask, rc);
    }

    return rc;
}

/* See the description in tapi_cfg_txq.h */
bool
tapi_cfg_txq_xps_cpus_is_empty(const char *mask)
{
    if (mask == NULL)
        return true;

    for (; *mask != '\0'; mask++)
    {
        if (*mask != '0' && *mask != ',')
            return false;
    }

    return true;
}

/* See the description in tapi_cfg_txq.h */
te_errno
tapi_cfg_txq_xps_clear_all(const char *ta, const char *if_name)
{
    unsigned int n;
    unsigned int i;
    char *mask;
    te_errno rc;

    if (ta == NULL || if_name == NULL)
        return TE_RC(TE_TAPI, TE_EINVAL);

    rc = tapi_cfg_txq_count(ta, if_name, &n);
    if (rc != 0)
        return rc;

    for (i = 0; i < n; i++)
    {
        rc = cfg_get_string(&mask, TXQ_FMT "/xps_cpus:", ta, if_name, i);
        if (rc != 0)
            return rc;

        if (tapi_cfg_txq_xps_cpus_is_empty(mask))
        {
            free(mask);
            continue;
        }

        RING("Clear the XPS CPU mask '%s' of Tx queue %u of %s on %s", mask,
             i, if_name, ta);
        free(mask);
        rc = cfg_set_instance_fmt(CFG_VAL(STRING, "0"), TXQ_FMT "/xps_cpus:",
                                  ta, if_name, i);
        if (rc != 0)
        {
            ERROR("Failed to clear the XPS CPU mask of Tx queue %u of %s on "
                  "%s: %r", i, if_name, ta, rc);
            return rc;
        }
    }

    return 0;
}
