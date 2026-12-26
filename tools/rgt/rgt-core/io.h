/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2004-2023 OKTET Labs Ltd. All rights reserved. */
/** @file
 * @brief RGT core: I/O functions.
 *
 * Auxiliary functions for I/O operations.
 */

#ifndef __TE_RGT_CORE_IO_H__
#define __TE_RGT_CORE_IO_H__

#include <stdio.h>
#include <obstack.h>

#if HAVE_UNISTD_H
#include <unistd.h>
#endif

#include "te_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Modes of reading raw log file */
typedef enum rgt_io_mode {
    RGT_IO_MODE_BLK, /**< Blocking mode. Read operation in this mode
                          blocks caller until all bytes read */
    RGT_IO_MODE_NBLK, /**< Nonblocking mode. If number of bytes caller
                           wants to read less than actually available
                           in file, it reads only them without waiting
                           for more data. */
} rgt_io_mode_t;

/**
 * Attempts to read up to count bytes from file descriptor fd into
 * the buffer starting at buf.
 * If read_mode equals to RMODE_BLOCKING and there is not enough data
 * in file it blocks until count bytes available for read.
 * If read_mode equals to RMODE_NONBLOCKING it doesn't block in any cases.
 *
 * @param  fd            File descriptor used for reading.
 * @param  buf           Pointer to the user specified buffer.
 * @param  count         Number of bytes user wants to be read.
 * @param  io_mode       Blocking or non-blocking mode of reading should be used.
 * @param  rawlog_fname  Name of file which is used for reading.
 *
 * @return  Number of bytes read is returned.
 *
 * @retval n > 0 operation successfully completed.
 * @retval 0     An error occurs, or the end-of-file is reached, or inode of file changed.
 *               User has to check it with feof() or ferror().
 */
extern size_t universal_read(FILE *fd, void *buf, size_t count,
                             rgt_io_mode_t io_mode, const char *rawlog_fname);

/**
 * Get the length of a multibyte UTF-8 character at the start of a string.
 *
 * @param str       String to check.
 *
 * @return Number of bytes in the character, or @c 0 if the string does not
 *         start with a valid multibyte character that is allowed in XML.
 *         A C1 control character (U+0080 to U+009F) gives @c 0 too.
 */
extern size_t utf8_multibyte_len(const char *str);

/**
 * Output a string, encoding XML special characters.
 *
 * Valid UTF-8 characters are output as is, except for control ones. Any
 * other non-printable byte is output as @c <0xNN>.
 *
 * @param obstk     Obstack structure for string output (if NULL, it will
 *                  be written to rgt_ctx.out_fd).
 * @param str       String to process and output.
 * @param attr_val  Whether the string is an attribute value of some TAG?
 */
extern void write_xml_string(struct obstack *obstk, const char *str,
                             bool attr_val);

#ifdef __cplusplus
}
#endif

#endif /* __TE_RGT_CORE_IO_H__ */

