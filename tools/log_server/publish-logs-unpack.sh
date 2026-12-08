#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (C) 2023 OKTET Labs Ltd. All rights reserved.
#
# Check incoming directory for tar files with testing logs.
# If found, move logs to storage and, if requested, import it to Bublik.
#
# A tar with live_manifest.json is a live tar: a delta of the log bundle
# fragments of a run that is still going. It is applied to the run
# directory; the final (normal) tar of the run replaces what it left.
# See README.md.
#

DROP_USER="$(id -u -n)"

DONE_MARKER=".done"
META_DATA_JSON="meta_data.json"
META_VERSION=1
BUNDLE_FILE="raw_log_bundle.tpxz"
DATE_REGEX="^[0-9]{4}-(0[1-9]|1[0-2])-(0[1-9]|[1-2][0-9]|3[0-1])$"
TIME_REGEX="^([0-1][0-9]|2[0-3]):[0-5][0-9]:[0-5][0-9]$"
NAME_REGEX="^[-_:0-9a-zA-Z]{1,64}$"

# Required files in log archive
MANDATORY_FILES=()
MANDATORY_FILES+=("${META_DATA_JSON}")
MANDATORY_FILES+=("${BUNDLE_FILE}")

# Allowed files in the archive
ALLOWED_FILES=("${MANDATORY_FILES[@]}")
ALLOWED_FILES+=(trc-brief.html)
ALLOWED_FILES+=(trc-stats.txt)
ALLOWED_FILES+=("${DONE_MARKER}")

# Optional directory with test attachments. Allowed shapes are
# attachments/, attachments/node_id<N>/ and attachments/node_id<N>/<file>,
# regular files and directories only.
ATTACHMENTS_DIR="attachments"
ATTACH_NAME_REGEX="^[-_.:0-9a-zA-Z]{1,128}$"
ATTACH_NODE_REGEX="^node_id[0-9]+$"

# A live tar has meta_data.json, bublik.json, live_manifest.json,
# fragments under live/ and attachments (see above). The manifest lists
# every fragment and attachment the run directory must hold after the
# tar is applied. Fragments are kept in raw_log_bundle.live/.
BUBLIK_JSON="bublik.json"
LIVE_MANIFEST_JSON="live_manifest.json"
LIVE_MANIFEST_MAX=$((16 * 1024 * 1024))
LIVE_TAR_DIR="live"
LIVE_DIR="raw_log_bundle.live"
LIVE_NAME_REGEX="^[-_.0-9a-zA-Z]{1,128}$"
SIZE_REGEX="^[0-9]{1,15}$"
SHA256_REGEX="^[0-9a-f]{64}$"
# Lock of a run directory: this script holds it exclusively while it
# changes the directory, readers of the fragments hold it shared. It is
# never held during requests to Bublik.
LIVE_LOCK=".live.lock"
# Celery task ID of the last import requested for a live run. A run
# with the done marker has it only while the import of its final tar is
# still to be requested.
LIVE_IMPORT=".live_import"
# Lock that serializes the decisions to request import of a run
LIVE_IMPORT_LOCK=".live_import.lock"
TASK_ID_REGEX="^[-_.:0-9a-zA-Z]{1,128}$"
IMPORT_DONE_STATUSES=" SUCCESS FAILURE REVOKED "
# An import whose status cannot be learnt is taken as finished this
# many minutes after it was requested
IMPORT_STALE_MIN=10
# Time limits, seconds. The HTTP client and proxy timeouts are sized
# from the worst case of one call: LOCK_WAIT + IMPORT_LOCK_WAIT +
# IMPORT_WAIT_MAX + TRIGGER_TIMEOUT = 220 seconds of waiting for a
# final tar, plus the time to extract it (see README.md).
# The run directory lock is held for local work only.
LOCK_WAIT=60
# The import lock is held by a live tar for STATUS_TIMEOUT +
# TRIGGER_TIMEOUT at most
IMPORT_LOCK_WAIT=40
STATUS_TIMEOUT=10
TRIGGER_TIMEOUT=20
# The final tar waits for an import in flight, asking every IMPORT_POLL
# seconds
IMPORT_WAIT_MAX="${TE_LOGS_IMPORT_WAIT:-100}"
IMPORT_POLL="${TE_LOGS_IMPORT_POLL:-2}"
[[ "${IMPORT_WAIT_MAX}" =~ ^[0-9]+$ ]] || IMPORT_WAIT_MAX=100
[[ "${IMPORT_POLL}" =~ ^[0-9]+(\.[0-9]+)?$ ]] || IMPORT_POLL=2
# Whole seconds a poll takes at most
IMPORT_POLL_SEC=$(( ${IMPORT_POLL%.*} + 1 ))

# Structure check of a live manifest (read with jq -s). Prints S and the
# sequence number, then one line per entry: F (fragment) or A
# (attachment), name, size and sha256, separated by tabs. Names and
# values are checked by the script.
LIVE_MANIFEST_JQ='
if length != 1 then error("not one JSON value") else .[0] end
| if type != "object" or .version != 1 or (.seq | type) != "number"
     or (.files | type) != "object" or (.attachments | type) != "object"
  then error("unexpected structure") else . end
| ["S", .seq],
  (.files | to_entries[] | ["F", .key, .value.size, .value.sha256]),
  (.attachments | to_entries[] | ["A", .key, .value.size, .value.sha256])
| map(tostring)
| if all(.[]; test("^[-_.:/0-9a-zA-Z]+$")) then join("\t")
  else error("unexpected characters") end
'

# Manifest of the live tar being processed: sizes and checksums keyed by
# tar entry names (live/<name>, attachments/node_id<N>/<file>), the
# sequence number and whether the tar carries every file it lists
declare -A LIVE_SIZE=()
declare -A LIVE_SUM=()
LIVE_SEQ=
LIVE_FULL=false

# File descriptors of the run directory lock and of the import lock,
# if they are held
LOCK_FD=
IMPORT_LOCK_FD=
# Storage subpath of the file processed last, if it is published
RESULT_PATH=
# File descriptor to print JSON results to (-j)
JSON_FD=
# File collecting error messages of the file being processed
ERR_LOG=
# File with the kind of the first of them (see report_error)
ERR_KIND=


#######################################################################
# Output optional error message to stderr and usage information
# Arguments:
#   Optional message
# Outputs:
#   Message to stderr, usage and exit with failure in the case of error
#######################################################################
function usage()
{
    [[ $# -eq 0 ]] || echo "$*" >&2

    cat <<EOF

Usage: publish-logs-unpack.sh [-h] [-n] [-j] -i <incoming-dir> \\
            -s <storage-dir> [-b <bublik-import>] [-S <bublik-url>] \\
            [-B <bad-incoming> ]

Options:
    -h                  show usage
    -n                  dry run, log actions instead of execution
    -j                  print the result of each file as one JSON line
                        on stdout, everything else to stderr
    -i <incoming-dir>   directory with uploaded logs to publish
    -s <storage-dir>    directory to publish logs to
    -b <bublik-import>  URL prefix to import logs to Bublik
    -S <bublik-url>     Bublik base URL to ask whether an import of a
                        live run is still in flight (without it, import
                        is requested for every live tar)
    -B <bad-incoming>   directory to save bad incoming to

EOF

    [[ $# -eq 0 ]] && exit 0 || exit 1
}


#######################################################################
# Output error message prefix to stderr.
# Globals:
#   ERR_KIND
#   ERR_LOG
# Arguments:
#   Kind of the error: empty (the file is refused), "server" (the
#   server failed) or "busy" (send the file again later)
#   Message
# Outputs:
#   Message with ERROR: prefix to stderr, message to ERR_LOG if set;
#   the kind of the first error to ERR_KIND then.
#######################################################################
function report_error()
{
    local kind="$1"
    shift

    echo "ERROR: $*" >&2
    if [[ -n "${ERR_LOG}" ]] ; then
        # A file, since errors may be reported in a subshell
        [[ -s "${ERR_LOG}" ]] || echo "${kind}" >"${ERR_KIND}"
        echo "$*" >>"${ERR_LOG}"
    fi
}

#######################################################################
# Report that the file is refused (bad content or not acceptable).
# Arguments:
#   Message
#######################################################################
function error()
{
    report_error "" "$@"
}

#######################################################################
# Report that the server failed to process the file (no fault of the
# file).
# Arguments:
#   Message
#######################################################################
function server_error()
{
    report_error server "$@"
}

#######################################################################
# Report that the file cannot be processed now: a lock it needs is
# held for too long. Nothing is changed, it may be sent again.
# Arguments:
#   Message
#######################################################################
function busy_error()
{
    report_error busy "$@"
}

#######################################################################
# Get meta value.
# Arguments:
#   String with metas in JSON format
#   Meta name to get value
# Outputs:
#   Meta value or empty string
#######################################################################
function get_meta_value()
{
    local metas="$1"
    local name="$2"

    echo "${metas}" | jq -j -c ".metas[] | select(.name == \"${name}\").value"

}

#######################################################################
# Get mandatory meta value with optional check using regular expression.
# Globals:
#   tarfile
# Arguments:
#   String with metas in JSON format
#   Meta name to get value
#   (optional) Regular expression to check value
# Outputs:
#   Meta value or empty string and error message to stderr
#######################################################################
function get_mandatory_meta_value()
{
    local metas="$1"
    local name="$2"
    local regex="$3"
    local value="$(get_meta_value "${metas}" "${name}")"

    if [[ -z "${value}" ]] ; then
        error "${tarfile}: missing meta ${name}"
        echo return 1
        return 1
    fi
    if [[ -n "${regex}" && ! "${value}" =~ ${regex} ]] ; then
        error "${tarfile}: invalid meta ${name}"
        return 1
    fi
    echo "${value}"
}

#######################################################################
# Make log storage subpath to save logs to.
# Globals:
#   DATE_REGEX
#   META_DATA_JSON
#   META_VERSION
#   NAME_REGEX
#   TIME_REGEX
# Arguments:
#   Tar file
# Outputs:
#   Meta value or empty string and error message to stderr
#######################################################################
function mk_storage_path()
{
    local tarfile="$1"

    local metas="$(tar -xOf "${tarfile}" "${META_DATA_JSON}")"
    local version
    local cdate
    local ts_name
    local cfg
    local timestamp
    local user

    # Check meta data version
    version="$(echo ${metas} | jq -j -c '.version')"
    if [[ "${version}" != ${META_VERSION} ]] ; then
        error "${tarfile}: unsupported meta data version: ${version}"
        return 1
    fi

    # Get mandatory metas and sanity check values
    cdate="$(get_mandatory_meta_value "${metas}" CAMPAIGN_DATE "${DATE_REGEX}")" \
        || return 1
    ts_name="$(get_mandatory_meta_value "${metas}" TS_NAME "${NAME_REGEX}")" \
        || return 1
    cfg="$(get_mandatory_meta_value "${metas}" CFG "${NAME_REGEX}")" \
        || return 1
    timestamp="$(get_mandatory_meta_value "${metas}" START_TIMESTAMP)" \
        || return 1

    # USER is optional in metas, use tar file owner as fallback
    user="$(get_meta_value "${metas}" USER)"
    [[ -n "${user}" ]] || user="$(stat -c '%U' "${tarfile}")"
    [[ "${user}" == "${DROP_USER}" ]] && user=
    if [[ -n "${user}" && ! "${user}" =~ ${NAME_REGEX} ]] ; then
        error "${tarfile}: invalid user name ${user}"
        return 1
    fi

    # Cut date from timestamp
    timestamp="${timestamp#*T}"
    # Cut timezone from timestamp
    timestamp="${timestamp%+*}"
    if [[ ! "${timestamp}" =~ ${TIME_REGEX} ]] ; then
        error "${tarfile}: unexpected time format: ${timestamp}"
        return 1
    fi

    echo "${ts_name}/${cdate//-/\/}/${cfg}${user:+-}${user}-${timestamp}"
}

#######################################################################
# Check that a tar entry under attachments/ is allowed.
# Globals:
#   ATTACHMENTS_DIR
#   ATTACH_NAME_REGEX
#   ATTACH_NODE_REGEX
# Arguments:
#   Entry name as printed by tar -t
#   Entry type character from tar -tv (- for file, d for directory)
# Returns:
#   0 if allowed, 1 otherwise
#######################################################################
function attachment_entry_allowed()
{
    local name="$1"
    local type="$2"
    local parts
    local p
    local is_dir=false

    # A directory entry must be of directory type and vice versa
    if [[ "${type}" == "d" ]] ; then
        is_dir=true
        [[ "${name}" == */ ]] || return 1
        name="${name%/}"
        [[ "${name}" != */ ]] || return 1
    elif [[ "${type}" != "-" || "${name}" == */ ]] ; then
        return 1
    fi

    IFS=/ read -r -a parts <<<"${name}"
    [[ "${#parts[@]}" -ge 1 && "${#parts[@]}" -le 3 ]] || return 1
    [[ "${parts[0]}" == "${ATTACHMENTS_DIR}" ]] || return 1
    for p in "${parts[@]}" ; do
        [[ "${p}" =~ ${ATTACH_NAME_REGEX} \
           && "${p}" != "." && "${p}" != ".." ]] || return 1
    done
    if [[ "${#parts[@]}" -ge 2 ]] ; then
        [[ "${parts[1]}" =~ ${ATTACH_NODE_REGEX} ]] || return 1
    fi
    # Directories are attachments or attachments/node_id<N>, files are
    # attachments/node_id<N>/<file>
    if ${is_dir} ; then
        [[ "${#parts[@]}" -le 2 ]] || return 1
    else
        [[ "${#parts[@]}" -eq 3 ]] || return 1
    fi
}

#######################################################################
# Take an exclusive lock on a file (nothing is done in dry run).
# Globals:
#   DRY_RUN
# Arguments:
#   Lock file (created if missing)
#   How long to wait, seconds
#   Name of the variable to keep the file descriptor in
# Returns:
#   0 if the lock is taken, 1 if it is held by another process for
#   longer than the given time, 2 if the lock file cannot be opened
#######################################################################
function take_lock()
{
    local file="$1"
    local wait="$2"
    local -n lock_fd="$3"
    local rc

    [[ -z "${DRY_RUN}" ]] || return 0
    exec {lock_fd}>>"${file}" || { lock_fd= ; return 2 ; }
    flock -x -w "${wait}" "${lock_fd}"
    rc=$?
    if [[ "${rc}" -ne 0 ]] ; then
        exec {lock_fd}>&-
        lock_fd=
        # flock exits with 1 when the wait times out
        [[ "${rc}" -eq 1 ]] && return 1
        return 2
    fi
}

#######################################################################
# Release a lock taken by take_lock.
# Arguments:
#   Name of the variable with the file descriptor
#######################################################################
function release_lock()
{
    local -n lock_fd="$1"

    [[ -z "${lock_fd}" ]] || exec {lock_fd}>&-
    lock_fd=
}

#######################################################################
# Take the lock of a run directory.
# Globals:
#   LIVE_LOCK
#   LOCK_FD
#   LOCK_WAIT
#   tarfile
# Arguments:
#   Run directory
# Returns:
#   0 if the lock is taken, 1 otherwise
#######################################################################
function lock_run_dir()
{
    take_lock "$1/${LIVE_LOCK}" "${LOCK_WAIT}" LOCK_FD
    case $? in
        0) return 0 ;;
        1) busy_error "${tarfile}: run directory is busy" ;;
        *) server_error "${tarfile}: cannot lock the run directory" ;;
    esac
    return 1
}

#######################################################################
# Release the run directory lock. In a run directory with the done
# marker its file is removed first: whoever takes the lock checks the
# done marker and then changes nothing, so the file is not needed.
# Globals:
#   DONE_MARKER
#   DRY_RUN
#   LIVE_LOCK
#   LOCK_FD
# Arguments:
#   Run directory
#######################################################################
function unlock_run_dir()
{
    if [[ -e "$1/${DONE_MARKER}" ]] ; then
        ${DRY_RUN}rm -f "$1/${LIVE_LOCK}"
    fi
    release_lock LOCK_FD
}

#######################################################################
# Release the import lock of a run. Once the done marker is there and
# the import of the final tar is requested, its file is removed first:
# whoever takes the lock then has nothing to do.
# Globals:
#   DONE_MARKER
#   DRY_RUN
#   IMPORT_LOCK_FD
#   LIVE_IMPORT
#   LIVE_IMPORT_LOCK
# Arguments:
#   Run directory
#######################################################################
function unlock_import()
{
    if [[ -e "$1/${DONE_MARKER}" && ! -e "$1/${LIVE_IMPORT}" ]] ; then
        ${DRY_RUN}rm -f "$1/${LIVE_IMPORT_LOCK}"
    fi
    release_lock IMPORT_LOCK_FD
}

#######################################################################
# Remove everything in a run directory except the given names.
# Globals:
#   DRY_RUN
# Arguments:
#   Run directory
#   Names to keep
# Returns:
#   0 on success, non-zero if something cannot be removed
#######################################################################
function remove_run_entries()
{
    local dir="$1"
    shift
    local keep=()
    local name

    for name ; do
        keep+=(! -name "${name}")
    done
    find "${dir}" -mindepth 1 -maxdepth 1 "${keep[@]}" -print0 2>/dev/null \
        | xargs -0 -r ${DRY_RUN}rm -rf --
}

#######################################################################
# Request Bublik to import a run.
# Globals:
#   BUBLIK_URL
#   DRY_RUN
#   IMPORT_TASK (set to the Celery task ID of the import or empty)
#   TASK_ID_REGEX
#   TRIGGER_TIMEOUT
# Arguments:
#   Run storage subpath
# Outputs:
#   Bublik reply without HTML lines
# Returns:
#   0 if import is requested (Bublik replied with its task ID) or there
#   is no Bublik to request it from, 1 otherwise
#######################################################################
function trigger_import()
{
    local subpath="$1"
    local reply

    IMPORT_TASK=
    [[ -n "${BUBLIK_URL}" ]] || return 0
    reply="$(${DRY_RUN}curl -s -S --max-time "${TRIGGER_TIMEOUT}" \
             --negotiate -u : "${BUBLIK_URL}/${subpath}")"
    [[ -z "${reply}" ]] || grep -v "<" <<<"${reply}"
    [[ -z "${DRY_RUN}" ]] || return 0
    IMPORT_TASK="$(jq -r '.job_tasks_data[0].celery_task_id // empty' \
                   <<<"${reply}" 2>/dev/null)"
    [[ "${IMPORT_TASK}" =~ ${TASK_ID_REGEX} ]] || IMPORT_TASK=
    [[ -n "${IMPORT_TASK}" ]]
}

#######################################################################
# Check whether the import last requested for a live run may still be
# running. Two imports of one run at once can duplicate its results.
# Globals:
#   IMPORT_DONE_STATUSES
#   IMPORT_STALE_MIN
#   LIVE_IMPORT
#   STATUS_TIMEOUT
#   STATUS_URL
#   TASK_ID_REGEX
# Arguments:
#   Run directory
# Returns:
#   0 if it may be running, 1 if it is finished, is not listed by Bublik
#   any more, or there is no way to ask (no -S)
#######################################################################
function import_in_flight()
{
    local dir="$1"
    local task
    local reply
    local status

    [[ -n "${STATUS_URL}" && -f "${dir}/${LIVE_IMPORT}" ]] || return 1
    task="$(head -n 1 "${dir}/${LIVE_IMPORT}")"
    [[ "${task}" =~ ${TASK_ID_REGEX} ]] || return 1

    if reply="$(curl -s -S -f --max-time "${STATUS_TIMEOUT}" \
                    "${STATUS_URL}/api/v2/session_import/?page=1")" \
       && status="$(jq -e -r --arg task "${task}" \
                        '(if type == "array" then . else .results end)
                         | map(select(.celery_task == $task))
                         | .[0].status // ""' <<<"${reply}" 2>/dev/null)"
    then
        [[ -n "${status}" && "${IMPORT_DONE_STATUSES}" != *" ${status} "* ]]
        return
    fi
    # Bublik cannot tell: an import requested long ago is taken as done
    [[ -z "$(find "${dir}/${LIVE_IMPORT}" -mmin +"${IMPORT_STALE_MIN}")" ]]
}

#######################################################################
# Wait until the import last requested for a live run is finished, but
# not longer than IMPORT_WAIT_MAX seconds: no poll is started that could
# end later.
# Globals:
#   IMPORT_POLL
#   IMPORT_POLL_SEC
#   IMPORT_WAIT_MAX
#   STATUS_TIMEOUT
#   tarfile
# Arguments:
#   Run directory
#######################################################################
function wait_import_idle()
{
    local dir="$1"
    local deadline=$((SECONDS + IMPORT_WAIT_MAX))

    while import_in_flight "${dir}" ; do
        if [[ $((SECONDS + IMPORT_POLL_SEC + STATUS_TIMEOUT)) \
              -gt "${deadline}" ]] ; then
            echo "${tarfile}: earlier import is still in flight," \
                 "requesting import anyway" >&2
            return
        fi
        sleep "${IMPORT_POLL}"
    done
}

#######################################################################
# Request import after a live tar is applied, unless the import
# requested earlier is still in flight or the run is finalized (its
# final import covers the tar). Called without the run directory lock.
# Globals:
#   DONE_MARKER
#   IMPORT_LOCK_FD
#   IMPORT_LOCK_WAIT
#   IMPORT_TASK
#   LIVE_IMPORT
#   LIVE_IMPORT_LOCK
#   tarfile
# Arguments:
#   Run directory
#   Run storage subpath
#######################################################################
function request_live_import()
{
    local dir="$1"
    local subpath="$2"

    take_lock "${dir}/${LIVE_IMPORT_LOCK}" "${IMPORT_LOCK_WAIT}" \
        IMPORT_LOCK_FD
    case $? in
        0) ;;
        1)  echo "${tarfile}: import of ${subpath} is busy, not requested" >&2
            return ;;
        *)  echo "${tarfile}: cannot lock the import of ${subpath}," \
                 "not requested" >&2
            return ;;
    esac
    if [[ -e "${dir}/${DONE_MARKER}" ]] ; then
        echo "${tarfile}: ${subpath} is finalized, its import covers" \
             "the live logs" >&2
    elif import_in_flight "${dir}" ; then
        echo "${tarfile}: import of ${subpath} is in flight," \
             "not requested" >&2
    else
        trigger_import "${subpath}"
        echo "${IMPORT_TASK}" >"${dir}/${LIVE_IMPORT}"
    fi
    unlock_import "${dir}"
}

#######################################################################
# Request import of the final tar of a run if it is still to be
# requested (the task ID file is there), after the import in flight (if
# any) is finished. The run directory has the done marker. The task ID
# file is removed only when the request succeeds, so that a final tar
# sent again requests it if it has not been. Several copies of the
# final tar request it once: the first one to take the lock does it.
# Globals:
#   DRY_RUN
#   IMPORT_LOCK_FD
#   IMPORT_LOCK_WAIT
#   LIVE_IMPORT
#   LIVE_IMPORT_LOCK
#   tarfile
# Arguments:
#   Run directory
#   Run storage subpath
# Returns:
#   0 on success, 1 if the import lock cannot be taken
#######################################################################
function request_final_import()
{
    local dir="$1"
    local subpath="$2"

    take_lock "${dir}/${LIVE_IMPORT_LOCK}" "${IMPORT_LOCK_WAIT}" \
        IMPORT_LOCK_FD
    case $? in
        0) ;;
        1)  busy_error "${tarfile}: import of ${subpath} is busy," \
                       "send the tar again"
            return 1 ;;
        *)  server_error "${tarfile}: cannot lock the import of ${subpath}"
            return 1 ;;
    esac
    # In dry run the task ID file is not made
    if [[ -n "${DRY_RUN}" || -e "${dir}/${LIVE_IMPORT}" ]] ; then
        wait_import_idle "${dir}"
        if trigger_import "${subpath}" ; then
            ${DRY_RUN}rm -f "${dir}/${LIVE_IMPORT}"
        else
            echo "${tarfile}: import request failed, it is made again" \
                 "when the tar is sent again" >&2
        fi
    fi
    unlock_import "${dir}"
}

#######################################################################
# Read a live manifest.
# Globals:
#   ATTACHMENTS_DIR
#   LIVE_MANIFEST_JQ
#   LIVE_NAME_REGEX
#   LIVE_TAR_DIR
#   SHA256_REGEX
#   SIZE_REGEX
# Arguments:
#   Manifest file
#   Name of the associative array to fill with sizes
#   Name of the associative array to fill with checksums
#   (both are keyed by tar entry names)
#   Name of the variable to set to the sequence number
# Returns:
#   0 if the manifest is valid, 1 otherwise
#######################################################################
function read_live_manifest()
{
    local manifest="$1"
    local -n sizes="$2"
    local -n sums="$3"
    local -n seq_out="$4"
    local lines
    local kind
    local name
    local size
    local sum
    local key

    lines="$(jq -r -s "${LIVE_MANIFEST_JQ}" "${manifest}" 2>/dev/null)" \
        || return 1
    while IFS=$'\t' read -r kind name size sum ; do
        if [[ "${kind}" == S ]] ; then
            [[ "${name}" =~ ${SIZE_REGEX} ]] || return 1
            seq_out="${name}"
            continue
        elif [[ "${kind}" == F ]] ; then
            [[ "${name}" =~ ${LIVE_NAME_REGEX} \
               && "${name}" != "." && "${name}" != ".." ]] || return 1
            key="${LIVE_TAR_DIR}/${name}"
        elif [[ "${kind}" == A ]] ; then
            key="${ATTACHMENTS_DIR}/${name}"
            attachment_entry_allowed "${key}" - || return 1
        else
            return 1
        fi
        [[ "${size}" =~ ${SIZE_REGEX} && "${sum}" =~ ${SHA256_REGEX} ]] \
            || return 1
        sizes["${key}"]="${size}"
        sums["${key}"]="${sum}"
    done <<<"${lines}"
}

#######################################################################
# Get sizes of the fragments and attachments in a run directory or in a
# staging directory. Files with names not allowed in a live tar are
# skipped.
# Globals:
#   ATTACHMENTS_DIR
#   LIVE_NAME_REGEX
#   LIVE_TAR_DIR
# Arguments:
#   Directory
#   Name of its fragments subdirectory
#   Name of the associative array to fill, keyed by tar entry names
#######################################################################
function list_live_files()
{
    local dir="$1"
    local frag_dir="$2"
    local -n found="$3"
    local line
    local name

    if [[ -d "${dir}/${frag_dir}" ]] ; then
        while IFS= read -r -d '' line ; do
            name="${line%$'\t'*}"
            [[ "${name}" =~ ${LIVE_NAME_REGEX} ]] || continue
            found["${LIVE_TAR_DIR}/${name}"]="${line##*$'\t'}"
        done < <(find "${dir}/${frag_dir}" -mindepth 1 -maxdepth 1 -type f \
                      -printf '%f\t%s\0')
    fi
    if [[ -d "${dir}/${ATTACHMENTS_DIR}" ]] ; then
        while IFS= read -r -d '' line ; do
            name="${ATTACHMENTS_DIR}/${line%$'\t'*}"
            attachment_entry_allowed "${name}" - || continue
            found["${name}"]="${line##*$'\t'}"
        done < <(find "${dir}/${ATTACHMENTS_DIR}" -mindepth 2 -maxdepth 2 \
                      -type f -printf '%P\t%s\0')
    fi
}

#######################################################################
# Move the regular files of one directory into another.
# Arguments:
#   Source directory (may be missing)
#   Destination directory
#######################################################################
function move_files()
{
    local from="$1"
    local to="$2"

    [[ -d "${from}" ]] || return 0
    find "${from}" -mindepth 1 -maxdepth 1 -type f \
        -exec mv -f -t "${to}" -- {} +
}

#######################################################################
# Move a verified live state from a staging directory into a run
# directory and remove fragments and attachments that are not in its
# manifest. The manifest goes last: a switch cut short leaves no
# manifest, so the next delta cannot be verified and gets resend.
# Globals:
#   ATTACHMENTS_DIR
#   ATTACH_NODE_REGEX
#   BUBLIK_JSON
#   LIVE_*
#   META_DATA_JSON
# Arguments:
#   Staging directory
#   Run directory
# Returns:
#   0 on success, 1 on failure
#######################################################################
function switch_live()
{
    local stage="$1"
    local dir="$2"
    local stale=()
    local rel
    local path
    local name

    rm -f -- "${dir}/${LIVE_MANIFEST_JSON}" || return 1
    mkdir -p -- "${dir}/${LIVE_DIR}" || return 1
    move_files "${stage}/${LIVE_TAR_DIR}" "${dir}/${LIVE_DIR}" || return 1
    while IFS= read -r -d '' rel ; do
        path="${dir}/${LIVE_DIR}/${rel}"
        [[ "${rel}" =~ ${LIVE_NAME_REGEX} && -f "${path}" && ! -L "${path}" \
           && -n "${LIVE_SIZE[${LIVE_TAR_DIR}/${rel}]+x}" ]] \
            || stale+=("${path}")
    done < <(find "${dir}/${LIVE_DIR}" -mindepth 1 -maxdepth 1 -printf '%f\0')

    if [[ -d "${stage}/${ATTACHMENTS_DIR}" ]] ; then
        while IFS= read -r -d '' rel ; do
            mkdir -p -- "${dir}/${ATTACHMENTS_DIR}/${rel}" || return 1
            move_files "${stage}/${ATTACHMENTS_DIR}/${rel}" \
                "${dir}/${ATTACHMENTS_DIR}/${rel}" || return 1
        done < <(find "${stage}/${ATTACHMENTS_DIR}" -mindepth 1 -maxdepth 1 \
                      -type d -printf '%f\0')
    fi
    if [[ -d "${dir}/${ATTACHMENTS_DIR}" ]] ; then
        while IFS= read -r -d '' rel ; do
            path="${dir}/${ATTACHMENTS_DIR}/${rel}"
            if [[ "${rel}" == */* ]] ; then
                attachment_entry_allowed "${ATTACHMENTS_DIR}/${rel}" - \
                    && [[ -f "${path}" && ! -L "${path}" \
                          && -n "${LIVE_SIZE[${ATTACHMENTS_DIR}/${rel}]+x}" ]]
            else
                attachment_entry_allowed "${ATTACHMENTS_DIR}/${rel}/" d \
                    && [[ -d "${path}" && ! -L "${path}" ]]
            fi || stale+=("${path}")
        done < <(find "${dir}/${ATTACHMENTS_DIR}" -mindepth 1 -maxdepth 2 \
                      -printf '%P\0')
    fi
    if [[ "${#stale[@]}" -gt 0 ]] ; then
        rm -rf -- "${stale[@]}" || return 1
    fi
    if [[ -d "${dir}/${ATTACHMENTS_DIR}" ]] ; then
        find "${dir}/${ATTACHMENTS_DIR}" -mindepth 1 -maxdepth 1 -type d \
            -empty -delete || return 1
    fi

    for name in "${META_DATA_JSON}" "${BUBLIK_JSON}" \
                "${LIVE_MANIFEST_JSON}" ; do
        mv -f -T -- "${stage}/${name}" "${dir}/${name}" || return 1
    done
}

#######################################################################
# Apply a live tar to a run directory locked by the caller: extract it
# to a staging directory, verify the result against the manifest and
# only then switch the run directory to it.
# Globals:
#   files (entries of the tar)
#   LIVE_SIZE
#   LIVE_SUM
#   and the names above
# Arguments:
#   Tar file
#   Run directory
# Returns:
#   0 if applied, 1 on error, 2 if the result cannot be verified (the
#   run directory is left as it was)
#######################################################################
function apply_live()
{
    local tarfile="$1"
    local dir="$2"
    local stage
    local -A old_size=()
    local -A old_sum=()
    local old_seq=
    local -A have_size=()
    local -A stage_size=()
    local unverified=()
    local to_hash=()
    local sums
    local key
    local sum
    local n=0

    # A file the tar does not carry is kept from the previous state if
    # the previous manifest has it with the same size and checksum: it
    # was verified against that manifest when it came.
    if [[ -f "${dir}/${LIVE_MANIFEST_JSON}" ]] \
       && ! read_live_manifest "${dir}/${LIVE_MANIFEST_JSON}" \
                old_size old_sum old_seq ; then
        old_size=()
        old_sum=()
        old_seq=
    fi
    # A delta older than the state (a late or repeated request) must not
    # roll it back. A full tar is taken whatever its sequence number: a
    # restarted sender starts again from 1.
    if [[ -n "${old_seq}" && "${LIVE_SEQ}" -le "${old_seq}" ]] \
       && ! ${LIVE_FULL} ; then
        echo "${tarfile}: sequence number ${LIVE_SEQ} is not after" \
             "${old_seq}; asking to resend" >&2
        return 2
    fi

    if ! stage="$(mktemp -d -p "${dir}" .live.stage.XXXXXX)" ; then
        server_error "${tarfile}: cannot create staging directory"
        return 1
    fi
    if ! tar -C "${stage}" --no-recursion --no-same-owner \
            --no-same-permissions -xf "${tarfile}" -- "${files[@]}" ; then
        server_error "${tarfile}: cannot extract"
        rm -rf -- "${stage}"
        return 1
    fi
    # Modes come from the archive, make everything readable as the
    # attachments of a normal tar
    chmod -R u+rwX,+rX -- "${stage}"

    list_live_files "${dir}" "${LIVE_DIR}" have_size
    list_live_files "${stage}" "${LIVE_TAR_DIR}" stage_size

    for key in "${!LIVE_SIZE[@]}" ; do
        if [[ -n "${stage_size[${key}]+x}" ]] ; then
            if [[ "${stage_size[${key}]}" == "${LIVE_SIZE[${key}]}" ]] ; then
                to_hash+=("${key}")
            else
                unverified+=("${key} (size)")
            fi
        elif [[ "${old_size[${key}]}" != "${LIVE_SIZE[${key}]}" \
                || "${old_sum[${key}]}" != "${LIVE_SUM[${key}]}" \
                || "${have_size[${key}]}" != "${LIVE_SIZE[${key}]}" ]] ; then
            unverified+=("${key} (missing)")
        fi
    done
    if [[ "${#unverified[@]}" -eq 0 && "${#to_hash[@]}" -gt 0 ]] ; then
        if ! sums="$(cd "${stage}" && printf '%s\0' "${to_hash[@]}" \
                     | xargs -0 sha256sum --)" ; then
            server_error "${tarfile}: cannot compute checksums"
            rm -rf -- "${stage}"
            return 1
        fi
        while read -r sum key ; do
            n=$((n + 1))
            [[ "${sum}" == "${LIVE_SUM[${key}]}" ]] \
                || unverified+=("${key} (checksum)")
        done <<<"${sums}"
        [[ "${n}" -eq "${#to_hash[@]}" ]] || unverified+=("checksum list")
    fi
    if [[ "${#unverified[@]}" -gt 0 ]] ; then
        echo "${tarfile}: ${#unverified[@]} file(s) cannot be verified," \
             "the first is ${unverified[0]}; asking to resend" >&2
        rm -rf -- "${stage}"
        return 2
    fi

    if ! switch_live "${stage}" "${dir}" ; then
        server_error "${tarfile}: cannot store live logs"
        rm -rf -- "${stage}"
        return 1
    fi
    rm -rf -- "${stage}"
}

#######################################################################
# Finish a live tar applied to a run directory, still under its lock:
# remove generated files, so that they are generated again from the new
# state.
# Globals:
#   tarfile
#   and the names above
# Arguments:
#   Run directory
#######################################################################
function finish_live()
{
    local dir="$1"

    remove_run_entries "${dir}" "${META_DATA_JSON}" "${BUBLIK_JSON}" \
        "${LIVE_MANIFEST_JSON}" "${LIVE_DIR}" "${ATTACHMENTS_DIR}" \
        "${LIVE_LOCK}" "${LIVE_IMPORT}" "${LIVE_IMPORT_LOCK}" \
        || echo "${tarfile}: cannot remove generated files" >&2
    echo "Successfully applied live logs here: ${dir}"
}

#######################################################################
# Check whether a run directory is finalized: a live tar is refused.
# Globals:
#   BUNDLE_FILE
#   DONE_MARKER
# Arguments:
#   Run directory
#######################################################################
function live_run_finished()
{
    [[ -e "$1/${DONE_MARKER}" || -e "$1/${BUNDLE_FILE}" ]]
}

#######################################################################
# Check the entries of a live tar and read its manifest.
# Globals:
#   files, types (entries of the tar and their type characters)
#   LIVE_SIZE, LIVE_SUM (filled from the manifest)
#   TMP_DIR
#   tarfile
#   and the names above
# Returns:
#   0 if the tar may be applied, 1 otherwise
#######################################################################
function check_live_tar()
{
    local missing=("${META_DATA_JSON}" "${BUBLIK_JSON}" "${LIVE_MANIFEST_JSON}")
    local manifest="${TMP_DIR}/${LIVE_MANIFEST_JSON}"
    local carried=()
    local bad=false
    local -A seen=()
    local i
    local m
    local f
    local t
    local name

    for i in "${!files[@]}" ; do
        f="${files[$i]}"
        t="${types[$i]:0:1}"
        case "${f}" in
            "${META_DATA_JSON}"|"${BUBLIK_JSON}"|"${LIVE_MANIFEST_JSON}")
                for m in "${!missing[@]}" ; do
                    [[ "${missing[$m]}" != "${f}" ]] || unset "missing[${m}]"
                done
                if [[ "${t}" != "-" ]] ; then
                    error "${tarfile}: not a regular file: ${f}"
                    bad=true
                    continue
                fi
                ;;
            "${LIVE_TAR_DIR}/")
                if [[ "${t}" != "d" ]] ; then
                    error "${tarfile}: not allowed file: ${f}"
                    bad=true
                    continue
                fi
                ;;
            "${LIVE_TAR_DIR}/"*)
                name="${f#"${LIVE_TAR_DIR}/"}"
                if [[ "${t}" != "-" || ! "${name}" =~ ${LIVE_NAME_REGEX} \
                      || "${name}" == "." || "${name}" == ".." ]] ; then
                    error "${tarfile}: not allowed file: ${f}"
                    bad=true
                    continue
                fi
                carried+=("${f}")
                ;;
            "${ATTACHMENTS_DIR}"|"${ATTACHMENTS_DIR}/"*)
                if ! attachment_entry_allowed "${f}" "${t}" ; then
                    error "${tarfile}: not allowed file: ${f}"
                    bad=true
                    continue
                fi
                [[ "${t}" == "d" ]] || carried+=("${f}")
                ;;
            *)
                error "${tarfile}: not allowed file: ${f}"
                bad=true
                continue
                ;;
        esac
        # Only names checked above get here, so they are safe as keys
        if [[ -n "${seen[${f}]+x}" ]] ; then
            error "${tarfile}: duplicate entry: ${f}"
            bad=true
        fi
        seen["${f}"]=1
    done
    ${bad} && return 1
    if [[ "${#missing[@]}" -ne 0 ]] ; then
        error "${tarfile}: missing mandatory: ${missing[*]}"
        return 1
    fi

    tar -xOf "${tarfile}" "${LIVE_MANIFEST_JSON}" \
        | head -c $((LIVE_MANIFEST_MAX + 1)) >"${manifest}"
    LIVE_SIZE=()
    LIVE_SUM=()
    LIVE_SEQ=
    if [[ "$(stat -c '%s' "${manifest}")" -gt "${LIVE_MANIFEST_MAX}" ]] \
       || ! read_live_manifest "${manifest}" LIVE_SIZE LIVE_SUM LIVE_SEQ \
       || [[ -z "${LIVE_SEQ}" ]] ; then
        error "${tarfile}: invalid ${LIVE_MANIFEST_JSON}"
        return 1
    fi
    for f in "${carried[@]}" ; do
        if [[ -z "${LIVE_SIZE[${f}]+x}" ]] ; then
            error "${tarfile}: not in ${LIVE_MANIFEST_JSON}: ${f}"
            bad=true
        fi
    done
    ${bad} && return 1
    # Carried files are distinct and all listed: the tar is full if it
    # carries as many as are listed
    LIVE_FULL=false
    [[ "${#carried[@]}" -ne "${#LIVE_SIZE[@]}" ]] || LIVE_FULL=true
}

#######################################################################
# Apply a live tar to its run directory and request import to Bublik.
# The first tar of a run is applied to a new directory, which takes the
# place of the run directory only when it is complete; later tars are
# applied to the run directory under its lock. Import is requested
# after the lock is released.
# Globals:
#   files, types (entries of the tar and their type characters)
#   DRY_RUN
#   RESULT_PATH
#   STORAGE_DIR
#   and the names above
# Arguments:
#   Tar file
# Returns:
#   0 if applied, 1 on error, 2 if the result cannot be verified (the
#   sender has to send everything again)
#######################################################################
function process_live_tar()
{
    local tarfile="$1"
    local subpath
    local destdir
    local new
    local rc

    check_live_tar || return 1
    subpath="$(mk_storage_path "${tarfile}")" || return 1
    destdir="${STORAGE_DIR}/${subpath}"

    if [[ -n "${DRY_RUN}" ]] ; then
        echo "Would apply live logs to ${destdir}"
        RESULT_PATH="${subpath}"
        return 0
    fi
    if live_run_finished "${destdir}" ; then
        error "${tarfile}: already published: ${subpath}"
        return 1
    fi
    if ! ( umask 0027 && mkdir -p "$(dirname "${destdir}")" ) ; then
        server_error "${tarfile}: cannot create run directory: ${subpath}"
        return 1
    fi

    if [[ ! -e "${destdir}" ]] ; then
        new="$(mktemp -u -p "$(dirname "${destdir}")" \
                         ".$(basename "${destdir}").XXXXXX")"
        # Group-writable as the run directory of a normal tar
        if [[ -z "${new}" ]] || ! ( umask 0007 && mkdir "${new}" ) ; then
            server_error "${tarfile}: cannot create run directory: ${subpath}"
            return 1
        fi
        if ! lock_run_dir "${new}" ; then
            rm -rf -- "${new}"
            return 1
        fi
        apply_live "${tarfile}" "${new}"
        rc=$?
        # The rename fails if another tar has made the run directory
        # meanwhile; then this tar is applied to it below.
        if [[ "${rc}" -eq 0 ]] \
           && mv -T -- "${new}" "${destdir}" 2>/dev/null ; then
            finish_live "${destdir}"
            unlock_run_dir "${destdir}"
            request_live_import "${destdir}" "${subpath}"
            RESULT_PATH="${subpath}"
            return 0
        fi
        rm -rf -- "${new}"
        release_lock LOCK_FD
        [[ "${rc}" -eq 0 ]] || return "${rc}"
        # It may be the final tar that has made it
        if live_run_finished "${destdir}" ; then
            error "${tarfile}: already published: ${subpath}"
            return 1
        fi
    fi

    if [[ ! -d "${destdir}" ]] ; then
        server_error "${tarfile}: not a directory: ${subpath}"
        return 1
    fi
    lock_run_dir "${destdir}" || return 1
    if live_run_finished "${destdir}" ; then
        unlock_run_dir "${destdir}"
        error "${tarfile}: already published: ${subpath}"
        return 1
    fi
    apply_live "${tarfile}" "${destdir}"
    rc=$?
    [[ "${rc}" -ne 0 ]] || finish_live "${destdir}"
    unlock_run_dir "${destdir}"
    [[ "${rc}" -eq 0 ]] || return "${rc}"
    request_live_import "${destdir}" "${subpath}"
    RESULT_PATH="${subpath}"
}

#######################################################################
# Store the contents of a normal tar in a run directory locked by the
# caller. The tar is extracted to a staging directory first. The bundle
# is moved into place before anything of a live run is removed, so the
# logs stay available; after a failure there is no done marker and the
# tar may be sent again.
# Globals:
#   ATTACHMENTS_DIR
#   BUNDLE_FILE
#   DRY_RUN
#   LIVE_IMPORT
#   LIVE_IMPORT_LOCK
#   LIVE_LOCK
#   tarfile
# Arguments:
#   Run directory
#   true if the tar has attachments
#   Tar entries to extract
# Returns:
#   0 on success, 1 on failure
#######################################################################
function store_final_tar()
{
    local dir="$1"
    local has_attachments="$2"
    shift 2
    local stage
    local name

    # Members are listed explicitly, so recursion is not needed.
    if [[ -n "${DRY_RUN}" ]] ; then
        ${DRY_RUN}tar -C "${dir}" --no-recursion --no-same-owner \
            --no-same-permissions -xf "${tarfile}" -- "$@"
        return 0
    fi
    if ! stage="$(mktemp -d -p "${dir}" .final.stage.XXXXXX)" ; then
        server_error "${tarfile}: cannot create staging directory"
        return 1
    fi
    if ! tar -C "${stage}" --no-recursion --no-same-owner \
            --no-same-permissions -xf "${tarfile}" -- "$@" ; then
        server_error "${tarfile}: cannot extract"
        rm -rf -- "${stage}"
        return 1
    fi
    if ${has_attachments} ; then
        # Modes come from the archive: make the tree readable and its
        # directories enterable. +rX has no who letters, so the umask
        # limits what group and others get. No symbolic link can be
        # followed: the listing check admits only a directory as
        # attachments and only directories and regular files in it,
        # and chmod -R does not follow links met in the tree anyway.
        chmod -R u+rwX,+rX -- "${stage}/${ATTACHMENTS_DIR}"
    fi

    # From now on everything is served from the bundle: remove what the
    # live run has (fragments, its manifest and bublik.json,
    # attachments) and generated files, then move the rest in.
    if ! mv -f -T -- "${stage}/${BUNDLE_FILE}" \
            "${dir}/${BUNDLE_FILE}" ; then
        server_error "${tarfile}: cannot store the bundle"
        rm -rf -- "${stage}"
        return 1
    fi
    remove_run_entries "${dir}" "${LIVE_LOCK}" "${LIVE_IMPORT}" \
        "${LIVE_IMPORT_LOCK}" "${BUNDLE_FILE}" "${stage##*/}" \
        || echo "${tarfile}: cannot remove live logs" >&2
    while IFS= read -r -d '' name ; do
        if ! mv -f -T -- "${stage}/${name}" "${dir}/${name}" ; then
            server_error "${tarfile}: cannot store ${name}"
            rm -rf -- "${stage}"
            return 1
        fi
    done < <(find "${stage}" -mindepth 1 -maxdepth 1 -printf '%f\0')
    rmdir -- "${stage}"
}

#######################################################################
# Answer a normal tar for a run directory with the done marker: the run
# is published already. If the import of its final tar has not been
# requested (the call that stored it was cut short or the request
# failed), request it now.
# Globals:
#   LIVE_IMPORT
#   RESULT_PATH
#   tarfile
# Arguments:
#   Run directory
#   Run storage subpath
# Returns:
#   0 if import of the final tar is requested now or was meanwhile, 1
#   otherwise
#######################################################################
function finalized_tar()
{
    local dir="$1"
    local subpath="$2"

    if [[ ! -e "${dir}/${LIVE_IMPORT}" ]] ; then
        error "${tarfile}: already published: ${subpath}"
        return 1
    fi
    echo "${tarfile}: already published, the import of ${subpath} is" \
         "still to be requested" >&2
    request_final_import "${dir}" "${subpath}" || return 1
    RESULT_PATH="${subpath}"
}

#######################################################################
# Extract meta information, unpack logs to storage and request import
# to Bublik. A live tar is passed to process_live_tar.
#
# Globals:
#   ALLOWED_FILES
#   BUBLIK_URL
#   DONE_MARKER
#   DRY_RUN
#   MANDATORY_FILES
#   RESULT_PATH
#   STORAGE_DIR
# Arguments:
#   Tar file
# Returns:
#   0 if published, 1 on error, 2 if a live tar cannot be verified
#######################################################################
function process_tar_file()
{
    local tarfile="$1"
    local missing=("${MANDATORY_FILES[@]}")
    local not_allowed_found=false
    local files=()
    local types=()
    local listing
    local f
    local i
    local subpath
    local has_attachments=false

    # Names are escaped by tar, so that every entry takes one line.
    if ! listing="$(tar --quoting-style=escape -tf "${tarfile}")" ; then
        error "${tarfile}: cannot list the archive"
        return 1
    fi
    if [[ -n "${listing}" ]] ; then
        mapfile -t files <<<"${listing}"
        # The verbose listing shows entry types (the first character of
        # each line), which are checked before anything is extracted.
        if ! listing="$(tar --quoting-style=escape -tvf "${tarfile}")" ; then
            error "${tarfile}: cannot list the archive"
            return 1
        fi
        mapfile -t types <<<"${listing}"
    fi
    if [[ "${#types[@]}" -ne "${#files[@]}" ]] ; then
        error "${tarfile}: inconsistent listing"
        return 1
    fi

    for f in "${files[@]}" ; do
        if [[ "${f}" == "${LIVE_MANIFEST_JSON}" ]] ; then
            process_live_tar "${tarfile}"
            return
        fi
    done

    for i in "${!files[@]}"; do
        f="${files[$i]}"
        if [[ "${f}" == "${ATTACHMENTS_DIR}" \
              || "${f}" == "${ATTACHMENTS_DIR}/"* ]] ; then
            if attachment_entry_allowed "${f}" "${types[$i]:0:1}" ; then
                has_attachments=true
            else
                error "${tarfile}: not allowed file: ${f}"
                not_allowed_found=true
            fi
            continue
        fi

        # Entry names are compared as plain strings
        local m
        for m in "${!missing[@]}" ; do
            [[ "${missing[$m]}" != "${f}" ]] || unset "missing[${m}]"
        done

        local allowed=false
        local a
        for a in "${ALLOWED_FILES[@]}" ; do
            [[ "${a}" != "${f}" ]] || allowed=true
        done
        if ! ${allowed} ; then
            error "${tarfile}: not allowed file: ${f}"
            not_allowed_found=true
        elif [[ "${types[$i]:0:1}" != "-" ]] ; then
            error "${tarfile}: not a regular file: ${f}"
            not_allowed_found=true
        fi
    done

    if [[ "${#missing[@]}" -ne 0 ]] ; then
        error "${tarfile}: missing mandatory: ${missing[*]}"
        return 1
    fi
    ${not_allowed_found} && return 1

    subpath="$(mk_storage_path "${tarfile}")" || return 1

    local destdir="${STORAGE_DIR}/${subpath}"
    if [[ -e "${destdir}/${DONE_MARKER}" ]] ; then
        finalized_tar "${destdir}" "${subpath}"
        return
    fi

    # Make sure that the last directory in the path has writable
    # permission for group - it may be necessary for generating
    # HTML logs on request in the same directory.
    #
    # chmod cannot be used here because it may break SetGID
    # if that bit is used and requires root rights to be set.
    if ! ( ${DRY_RUN}umask 0027 \
           && ${DRY_RUN}mkdir -p "$(dirname "${destdir}")" ) ; then
        server_error "${tarfile}: cannot create run directory: ${subpath}"
        return 1
    fi
    if [[ ! -e "${destdir}" ]] ; then
        # Fails if another tar has just made it, that is fine
        ( ${DRY_RUN}umask 0007 && ${DRY_RUN}mkdir "${destdir}" ) 2>/dev/null
    fi
    if [[ -z "${DRY_RUN}" && ! -d "${destdir}" ]] ; then
        server_error "${tarfile}: cannot create run directory: ${subpath}"
        return 1
    fi

    lock_run_dir "${destdir}" || return 1
    if [[ -e "${destdir}/${DONE_MARKER}" ]] ; then
        unlock_run_dir "${destdir}"
        finalized_tar "${destdir}" "${subpath}"
        return
    fi

    # Extract everything except done marker
    local members=()
    for f in "${files[@]}" ; do
        [[ "${f}" == "${DONE_MARKER}" ]] || members+=("${f}")
    done
    if ! store_final_tar "${destdir}" "${has_attachments}" \
            "${members[@]}" ; then
        unlock_run_dir "${destdir}"
        return 1
    fi
    # The import of the final tar is to be requested until it is
    if [[ ! -e "${destdir}/${LIVE_IMPORT}" ]] ; then
        ${DRY_RUN}touch "${destdir}/${LIVE_IMPORT}"
    fi
    # Create done marker when everything is in place
    ${DRY_RUN}touch "${destdir}/${DONE_MARKER}"
    unlock_run_dir "${destdir}"

    request_final_import "${destdir}" "${subpath}" || return 1

    echo "Successfully published the logs here: ${destdir}"
    RESULT_PATH="${subpath}"
    return 0
}

#######################################################################
# Check that the specified file is a GNU tar and pass it to
# process_tar_file; any other file is refused.
#
# Arguments:
#   file name
# Returns:
#   As process_tar_file
#######################################################################
function process_file()
{
    local myfile="$1"

    if ! file "${myfile}" | grep -q 'POSIX tar archive (GNU)$' ; then
        error "${myfile}: not a tar file"
        return 1
    fi
    process_tar_file "${myfile}"
}

#######################################################################
# Print a string as a JSON string.
# Arguments:
#   String
#######################################################################
function json_string()
{
    jq -n --arg s "$1" '$s'
}

#######################################################################
# Process one file and print the result as JSON if requested. An error
# that is no fault of the file has "fault": "server", one that only asks
# to send the file again later has "retry": true (see report_error).
# Globals:
#   ERR_KIND
#   ERR_LOG
#   JSON_FD
#   RESULT_PATH
# Arguments:
#   file name
# Returns:
#   0 if the file is published or a live tar has to be sent again with
#   everything (resend), 1 on error
#######################################################################
function process_one()
{
    local f="$1"
    local rc=0
    local msg
    local kind
    local extra

    : >"${ERR_LOG}"
    : >"${ERR_KIND}"
    RESULT_PATH=
    if [[ -r "${f}" ]] ; then
        process_file "${f}" || rc=$?
    else
        server_error "${f}: no such file"
        rc=1
    fi
    if [[ -n "${JSON_FD}" ]] ; then
        if [[ "${rc}" -eq 0 ]] ; then
            printf '{"status": "ok", "path": %s}\n' \
                "$(json_string "${RESULT_PATH}")"
        elif [[ "${rc}" -eq 2 ]] ; then
            printf '{"status": "resend"}\n'
        else
            msg="$(head -n 1 "${ERR_LOG}")"
            msg="${msg#"${f}: "}"
            # A failure that has not said why is taken as the server's
            kind=server
            [[ -z "${msg}" ]] || kind="$(cat "${ERR_KIND}")"
            case "${kind}" in
                server) extra=', "fault": "server"' ;;
                busy) extra=', "retry": true' ;;
                *) extra= ;;
            esac
            printf '{"status": "error", "message": %s%s}\n' \
                "$(json_string "${msg:-cannot publish}")" "${extra}"
        fi >&"${JSON_FD}"
    fi
    [[ "${rc}" -eq 0 || "${rc}" -eq 2 ]]
}

DRY_RUN=
JSON=false
while getopts ":hnjt:i:s:b:B:S:" opt ; do
    case "${opt}" in
        h) usage ;;
        n) DRY_RUN="echo " ;;
        j) JSON=true ;;
        i) INCOMING_DIR="${OPTARG}" ;;
        s) STORAGE_DIR="${OPTARG}" ;;
        b) BUBLIK_URL="${OPTARG}" ;;
        S) STATUS_URL="${OPTARG%/}" ;;
        B) BAD_INCOMING="${OPTARG}" ;;
        :) usage "ERROR: option -${OPTARG} requires an argument" ;;
        *) usage "ERROR: illegal option -- ${OPTARG}" ;;
    esac
done
# Skip all options
shift $(($OPTIND - 1))

# With -j only the results go to stdout
if ${JSON} ; then
    exec {JSON_FD}>&1 1>&2
fi

[[ -n "${STORAGE_DIR}" ]] \
    || usage "ERROR: -s storage directory required"
[[ -d "${STORAGE_DIR}" ]] \
    || usage "ERROR: invalid storage directory"

TMP_DIR="$(mktemp -d)" || exit 1
trap 'rm -rf "${TMP_DIR}"' EXIT
ERR_LOG="${TMP_DIR}/errors"
ERR_KIND="${TMP_DIR}/error_kind"

if [[ $# -gt 0 ]] ; then
    [[ -z "${INCOMING_DIR}" ]] \
        || error "incoming direcotory ignored since files are specified"

    status=0
    for f ; do
        process_one "$f" || status=1
    done
    exit "${status}"
else
    [[ -n "${INCOMING_DIR}" ]] \
        || usage "ERROR: -i incoming directory required"
    [[ -n "${INCOMING_DIR}" && -d "${INCOMING_DIR}" ]] \
        || usage "ERROR: invalid incoming directory"
    [[ -z "${BAD_INCOMING}" || -d "${BAD_INCOMING}" ]] \
        || usage "ERROR: invalid directory for bad incoming"

    for f in $(find "${INCOMING_DIR}" -type f ! -mmin 1); do
        process_one "$f"
        if [[ $? -ne 0 && -n "${BAD_INCOMING}" ]] ; then
            ${DRY_RUN}mv -f "$f" "${BAD_INCOMING}"
        else
            ${DRY_RUN}rm -f "$f"
        fi
    done
fi
