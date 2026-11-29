/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved. */
/** @file
 * @brief Unix TA Traffic Control Tx queues
 *
 * Tx queues of an interface, listed from sysfs. The qdisc of a queue and
 * its counters come from the qdisc dump of the group (conf_qdisc.c); the
 * traffic class, the watchdog timeouts and the XPS CPU mask of a queue
 * from sysfs. Every leaf is volatile; all but the XPS mask are read-only
 * and read a value or fail with @c TE_ENOENT only, which a
 * synchronization takes as an absent instance.
 */

#define TE_LGR_USER     "Unix Conf TC"

#include "te_config.h"
#if HAVE_CONFIG_H
#include "config.h"
#endif

#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>

#include "te_errno.h"
#include "te_str.h"
#include "te_string.h"
#include "te_vector.h"
#include "logger_api.h"
#include "rcf_pch_tree.h"

#include "conf_common.h"
#include "conf_qdisc.h"
#include "conf_txq.h"

#include <linux/pkt_sched.h>

/** sysfs directory of the queues of an interface (format: interface) */
#define CONF_TXQ_SYS_DIR "/sys/class/net/%s/queues"

/** Prefix of the sysfs directory of a Tx queue in @ref CONF_TXQ_SYS_DIR */
#define CONF_TXQ_DIR_PREFIX "tx-"

/**
 * Size of the buffer a sysfs value of a queue is read into: the longest
 * value a Configurator get may return. An XPS CPU mask takes 9 characters
 * per 32 CPUs, so masks of up to about 3600 CPUs fit; a longer one is
 * truncated by the read and reported as @c "".
 */
#define CONF_TXQ_SYS_VALUE_LEN RCF_MAX_VAL

/** sysfs file of the XPS CPU mask of a Tx queue */
#define CONF_TXQ_XPS_CPUS "xps_cpus"

/**
 * Parse a Tx queue number: an instance name, or the number in the name of
 * a queue directory.
 *
 * @param str       String.
 * @param[out] txq  Location for the number.
 *
 * @return @c true if @p str is a decimal number of @c unsigned @c int.
 */
static bool
conf_txq_parse_num(const char *str, unsigned int *txq)
{
    /* te_strtoui() also takes leading spaces and a sign */
    return isdigit(*str) && te_strtoui(str, 10, txq) == 0;
}

/**
 * Get the interface and the queue of a request to a Tx queue instance.
 *
 * @param ctx           Request context.
 * @param[out] if_name  Interface name.
 * @param[out] txq      Queue number.
 *
 * @return Status code.
 * @retval TE_ENOENT    The instance name is not a queue number, or the
 *                      interface has no such Tx queue.
 */
static te_errno
conf_txq_inst(const ta_conf_ctx *ctx, const char **if_name,
              unsigned int *txq)
{
    char path[RCF_MAX_PATH];
    struct stat st;
    unsigned int n;

    *if_name = ta_conf_ctx_inst(ctx, "interface");
    if (!conf_txq_parse_num(ta_conf_ctx_inst(ctx, "txq"), &n))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    if (te_snprintf(path, sizeof(path),
                    CONF_TXQ_SYS_DIR "/" CONF_TXQ_DIR_PREFIX "%u",
                    *if_name, n) != 0 ||
        stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
        return TE_RC(TE_TA_UNIX, TE_ENOENT);

    *txq = n;
    return 0;
}

/**
 * Read a sysfs value of a Tx queue.
 *
 * @param if_name   Interface name.
 * @param txq       Queue number.
 * @param file      File in the directory of the queue.
 * @param buf       Buffer of @ref CONF_TXQ_SYS_VALUE_LEN bytes.
 *
 * @return @c true if the value is read (a longer one is truncated).
 */
static bool
conf_txq_sys_read(const char *if_name, unsigned int txq, const char *file,
                  char *buf)
{
    return read_sys_value(buf, CONF_TXQ_SYS_VALUE_LEN, false,
                          CONF_TXQ_SYS_DIR "/" CONF_TXQ_DIR_PREFIX "%u/%s",
                          if_name, txq, file) == 0;
}

static int
conf_txq_cmp(const void *a, const void *b)
{
    unsigned int x = *(const unsigned int *)a;
    unsigned int y = *(const unsigned int *)b;

    return x < y ? -1 : x > y;
}

static te_errno
conf_txq_list(const ta_conf_ctx *ctx, te_vec *names)
{
    const char *if_name = ta_conf_ctx_inst(ctx, "interface");
    te_vec queues = TE_VEC_INIT(unsigned int);
    char path[RCF_MAX_PATH];
    struct dirent *ent;
    unsigned int txq;
    unsigned int *q;
    DIR *dir;
    int err;

    if (te_snprintf(path, sizeof(path), CONF_TXQ_SYS_DIR, if_name) != 0)
        return 0;

    dir = opendir(path);
    if (dir == NULL)
    {
        /* No queues to list: the interface is gone, or it is not a netdev */
        if (errno != ENOENT)
            ERROR("Cannot list the Tx queues of %s: %s", if_name,
                  strerror(errno));
        return 0;
    }

    while (true)
    {
        /* At the end of the directory readdir() leaves errno as it is */
        errno = 0;
        ent = readdir(dir);
        if (ent == NULL)
            break;

        if (strncmp(ent->d_name, CONF_TXQ_DIR_PREFIX,
                    strlen(CONF_TXQ_DIR_PREFIX)) == 0 &&
            conf_txq_parse_num(ent->d_name + strlen(CONF_TXQ_DIR_PREFIX),
                               &txq))
            TE_VEC_APPEND(&queues, txq);
    }
    err = errno;
    closedir(dir);

    if (err != 0)
    {
        /* As when the directory cannot be opened: no queues to list */
        ERROR("Cannot list the Tx queues of %s: %s", if_name, strerror(err));
        te_vec_free(&queues);
        return 0;
    }

    te_vec_sort(&queues, conf_txq_cmp);
    TE_VEC_FOREACH(&queues, q)
        te_vec_append_str_fmt(names, "%u", *q);
    te_vec_free(&queues);

    return 0;
}

/**
 * Log a failure to read the qdiscs of an interface once per group: the
 * read is cached for the group, so every leaf of every queue gets the
 * same failure.
 *
 * @param gid       Group identifier.
 * @param if_name   Interface name.
 * @param rc        Status code of the read.
 */
static void
conf_txq_read_error(unsigned int gid, const char *if_name, te_errno rc)
{
    static bool logged = false;
    static unsigned int logged_gid;
    static char logged_if[RCF_MAX_NAME];

    if (logged && gid == logged_gid && strcmp(if_name, logged_if) == 0)
        return;

    ERROR("Failed to read the qdiscs of %s: %r", if_name, rc);
    logged = true;
    logged_gid = gid;
    te_strlcpy(logged_if, if_name, sizeof(logged_if));
}

/**
 * Find the qdisc of a Tx queue in the qdisc dump of the group: under an
 * mq or mqprio root, the one whose parent is the class of the queue,
 * <root major>:<queue + 1>.
 *
 * @param ctx           Request context.
 * @param[out] child    Location for the qdisc (owned by the group), or
 *                      @c NULL if the queue has none (a root of another
 *                      kind, a single-queue or an @c IFF_NO_QUEUE
 *                      device).
 *
 * @return Status code.
 * @retval TE_ENOENT    There is no such queue, or the qdiscs cannot be
 *                      read (logged once per group).
 */
static te_errno
conf_txq_child_get(const ta_conf_ctx *ctx, const conf_qdisc_child **child)
{
    const conf_qdisc_child *c;
    const conf_qdisc *root;
    const char *if_name;
    conf_qdisc_read *r;
    uint32_t root_major;
    unsigned int txq;
    te_errno rc;

    rc = conf_txq_inst(ctx, &if_name, &txq);
    if (rc != 0)
        return rc;

    rc = conf_qdisc_read_group(ta_conf_ctx_gid(ctx), if_name, &r);
    if (rc != 0)
    {
        /*
         * A synchronization stops at the first get that fails with
         * another error, so the leaf is reported absent instead: the
         * rest of the subtree is still synchronized.
         */
        if (TE_RC_GET_ERROR(rc) != TE_ENOENT)
            conf_txq_read_error(ta_conf_ctx_gid(ctx), if_name, rc);
        return TE_RC(TE_TA_UNIX, TE_ENOENT);
    }

    /*
     * Only mq and mqprio have a class per Tx queue. The kind of the
     * default root, which is not an instance, is not kept: it has qdiscs
     * below it only when it is mq.
     */
    *child = NULL;
    root = &r->qdisc[CONF_QDISC_PARENT_ROOT];
    if (root->present && strcmp(root->kind, "mq") != 0 &&
        strcmp(root->kind, "mqprio") != 0)
        return 0;

    root_major = TC_H_MAJ(root->handle);
    TE_VEC_FOREACH(&r->children, c)
    {
        if (TC_H_MAJ(c->parent) == root_major &&
            TC_H_MIN(c->parent) == txq + 1ULL)
        {
            *child = c;
            break;
        }
    }

    return 0;
}

static te_errno
conf_txq_qdisc_get(const ta_conf_ctx *ctx, te_string *val)
{
    const conf_qdisc_child *child;
    te_errno rc;

    rc = conf_txq_child_get(ctx, &child);
    if (rc != 0)
        return rc;

    te_string_append(val, "%s", child == NULL ? "" : child->kind);
    return 0;
}

static te_errno
conf_txq_packets_get(const ta_conf_ctx *ctx, uint64_t *val)
{
    const conf_qdisc_child *child;
    te_errno rc;

    rc = conf_txq_child_get(ctx, &child);
    if (rc != 0)
        return rc;

    *val = child == NULL ? 0 : child->packets;
    return 0;
}

static te_errno
conf_txq_bytes_get(const ta_conf_ctx *ctx, uint64_t *val)
{
    const conf_qdisc_child *child;
    te_errno rc;

    rc = conf_txq_child_get(ctx, &child);
    if (rc != 0)
        return rc;

    *val = child == NULL ? 0 : child->bytes;
    return 0;
}

static te_errno
conf_txq_traffic_class_get(const ta_conf_ctx *ctx, int32_t *val)
{
    char buf[CONF_TXQ_SYS_VALUE_LEN];
    const char *if_name;
    unsigned int txq;
    long int tc;
    te_errno rc;

    rc = conf_txq_inst(ctx, &if_name, &txq);
    if (rc != 0)
        return rc;

    /*
     * The kernel refuses the read on a single-queue device and for a
     * queue outside every traffic class. It prints a queue of a
     * subordinate device as "<tc>-<subordinate>": the leading number is
     * the traffic class.
     */
    *val = -1;
    if (conf_txq_sys_read(if_name, txq, "traffic_class", buf) &&
        isdigit(buf[0]) &&
        te_strtol_raw_silent(buf, NULL, 10, &tc) == 0 && tc <= INT32_MAX)
        *val = tc;

    return 0;
}

static te_errno
conf_txq_tx_timeout_get(const ta_conf_ctx *ctx, uint64_t *val)
{
    char buf[CONF_TXQ_SYS_VALUE_LEN];
    const char *if_name;
    unsigned int txq;
    te_errno rc;

    rc = conf_txq_inst(ctx, &if_name, &txq);
    if (rc != 0)
        return rc;

    if (!conf_txq_sys_read(if_name, txq, "tx_timeout", buf) ||
        !isdigit(buf[0]) || te_str_to_uint64(buf, 10, val) != 0)
        *val = 0;

    return 0;
}

static te_errno
conf_txq_xps_cpus_get(const ta_conf_ctx *ctx, te_string *val)
{
    char buf[CONF_TXQ_SYS_VALUE_LEN];
    const char *if_name;
    unsigned int txq;
    te_errno rc;

    rc = conf_txq_inst(ctx, &if_name, &txq);
    if (rc != 0)
        return rc;

    /*
     * The kernel refuses the read on a single-queue device and for a
     * queue outside every traffic class, and the file is absent without
     * CONFIG_XPS: then the queue has no mask to show.
     */
    if (!conf_txq_sys_read(if_name, txq, CONF_TXQ_XPS_CPUS, buf))
        return 0;

    if (strlen(buf) >= CONF_TXQ_SYS_VALUE_LEN - 1)
    {
        /* The length depends only on the number of CPUs: warn once */
        static bool warned = false;

        if (!warned)
        {
            WARN("The XPS CPU mask of Tx queue %u of %s is longer than %d "
                 "characters, report the masks as empty", txq, if_name,
                 CONF_TXQ_SYS_VALUE_LEN - 1);
            warned = true;
        }
        return 0;
    }

    te_string_append(val, "%s", buf);
    return 0;
}

static te_errno
conf_txq_xps_cpus_set(const ta_conf_ctx *ctx, const char *value)
{
    const char *if_name;
    unsigned int txq;
    te_errno rc;

    rc = conf_txq_inst(ctx, &if_name, &txq);
    if (rc != 0)
        return rc;

    return write_sys_value(value,
                           CONF_TXQ_SYS_DIR "/" CONF_TXQ_DIR_PREFIX "%u/%s",
                           if_name, txq, CONF_TXQ_XPS_CPUS);
}

static const ta_conf_node *const node_txq =
    TA_CONF_LIST("txq", conf_txq_list,
        TA_CONF_RO_STR("qdisc", conf_txq_qdisc_get),
        TA_CONF_RO_UINT64("packets", conf_txq_packets_get),
        TA_CONF_RO_UINT64("bytes", conf_txq_bytes_get),
        TA_CONF_RO_INT32("traffic_class", conf_txq_traffic_class_get),
        TA_CONF_RO_UINT64("tx_timeout", conf_txq_tx_timeout_get),
        TA_CONF_RW_STR("xps_cpus", conf_txq_xps_cpus_get,
                       conf_txq_xps_cpus_set));

/* See the description in conf_txq.h */
te_errno
conf_txq_init(void)
{
    te_errno rc;

    rc = ta_conf_register("/agent/interface/tc", node_txq);
    if (rc != 0)
        return TE_RC(TE_TA_UNIX, rc);

    return 0;
}
