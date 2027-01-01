/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2027 OKTET Labs Ltd. All rights reserved. */
/** @file
 * @brief TAPI Job filters test: long output
 *
 * TAPI Job filters test: long output
 */

/** @page filters-long_output Reading long output through TAPI Job filters
 *
 * @objective Verify that a filter loses nothing of a long output as long
 *            as it is read in time.
 *
 * @param run_size       Number of bytes the job prints in a single run.
 *                       It must fit into the queue of a filter (16 MiB).
 * @param n_runs         Number of times the job is run. All the runs
 *                       together must print more than the queue of a filter
 *                       can hold.
 *
 * @par Scenario:
 *
 */

#define TE_TEST_NAME "filters/long_output"

#include "filters_suite.h"

/* Maximum number of messages to get from the agent at once */
#define MAX_MESSAGES 64

int
main(int argc, char **argv)
{
    rcf_rpc_server *pco_iut = NULL;
    tapi_job_factory_t *factory = NULL;
    unsigned int run_size;
    unsigned int n_runs;

    tapi_job_t *job = NULL;
    tapi_job_channel_t *output_channel = NULL;
    tapi_job_channel_t *filter = NULL;
    tapi_job_buffer_t *buffers = NULL;
    unsigned int count = 0;

    te_string cmd = TE_STRING_INIT;
    tapi_job_status_t status;
    unsigned int i;

    TEST_START;

    TEST_GET_PCO(pco_iut);
    TEST_GET_UINT_PARAM(run_size);
    TEST_GET_UINT_PARAM(n_runs);

    TEST_STEP("Create a job that prints @p run_size bytes, with a readable "
              "filter on its stdout");
    CHECK_RC(tapi_job_factory_rpc_create(pco_iut, &factory));

    te_string_append(&cmd, "head -c %u /dev/zero | tr '\\0' x", run_size);
    CHECK_RC(tapi_job_simple_create(factory, &(tapi_job_simple_desc_t){
                .program = "/bin/sh",
                .argv = (const char *[]){"sh", "-c", cmd.ptr, NULL},
                .job_loc = &job,
                .stdout_loc = &output_channel,
                .filters = TAPI_JOB_SIMPLE_FILTERS(
                    {.readable = true,
                     .use_stdout = true,
                     .filter_var = &filter,
                    }),
            }));

    TEST_STEP("Run the job @p n_runs times, reading the whole output of "
              "a run before the next one");
    for (i = 0; i < n_runs; i++)
    {
        size_t received = 0;
        bool eos = false;

        CHECK_RC(tapi_job_start(job));
        CHECK_RC(tapi_job_wait(job, -1, &status));
        if (status.type != TAPI_JOB_STATUS_EXITED || status.value != 0)
            TEST_VERDICT("The job did not terminate correctly");

        while (!eos)
        {
            unsigned int j;

            count = MAX_MESSAGES;
            CHECK_RC(tapi_job_receive_many(TAPI_JOB_CHANNEL_SET(filter), -1,
                                           &buffers, &count));

            for (j = 0; j < count; j++)
            {
                if (buffers[j].dropped != 0)
                {
                    ERROR("%u messages are dropped in run %u",
                          buffers[j].dropped, i);
                    TEST_VERDICT("The filter dropped messages although its "
                                 "queue had room for them");
                }

                received += buffers[j].data.len;
                eos = buffers[j].eos;
            }

            tapi_job_buffers_free(buffers, count);
            buffers = NULL;
            count = 0;
        }

        if (received != run_size)
        {
            ERROR("%zu bytes of %u are received in run %u", received,
                  run_size, i);
            TEST_VERDICT("The output is not received in full");
        }
    }

    TEST_SUCCESS;

cleanup:
    tapi_job_buffers_free(buffers, count);
    CLEANUP_CHECK_RC(tapi_job_destroy(job, -1));
    tapi_job_factory_destroy(factory);
    te_string_free(&cmd);

    TEST_END;
}
