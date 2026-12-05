#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (C) 2026 OKTET Labs Ltd. All rights reserved.
#
# Test that publish-logs-unpack.sh publishes valid tars and rejects
# unsafe ones, and that it applies live tars. Works only inside a
# temporary directory and does not use the network: Bublik is a curl
# stub that records the requests.

UNPACK="$(cd "$(dirname "$0")/.." && pwd)/publish-logs-unpack.sh"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

failed=0
n=0
# umask the unpack script runs with; a case may set it for its run
UNPACK_UMASK=022

# Make a base tar content in $1 with a unique start time suffix $2.
mk_base() {
    local dir="$1"
    local sec="$2"

    mkdir -p "${dir}"
    cat >"${dir}/meta_data.json" <<JSON
{"version": 1, "metas": [
  {"name": "CAMPAIGN_DATE", "value": "2026-11-23"},
  {"name": "TS_NAME", "value": "ts"},
  {"name": "CFG", "value": "cfg"},
  {"name": "START_TIMESTAMP", "value": "2026-11-23T10:00:${sec}+00:00"}
]}
JSON
    echo dummy >"${dir}/raw_log_bundle.tpxz"
}

# Run one case.
# Arguments:
#   case name
#   expected result: ok or reject
#   function that populates the content directory (argument: dir)
#   extra tar options (optional, e.g. -P)
run_case() {
    local name="$1"
    local expect="$2"
    local populate="$3"
    shift 3
    local c="${WORK}/case${n}"
    local sec
    local out
    local rc=0

    # Set only by an ok case that passes, for checks after it
    CASE_DIR=

    sec="$(printf '%02d' "${n}")"
    n=$((n + 1))
    mkdir -p "${c}/incoming" "${c}/storage" "${c}/bad" "${c}/content"
    mk_base "${c}/content" "${sec}"
    ( cd "${c}/content" && ${populate} ) \
        || { echo "SETUP FAIL: ${name}"; failed=1; return; }
    ( cd "${c}/content" \
      && find . -mindepth 1 -maxdepth 1 -printf '%P\0' | sort -z \
      | tar "$@" -cf "${c}/incoming/run.tar" --owner=0 --group=0 \
            --null -T - ) \
        || { echo "SETUP FAIL: ${name}"; failed=1; return; }

    # Optional hook may replace the tar (arguments: tar path)
    if declare -F "${populate}_append" >/dev/null ; then
        ( cd "${c}/content" && "${populate}_append" "${c}/incoming/run.tar" ) \
            || { echo "SETUP FAIL: ${name}"; failed=1; return; }
    fi
    touch -d '10 minutes ago' "${c}/incoming/run.tar"

    # Run inside the case directory, so that any stray file created by
    # a command run from the archive stays there.
    out="$(cd "${c}" && umask "${UNPACK_UMASK}" \
           && "${UNPACK}" -i incoming -s storage -B bad 2>&1)" \
        || rc=$?
    LAST_OUT="${out}"

    if [[ -n "$(find "${c}" -name PWNED -print -quit)" ]] ; then
        echo "FAIL: ${name} (a command from the archive was run)"
        failed=1
        return
    fi

    local published
    published="$(find "${c}/storage" -type f | wc -l)"
    if [[ "${expect}" == ok ]] ; then
        if [[ "${rc}" -ne 0 || "${published}" -eq 0 \
              || -e "${c}/bad/run.tar" || -e "${c}/incoming/run.tar" ]] ; then
            echo "FAIL: ${name} (rc=${rc}, published=${published})"
            echo "${out}" | sed 's/^/    /'
            failed=1
            return
        fi
        if grep -q '^tar:' <<<"${out}" ; then
            echo "FAIL: ${name} (tar complained)"
            echo "${out}" | sed 's/^/    /'
            failed=1
            return
        fi
        CASE_DIR="${c}"
    else
        if [[ "${published}" -ne 0 || ! -e "${c}/bad/run.tar" \
              || -e "${c}/incoming/run.tar" ]] ; then
            echo "FAIL: ${name} (not rejected, published=${published})"
            echo "${out}" | sed 's/^/    /'
            failed=1
            return
        fi
        # No directory may be created in storage either
        if [[ -n "$(find "${c}/storage" -mindepth 1 -print -quit)" ]] ; then
            echo "FAIL: ${name} (storage not empty)"
            failed=1
            return
        fi
    fi
    echo "PASS: ${name}"
}

pop_none() { :; }
pop_unrelated() { echo x >extra.txt; }
pop_no_bundle() { rm raw_log_bundle.tpxz; }
# Entry names are matched as strings, not as patterns
pop_bypass_link() { ln -s /etc/passwd lnk; }
pop_bypass_option() {
    echo x >"--to-command=touch\$IFS'PWNED'|trc-stats.txt"
}
pop_empty() { :; }
pop_empty_append() { head -c 10240 /dev/zero >"$1"; }

run_case "no attachments (as before)" ok pop_none
run_case "unrelated top-level file" reject pop_unrelated
run_case "only metadata" reject pop_no_bundle
if ! grep -q 'missing mandatory: raw_log_bundle.tpxz$' <<<"${LAST_OUT}" ; then
    echo "FAIL: only metadata: missing log bundle not reported"
    failed=1
fi
run_case "pattern-like symlink name" reject pop_bypass_link \
    -P --transform='s,^lnk$,./attachments/node_id8/x|trc-stats.txt,'
run_case "option-like name" reject pop_bypass_option

pop_valid() {
    mkdir -p attachments/node_id8
    echo '[]' >attachments/node_id8/attachments.json
    echo console >attachments/node_id8/trex-console.txt
    chmod 4755 attachments/node_id8/trex-console.txt
}
pop_dir_only() { mkdir -p attachments/node_id8; }
pop_dotdot() {
    mkdir -p attachments/node_id8
    echo x >attachments/node_id8/ok.txt
    echo x >evil
}
pop_abs() { echo x >abs; }
pop_symlink() {
    mkdir -p attachments/node_id8
    ln -s /etc/passwd attachments/node_id8/link
}
pop_symlink_dir() { mkdir -p attachments; ln -s /tmp attachments/node_id8; }
pop_hardlink() {
    mkdir -p attachments/node_id8
    echo x >attachments/node_id8/a
    ln attachments/node_id8/a attachments/node_id8/b
}
pop_fifo() { mkdir -p attachments/node_id8; mkfifo attachments/node_id8/f; }
pop_badname() {
    mkdir -p attachments/node_id8
    echo x >"attachments/node_id8/bad name"
}
pop_badchar() {
    mkdir -p attachments/node_id8
    echo x >'attachments/node_id8/a$b'
}
pop_newline() {
    mkdir -p attachments/node_id8
    echo x >$'attachments/node_id8/a\nb'
}
pop_backslash() {
    mkdir -p attachments/node_id8
    echo x >'attachments/node_id8/a\b'
}
pop_longname() {
    mkdir -p attachments/node_id8
    echo x >"attachments/node_id8/$(printf 'a%.0s' $(seq 129))"
}
pop_badnode() { mkdir -p attachments/other; echo x >attachments/other/a; }
pop_nonum() { mkdir -p attachments/node_id; echo x >attachments/node_id/a; }
pop_toodeep() {
    mkdir -p attachments/node_id8/sub
    echo x >attachments/node_id8/sub/a
}
pop_toplevel_file() { mkdir -p attachments; echo x >attachments/a; }
pop_attach_file() { echo x >attachments; }
pop_top_symlink() { ln -s /etc/passwd trc-stats.txt; }
# Archived after meta_data.json, so stored as a hard link to it
pop_top_hardlink() { ln meta_data.json trc-stats.txt; }
pop_prefixed() {
    mkdir -p attachments/node_id8
    echo x >attachments/node_id8/a
}
pop_rooted() { mkdir -p attachments/node_id8; echo x >attachments/node_id8/a; }
pop_double_slash() { mkdir -p d; echo x >d/f; }
pop_samename() {
    mkdir -p attachments/node_id8
    echo x >attachments/node_id8/a
}
pop_samename_append() {
    rm attachments/node_id8/a
    ln -s /etc/passwd attachments/node_id8/a
    tar -rf "$1" attachments/node_id8/a
}
pop_odd_dir_mode() {
    mkdir -p attachments/node_id8
    echo x >attachments/node_id8/a
}
pop_private() {
    mkdir -p attachments/node_id8
    echo x >attachments/node_id8/a
}

# Check the modes under attachments/ of the case that passed last.
# Arguments:
#   case name
#   expected mode of files
#   expected mode of directories
check_attach_modes() {
    local name="$1"
    local fmode="$2"
    local dmode="$3"
    local s
    local bad

    [[ -n "${CASE_DIR}" ]] || return
    s="$(find "${CASE_DIR}/storage" -type d -name 'cfg-*')"
    bad="$(cd "${s}" && find attachments \( -type f ! -perm "${fmode}" \
               -o -type d ! -perm "${dmode}" \) -printf '%m %p\n')"
    if [[ -n "${bad}" ]] ; then
        echo "FAIL: ${name}: modes other than ${fmode}/${dmode}:"
        echo "${bad}" | sed 's/^/    /'
        failed=1
    fi
}

run_case "valid attachments" ok pop_valid
if [[ -n "${CASE_DIR}" ]] ; then
    s="$(find "${CASE_DIR}/storage" -type d -name 'cfg-*')"
    for f in attachments.json trex-console.txt ; do
        if [[ ! -f "${s}/attachments/node_id8/${f}" ]] ; then
            echo "FAIL: ${f} missing in storage"
            failed=1
        fi
    done
    if [[ -n "$(find "${s}/attachments" -perm /7000)" ]] ; then
        echo "FAIL: special permission bits kept"
        failed=1
    fi
    [[ -f "${s}/.done" ]] || { echo "FAIL: no done marker"; failed=1; }
fi
run_case "attachments dir only" ok pop_dir_only
run_case "directory with odd mode" ok pop_odd_dir_mode --mode=a-x
if [[ -n "${CASE_DIR}" ]] ; then
    s="$(find "${CASE_DIR}/storage" -type d -name 'cfg-*')"
    if [[ ! -x "${s}/attachments/node_id8" \
          || ! -f "${s}/attachments/node_id8/a" ]] ; then
        echo "FAIL: odd directory mode kept"
        failed=1
    fi
fi
run_case "files stored private" ok pop_private --mode=go-rwx
check_attach_modes "files stored private" 644 755
UNPACK_UMASK=027 run_case "restrictive umask" ok pop_private --mode=go-rwx
check_attach_modes "restrictive umask" 640 750
run_case "dotdot entry" reject pop_dotdot -P \
    --transform='s,^evil$,attachments/../evil,'
run_case "absolute entry" reject pop_abs -P --transform='s,^abs$,/abs/path,'
run_case "./attachments entry" reject pop_prefixed -P \
    --transform='s,^attachments/,./attachments/,'
run_case "/attachments entry" reject pop_rooted -P \
    --transform='s,^attachments/,/attachments/,'
run_case "doubled slash" reject pop_double_slash -P \
    --transform='s,^d/f$,attachments/node_id8//f,;s,^d$,attachments/node_id8,'
run_case "symlink file" reject pop_symlink
run_case "symlink dir" reject pop_symlink_dir
run_case "file then symlink of same name" reject pop_samename
run_case "hardlink" reject pop_hardlink
run_case "fifo" reject pop_fifo
run_case "space in name" reject pop_badname
run_case "bad char in name" reject pop_badchar
run_case "newline in name" reject pop_newline
run_case "backslash in name" reject pop_backslash
run_case "too long name" reject pop_longname
run_case "non node_id dir" reject pop_badnode
run_case "node_id without digits" reject pop_nonum
run_case "too deep" reject pop_toodeep
run_case "file directly in attachments" reject pop_toplevel_file
run_case "attachments is a file" reject pop_attach_file
run_case "allowed top-level name as symlink" reject pop_top_symlink
run_case "allowed top-level name as hardlink" reject pop_top_hardlink
# Check that the last case was refused as not a GNU tar before anything
# in it was looked at: that is the only error reported.
# Arguments: case name
check_not_gnu_tar() {
    if [[ "$(grep -c '^ERROR: ' <<<"${LAST_OUT}")" -ne 1 ]] \
       || ! grep -q '^ERROR: .*: not a tar file$' <<<"${LAST_OUT}" ; then
        echo "FAIL: $1: not refused as not a tar file"
        echo "${LAST_OUT}" | sed 's/^/    /'
        failed=1
    fi
}

pop_garbage() { :; }
pop_garbage_append() { head -c 3000 /dev/urandom >"$1"; }

# An archive of zero blocks only is not recognized as a GNU tar
run_case "empty tar" reject pop_empty
check_not_gnu_tar "empty tar"
# Valid content, but not in GNU format
run_case "POSIX tar" reject pop_valid --format=posix
check_not_gnu_tar "POSIX tar"
run_case "ustar tar" reject pop_valid --format=ustar
check_not_gnu_tar "ustar tar"
run_case "not a tar" reject pop_garbage
check_not_gnu_tar "not a tar"


#######################################################################
# Live tars and the final tar of a live run. Every case has its own
# storage, a client state (fragments in live/, attachments) that tars
# are made of, and a Bublik stub.
#######################################################################

BUBLIK="http://bublik.test"
IMPORT_URL="${BUBLIK}/api/v2/importruns/source/?url=${BUBLIK}/logs"
SUBPATH="ts/2026/11/23/cfg-11:00:00"
ZERO_SHA="$(printf '0%.0s' $(seq 64))"
echo a >"${WORK}/data"
echo bundle >"${WORK}/bundle"
echo final >"${WORK}/final.txt"

# Write a GNU tar the way the watcher does (python tarfile), with
# entries of any type and name; MKTAR_FORMAT=PAX makes a POSIX tar.
# Arguments: tar file, then triples of entry type (f file, d directory,
# l symlink, h hard link, c character device, p fifo), entry name and
# argument (data file for f, target for l and h, ignored otherwise).
cat >"${WORK}/mktar.py" <<'PY'
import io
import os
import sys
import tarfile

TYPES = {"f": tarfile.REGTYPE, "d": tarfile.DIRTYPE, "l": tarfile.SYMTYPE,
         "h": tarfile.LNKTYPE, "c": tarfile.CHRTYPE, "p": tarfile.FIFOTYPE}
FORMAT = getattr(tarfile, os.environ.get("MKTAR_FORMAT", "GNU") + "_FORMAT")

args = sys.argv[2:]
with tarfile.open(sys.argv[1], "w", format=FORMAT) as tar:
    for i in range(0, len(args), 3):
        kind, name, arg = args[i:i + 3]
        ti = tarfile.TarInfo(name)
        ti.type = TYPES[kind]
        ti.mode = 0o755 if kind == "d" else 0o644
        ti.mtime = 1764000000
        data = None
        if kind == "f":
            with open(arg, "rb") as f:
                data = f.read()
            ti.size = len(data)
        elif kind in ("l", "h"):
            ti.linkname = arg
        tar.addfile(ti, None if data is None else io.BytesIO(data))
PY

# Print the live manifest of a client state.
# Arguments: state directory, sequence number
cat >"${WORK}/manifest.py" <<'PY'
import hashlib
import json
import os
import sys


def entry(path):
    with open(path, "rb") as f:
        data = f.read()
    return {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()}


state = sys.argv[1]
files = {}
attachments = {}
live = os.path.join(state, "live")
for name in sorted(os.listdir(live)):
    files[name] = entry(os.path.join(live, name))
att = os.path.join(state, "attachments")
for node in sorted(os.listdir(att)):
    for name in sorted(os.listdir(os.path.join(att, node))):
        attachments[f"{node}/{name}"] = entry(os.path.join(att, node, name))
json.dump({"version": 1, "seq": int(sys.argv[2]), "files": files,
           "attachments": attachments}, sys.stdout, sort_keys=True)
PY

# Make the stubs directory put first in PATH of the unpack script.
#
# Bublik stub: a curl that records the URLs it gets in "calls". An
# import request is answered with task "task-<N>". A status request
# lists an unrelated import in flight and, while the file "statuses" is
# not empty, the last import with the status from its first line
# (dropped unless it is the last one). Files that change the behaviour:
# "query_fail" and "trigger_fail" (requests fail), "query_delay" and
# "trigger_delay" (seconds a request takes); "query_started" and
# "trigger_started" are created when a request comes.
#
# flock, mkdir, mv, sha256sum and tar run the real commands, but the
# first of them called after "<command>.pause" is created renames it to
# "<command>.paused" and waits until that is removed; with "tar.fail"
# tar fails to extract; with "flock.timeout" flock fails as if its wait
# timed out (only when it waits as many seconds as the file says, if it
# says anything).
# Arguments: stub directory
make_stub() {
    cat >"$1/wrap" <<'SH'
#!/bin/bash
d="$(dirname "$0")"
c="$(basename "$0")"
PATH="${PATH#"${d}:"}"
if [[ -e "${d}/${c}.fail" && " $* " == *" -xf "* ]] ; then
    echo "${c}: stub failure" >&2
    exit 2
fi
if [[ -e "${d}/${c}.timeout" ]] ; then
    w="$(cat "${d}/${c}.timeout")"
    [[ -n "${w}" && " $* " != *" -w ${w} "* ]] || exit 1
fi
if mv "${d}/${c}.pause" "${d}/${c}.paused" 2>/dev/null ; then
    while [[ -e "${d}/${c}.paused" ]] ; do
        sleep 0.05
    done
fi
exec "${c}" "$@"
SH
    chmod +x "$1/wrap"
    ln -s wrap "$1/flock"
    ln -s wrap "$1/mkdir"
    ln -s wrap "$1/mv"
    ln -s wrap "$1/sha256sum"
    ln -s wrap "$1/tar"

    cat >"$1/curl" <<'SH'
#!/bin/bash
d="$(dirname "$0")"
url="${*: -1}"
echo "${url}" >>"${d}/calls"
case "${url}" in
    */api/v2/session_import/*)
        touch "${d}/query_started"
        [[ ! -e "${d}/query_delay" ]] || sleep "$(cat "${d}/query_delay")"
        if [[ -e "${d}/query_fail" ]] ; then
            echo "curl: (7) stub failure" >&2
            exit 7
        fi
        mine=
        if [[ -s "${d}/statuses" ]] ; then
            mine=", {\"status\": \"$(head -n 1 "${d}/statuses")\","
            mine+=" \"celery_task\": \"task-$(cat "${d}/n")\","
            mine+=" \"run_source_url\": \"x\"}"
            [[ "$(wc -l <"${d}/statuses")" -le 1 ]] \
                || sed -i 1d "${d}/statuses"
        fi
        echo "{\"pagination\": {}, \"results\": [{\"status\": \"STARTED\"," \
             "\"celery_task\": \"other\", \"run_source_url\": \"y\"}${mine}]}"
        ;;
    *)
        touch "${d}/trigger_started"
        [[ ! -e "${d}/trigger_delay" ]] || sleep "$(cat "${d}/trigger_delay")"
        if [[ -e "${d}/trigger_fail" ]] ; then
            echo "curl: (7) stub failure" >&2
            exit 7
        fi
        n=$(( $(cat "${d}/n" 2>/dev/null || echo 0) + 1 ))
        echo "${n}" >"${d}/n"
        echo "{\"job_tasks_data\": [{\"celery_task_id\": \"task-${n}\"}]}"
        ;;
esac
SH
    chmod +x "$1/curl"
}

live_n=0

# Start a live case: a client state with fragments a, b, c and one
# attachment, an empty storage, a Bublik stub.
# Arguments: case name
live_case() {
    CASE="$1"
    CASE_FAILED=
    L="${WORK}/live${live_n}"
    R="${L}/storage/${SUBPATH}"
    SEQ=0
    ERR=
    live_n=$((live_n + 1))
    mkdir -p "${L}/storage" "${L}/stub" "${L}/tars" "${L}/state/live" \
             "${L}/state/attachments/node_id1"
    cat >"${L}/meta_data.json" <<JSON
{"version": 1, "metas": [
  {"name": "CAMPAIGN_DATE", "value": "2026-11-23"},
  {"name": "TS_NAME", "value": "ts"},
  {"name": "CFG", "value": "cfg"},
  {"name": "START_TIMESTAMP", "value": "2026-11-23T11:00:00+00:00"}
]}
JSON
    echo '{"iters": []}' >"${L}/bublik.json"
    echo a >"${L}/state/live/a"
    echo b >"${L}/state/live/b"
    echo c >"${L}/state/live/c"
    echo out >"${L}/state/attachments/node_id1/out.txt"
    make_stub "${L}/stub"
}

# Make a live tar: meta_data.json, bublik.json, the manifest of the
# client state, and the given entries of the state with the directory
# entries the watcher adds.
# Globals (optional):
#   MANIFEST_EDIT   jq filter applied to the manifest
#   MANIFEST_RAW    text put as the manifest instead
#   MK_SKIP         one of the three files to leave out
# Arguments:
#   tar file
#   entries of the state (live/<name>, attachments/node_id<N>/<file>),
#   then optionally -- and more triples for mktar.py
mk_live() {
    local tar="$1"
    shift
    local m="${L}/manifest.json"
    local state=()
    local raw=()
    local args=()
    local e
    local node
    local nodes=" "

    while [[ $# -gt 0 && "$1" != "--" ]] ; do
        state+=("$1")
        shift
    done
    [[ $# -eq 0 ]] || { shift ; raw=("$@") ; }

    SEQ=$((SEQ + 1))
    python3 "${WORK}/manifest.py" "${L}/state" "${SEQ}" >"${m}"
    if [[ -n "${MANIFEST_EDIT}" ]] ; then
        jq -c "${MANIFEST_EDIT}" "${m}" >"${m}.new" && mv "${m}.new" "${m}"
    fi
    [[ -z "${MANIFEST_RAW}" ]] || echo "${MANIFEST_RAW}" >"${m}"

    for e in meta_data.json bublik.json ; do
        [[ "${MK_SKIP}" == "${e}" ]] || args+=(f "${e}" "${L}/${e}")
    done
    [[ "${MK_SKIP}" == live_manifest.json ]] \
        || args+=(f live_manifest.json "${m}")
    if [[ " ${state[*]} " == *" live/"* ]] ; then
        args+=(d live -)
    fi
    for e in "${state[@]}" ; do
        [[ "${e}" != live/* ]] || args+=(f "${e}" "${L}/state/${e}")
    done
    if [[ " ${state[*]} " == *" attachments/"* ]] ; then
        args+=(d attachments -)
    fi
    for e in "${state[@]}" ; do
        [[ "${e}" == attachments/* ]] || continue
        node="${e#attachments/}"
        node="${node%%/*}"
        if [[ "${nodes}" != *" ${node} "* ]] ; then
            args+=(d "attachments/${node}" -)
            nodes+="${node} "
        fi
        args+=(f "${e}" "${L}/state/${e}")
    done
    python3 "${WORK}/mktar.py" "${tar}" "${args[@]}" "${raw[@]}"
}

# Make the final tar of the run, with one attachment.
# Arguments: tar file
mk_final() {
    python3 "${WORK}/mktar.py" "$1" \
        f meta_data.json "${L}/meta_data.json" \
        f raw_log_bundle.tpxz "${WORK}/bundle" \
        d attachments - d attachments/node_id1 - \
        f attachments/node_id1/final.txt "${WORK}/final.txt"
}

# Run the unpack script with -j on a tar of the live case, with -S
# unless NO_STATUS is set.
# Arguments: prefix of the result files (.rc, .out, .err), tar file
unpack_bg() {
    local p="$1"
    local tar="$2"
    local opts=(-j -s storage -b "${IMPORT_URL}")
    local rc=0

    [[ -n "${NO_STATUS}" ]] || opts+=(-S "${BUBLIK}")
    ( cd "${L}" && PATH="${L}/stub:${PATH}" TE_LOGS_IMPORT_POLL=0.1 \
      "${UNPACK}" "${opts[@]}" "${tar}" ) >"${p}.out" 2>"${p}.err" || rc=$?
    echo "${rc}" >"${p}.rc"
}

# Load the results of unpack_bg into RC, OUT and ERR.
# Arguments: prefix of the result files
load_run() {
    RC="$(cat "$1.rc")"
    OUT="$(cat "$1.out")"
    ERR="$(cat "$1.err")"
}

# Run the unpack script on a tar of the live case, set RC, OUT, ERR.
# Arguments: tar file
unpack_live() {
    unpack_bg "${L}/run" "$1"
    load_run "${L}/run"
}

fail() {
    echo "FAIL: ${CASE}: $*"
    [[ -z "${ERR}" ]] || sed 's/^/    /' <<<"${ERR}"
    CASE_FAILED=1
    failed=1
}

# Check a condition of the current case.
# Arguments: description, then the command to run
check() {
    local what="$1"
    shift
    "$@" || fail "${what}"
}

case_done() {
    [[ -n "${CASE_FAILED}" ]] || echo "PASS: ${CASE}"
}

# Check the reply of the last run: exactly one JSON line on stdout with
# the given status and the matching exit status.
# Arguments: ok, resend or error; for error a part of the message and
# the kind of the error: "refused" (default; no "fault" or "retry" in
# the reply), "server" ("fault": "server") or "busy" ("retry": true)
expect_reply() {
    local want="$1"
    local part="$2"
    local kind="${3:-refused}"
    local msg
    local got

    case "${want}" in
        ok)
            [[ "${OUT}" == "{\"status\": \"ok\", \"path\": \"${SUBPATH}\"}" \
               && "${RC}" -eq 0 ]] \
                || fail "expected ok, got rc=${RC}: ${OUT}"
            ;;
        resend)
            [[ "${OUT}" == '{"status": "resend"}' && "${RC}" -eq 0 ]] \
                || fail "expected resend, got rc=${RC}: ${OUT}"
            ;;
        error)
            msg="$(jq -r 'select(.status == "error") | .message' \
                   <<<"${OUT}" 2>/dev/null)"
            [[ "$(wc -l <<<"${OUT}")" -eq 1 && -n "${msg}" \
               && "${msg}" == *"${part}"* && "${RC}" -eq 1 ]] \
                || fail "expected error '${part}', got rc=${RC}: ${OUT}"
            got="$(jq -r 'if .fault == "server" and (has("retry") | not)
                          then "server"
                          elif .retry == true and (has("fault") | not)
                          then "busy"
                          elif (has("fault") or has("retry")) | not
                          then "refused" else "mixed" end' \
                   <<<"${OUT}" 2>/dev/null)"
            [[ "${got}" == "${kind}" ]] \
                || fail "expected a ${kind} error, got ${got}: ${OUT}"
            ;;
    esac
    # Listing a refused tar may make tar warn about its names
    if [[ "${want}" != error ]] && grep -q '^tar:' <<<"${ERR}" ; then
        fail "tar complained"
    fi
}

# Print names in a directory, sorted, on one line.
entries() {
    (cd "$1" && find . -mindepth 1 -maxdepth 1 -printf '%f\n' \
                | LC_ALL=C sort | tr '\n' ' ')
}

# Print a snapshot of a tree: names, types, modes, sizes, file times
# and checksums.
snap() {
    (cd "$1" && find . -type d -printf 'd %m %p\n' \
                       -o -printf '%y %m %s %T@ %p\n' | LC_ALL=C sort \
             && find . -type f -exec sha256sum {} + | LC_ALL=C sort)
}

# Count import requests and status requests the stub got.
triggers() {
    local n=0
    [[ ! -f "${L}/stub/calls" ]] \
        || n="$(grep -vc session_import "${L}/stub/calls")"
    echo "${n}"
}
queries() {
    local n=0
    [[ ! -f "${L}/stub/calls" ]] \
        || n="$(grep -c session_import "${L}/stub/calls")"
    echo "${n}"
}

wait_file() {
    local i
    for i in $(seq 200) ; do
        [[ ! -e "$1" ]] || return 0
        sleep 0.05
    done
    return 1
}

# Print the process IDs of all descendants of a process.
descendants() {
    local p
    for p in $(pgrep -P "$1") ; do
        echo "${p}"
        descendants "${p}"
    done
}

# Wait until a descendant of a process waits for a lock in flock.
# Arguments: process ID
wait_flock() {
    local i
    local p
    for i in $(seq 200) ; do
        for p in $(descendants "$1") ; do
            [[ "$(cat "/proc/${p}/comm" 2>/dev/null)" != flock ]] || return 0
        done
        sleep 0.05
    done
    return 1
}

# Kill a background run of the unpack script with all it has started.
# Arguments: process ID
kill_run() {
    kill -9 "$1" $(descendants "$1") 2>/dev/null
    wait "$1" 2>/dev/null
}

LIVE_LAYOUT=".live.lock .live_import .live_import.lock attachments"
LIVE_LAYOUT+=" bublik.json live_manifest.json meta_data.json"
LIVE_LAYOUT+=" raw_log_bundle.live "
FINAL_LAYOUT=".done attachments meta_data.json raw_log_bundle.tpxz "

# Start a live case with the full tar of the client state applied.
# Arguments: case name
live_start() {
    live_case "$1"
    mk_live "${L}/tars/full.tar" live/a live/b live/c \
        attachments/node_id1/out.txt
    unpack_live "${L}/tars/full.tar"
    expect_reply ok
}

live_case "live: full tar"
mk_live "${L}/tars/1.tar" live/a live/b live/c attachments/node_id1/out.txt
unpack_live "${L}/tars/1.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${LIVE_LAYOUT}"
check "fragments" diff -r -q "${L}/state/live" "${R}/raw_log_bundle.live"
check "attachments" diff -r -q "${L}/state/attachments" "${R}/attachments"
check "manifest" cmp -s "${L}/manifest.json" "${R}/live_manifest.json"
check "bublik.json" cmp -s "${L}/bublik.json" "${R}/bublik.json"
check "one import" test "$(triggers)" -eq 1
check "import URL" grep -qxF "${IMPORT_URL}/${SUBPATH}" "${L}/stub/calls"
check "import task kept" test "$(cat "${R}/.live_import")" == task-1
check "nothing left aside" test -z "$(find "${L}/storage" -name '.*' \
    ! -name .live.lock ! -name .live_import ! -name .live_import.lock)"
check "stdout is the reply only" test "$(wc -l <"${L}/run.out")" -eq 1
case_done

live_start "live: delta updates and deletes fragments"
echo b2 >"${L}/state/live/b"
rm "${L}/state/live/c"
echo d >"${L}/state/live/d"
mk_live "${L}/tars/2.tar" live/b live/d
unpack_live "${L}/tars/2.tar"
expect_reply ok
check "fragments" diff -r -q "${L}/state/live" "${R}/raw_log_bundle.live"
check "manifest" cmp -s "${L}/manifest.json" "${R}/live_manifest.json"
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${LIVE_LAYOUT}"
check "import of the delta" test "$(triggers)" -eq 2
case_done

live_start "live: delta without fragments"
echo '{"iters": [1]}' >"${L}/bublik.json"
mk_live "${L}/tars/2.tar"
unpack_live "${L}/tars/2.tar"
expect_reply ok
check "fragments kept" diff -r -q "${L}/state/live" "${R}/raw_log_bundle.live"
check "attachments kept" diff -r -q "${L}/state/attachments" \
                                    "${R}/attachments"
check "bublik.json replaced" cmp -s "${L}/bublik.json" "${R}/bublik.json"
check "manifest replaced" cmp -s "${L}/manifest.json" \
                                 "${R}/live_manifest.json"
check "import of the delta" test "$(triggers)" -eq 2
case_done

live_start "live: delta without entries removes a fragment"
rm "${L}/state/live/a"
mk_live "${L}/tars/2.tar"
unpack_live "${L}/tars/2.tar"
expect_reply ok
check "fragments" diff -r -q "${L}/state/live" "${R}/raw_log_bundle.live"
case_done

live_start "live: delta of attachments"
mkdir "${L}/state/attachments/node_id2"
echo x >"${L}/state/attachments/node_id2/x.txt"
rm -r "${L}/state/attachments/node_id1"
mk_live "${L}/tars/2.tar" attachments/node_id2/x.txt
unpack_live "${L}/tars/2.tar"
expect_reply ok
check "attachments" diff -r -q "${L}/state/attachments" "${R}/attachments"
case_done

live_start "live: generated files removed"
mkdir -p "${R}/html" "${R}/json"
echo x >"${R}/index.html"
echo x >"${R}/html/node_1.html"
echo x >"${R}/json/tree.json"
echo x >"${R}/log.txt"
mk_live "${L}/tars/2.tar"
unpack_live "${L}/tars/2.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${LIVE_LAYOUT}"
check "attachments kept" diff -r -q "${L}/state/attachments" \
                                    "${R}/attachments"
case_done

# A delta the server cannot verify gets resend and changes nothing.
# Globals: BAD_EDIT (jq filter for the manifest of the delta)
# Arguments: case name, then mk_live arguments of the delta
live_resend() {
    local name="$1"
    shift
    local before

    live_start "live resend: ${name}"
    [[ -z "${PREPARE}" ]] || eval "${PREPARE}"
    before="$(snap "${L}/storage")"
    MANIFEST_EDIT="${BAD_EDIT}" mk_live "${L}/tars/2.tar" "$@"
    unpack_live "${L}/tars/2.tar"
    expect_reply resend
    check "nothing changed" test "$(snap "${L}/storage")" == "${before}"
    check "no import" test "$(triggers)" -eq 1
    case_done
}

PREPARE='echo b2 >"${L}/state/live/b"' \
BAD_EDIT=".files.b.sha256 = \"${ZERO_SHA}\"" \
    live_resend "wrong checksum" live/b
PREPARE='echo b2 >"${L}/state/live/b"' BAD_EDIT='.files.b.size = 99' \
    live_resend "wrong size" live/b
BAD_EDIT=".files.zz = {\"size\": 1, \"sha256\": \"${ZERO_SHA}\"}" \
    live_resend "file in neither the tar nor the directory"
BAD_EDIT=".attachments[\"node_id3/x\"] = .files.a" \
    live_resend "attachment in neither the tar nor the directory"
# Same size, other content
PREPARE='echo x >"${L}/state/live/a"' \
    live_resend "file not sent differs from the stored one"
PREPARE='rm "${R}/raw_log_bundle.live/a"' \
    live_resend "stored fragment lost"
CASE="live: full tar after resend repairs the state"
CASE_FAILED=
mk_live "${L}/tars/3.tar" live/a live/b live/c attachments/node_id1/out.txt
unpack_live "${L}/tars/3.tar"
expect_reply ok
check "fragments" diff -r -q "${L}/state/live" "${R}/raw_log_bundle.live"
check "import" test "$(triggers)" -eq 2
case_done

live_case "live: first tar that cannot be verified"
MANIFEST_EDIT=".files.a.sha256 = \"${ZERO_SHA}\"" \
    mk_live "${L}/tars/1.tar" live/a live/b live/c \
        attachments/node_id1/out.txt
unpack_live "${L}/tars/1.tar"
expect_reply resend
check "no run directory" test -z "$(find "${L}/storage" -name '*cfg-*')"
check "no import" test "$(triggers)" -eq 0
case_done

live_start "live: delta that is not a GNU tar"
before="$(snap "${L}/storage")"
echo b2 >"${L}/state/live/b"
MKTAR_FORMAT=PAX mk_live "${L}/tars/2.tar" live/b
unpack_live "${L}/tars/2.tar"
expect_reply error "not a tar file"
check "only that error: ${ERR}" test "$(grep -c '^ERROR: ' <<<"${ERR}")" -eq 1
check "nothing changed" test "$(snap "${L}/storage")" == "${before}"
check "no import" test "$(triggers)" -eq 1
case_done

live_start "live: no import while one is in flight"
echo STARTED >"${L}/stub/statuses"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
unpack_live "${L}/tars/2.tar"
expect_reply ok
check "fragment applied" cmp -s "${L}/state/live/b" \
                                "${R}/raw_log_bundle.live/b"
check "status asked" test "$(queries)" -eq 1
check "no import" test "$(triggers)" -eq 1
echo SUCCESS >"${L}/stub/statuses"
echo b3 >"${L}/state/live/b"
mk_live "${L}/tars/3.tar" live/b
unpack_live "${L}/tars/3.tar"
expect_reply ok
check "import once finished" test "$(triggers)" -eq 2
check "new import task kept" test "$(cat "${R}/.live_import")" == task-2
case_done

live_start "live: import status unknown"
touch "${L}/stub/query_fail"
mk_live "${L}/tars/2.tar"
unpack_live "${L}/tars/2.tar"
expect_reply ok
check "no import within 10 minutes" test "$(triggers)" -eq 1
touch -d '11 minutes ago' "${R}/.live_import"
mk_live "${L}/tars/3.tar"
unpack_live "${L}/tars/3.tar"
expect_reply ok
check "import after 10 minutes" test "$(triggers)" -eq 2
case_done

live_start "live: no -S, import always triggered"
echo STARTED >"${L}/stub/statuses"
mk_live "${L}/tars/2.tar"
NO_STATUS=1 unpack_live "${L}/tars/2.tar"
expect_reply ok
check "import" test "$(triggers)" -eq 2
check "status not asked" test "$(queries)" -eq 0
case_done

live_case "normal tar with -j"
mk_final "${L}/tars/final.tar"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
check "import" test "$(triggers)" -eq 1
case_done

live_start "final tar while a live delta is applied"
mk_final "${L}/tars/final.tar"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
# The live delta stops while it verifies, under the lock
touch "${L}/stub/sha256sum.pause"
unpack_bg "${L}/live2" "${L}/tars/2.tar" &
pid_live=$!
check "live delta started" wait_file "${L}/stub/sha256sum.paused"
unpack_bg "${L}/final" "${L}/tars/final.tar" &
pid_final=$!
check "final tar waits for the lock" wait_flock "${pid_final}"
check "live state kept meanwhile" \
    test -d "${R}/raw_log_bundle.live" -a ! -e "${R}/.done"
rm "${L}/stub/sha256sum.paused"
wait "${pid_live}" "${pid_final}"
load_run "${L}/live2"
expect_reply ok
load_run "${L}/final"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
check "final attachments only" \
    test "$(cd "${R}/attachments" && find . -type f)" == ./node_id1/final.txt
# The live delta may request its import before the final tar or leave
# it to the final one
check "imports" test "$(triggers)" -ge 2 -a "$(triggers)" -le 3
case_done

live_start "late tars after the final one"
mk_final "${L}/tars/final.tar"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
before="$(snap "${L}/storage")"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
unpack_live "${L}/tars/2.tar"
expect_reply error "already published"
check "live tar changed nothing" test "$(snap "${L}/storage")" == "${before}"
unpack_live "${L}/tars/final.tar"
expect_reply error "already published"
check "final tar changed nothing" test "$(snap "${L}/storage")" == "${before}"
check "no more imports" test "$(triggers)" -eq 2
case_done

# A tar that waits for the lock while the run is finalized must be
# refused once it gets the lock, and must remove the lock file (it may
# have created it after the final tar removed it).
# Arguments: tar file
refused_after_lock() {
    local tar="$1"
    local holder
    local pid
    local before

    flock -x "${R}/.live.lock" -c "touch '${L}/held' ;
        while [ ! -e '${L}/release' ] ; do sleep 0.05 ; done" &
    holder=$!
    check "lock held" wait_file "${L}/held"
    unpack_bg "${L}/late" "${tar}" &
    pid=$!
    check "tar waits for the lock" wait_flock "${pid}"
    # What the final tar leaves, made while the lock is held
    rm -rf "${R:?}"/* "${R}/.live_import" "${R}/.live_import.lock"
    touch "${R}/.done" "${R}/raw_log_bundle.tpxz"
    before="$(snap "${L}/storage" | grep -v '/\.live\.lock$')"
    touch "${L}/release"
    wait "${holder}" "${pid}"
    load_run "${L}/late"
    expect_reply error "already published"
    check "only the lock file removed" \
        test "$(snap "${L}/storage")" == "${before}"
    check "no import" test "$(triggers)" -eq 1
}

live_start "live tar that gets the lock after the final one"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
refused_after_lock "${L}/tars/2.tar"
case_done

live_start "final tar that gets the lock after another final one"
mk_final "${L}/tars/final.tar"
refused_after_lock "${L}/tars/final.tar"
case_done

live_start "live tar checked before the final one ended"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
mk_final "${L}/tars/final.tar"
# The live tar stops after its check of the done marker, before it
# opens the lock
touch "${L}/stub/mkdir.pause"
unpack_bg "${L}/late" "${L}/tars/2.tar" &
pid=$!
check "live tar checked" wait_file "${L}/stub/mkdir.paused"
unpack_live "${L}/tars/final.tar"
expect_reply ok
rm "${L}/stub/mkdir.paused"
wait "${pid}"
load_run "${L}/late"
expect_reply error "already published"
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
case_done

live_case "first live tar renamed after the final one"
mk_live "${L}/tars/1.tar" live/a live/b live/c attachments/node_id1/out.txt
mk_final "${L}/tars/final.tar"
# The first live tar stops while it verifies its new directory
touch "${L}/stub/sha256sum.pause"
unpack_bg "${L}/first" "${L}/tars/1.tar" &
pid=$!
check "first live tar started" wait_file "${L}/stub/sha256sum.paused"
unpack_live "${L}/tars/final.tar"
expect_reply ok
rm "${L}/stub/sha256sum.paused"
wait "${pid}"
load_run "${L}/first"
expect_reply error "already published"
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
check "nothing left aside" test -z "$(find "${L}/storage" -name '.cfg-*')"
check "final import only" test "$(triggers)" -eq 1
case_done

live_start "final import requested when a cut final tar is sent again"
# The live import stays in flight, so the final tar waits after it has
# made the done marker; it is killed there
echo STARTED >"${L}/stub/statuses"
rm -f "${L}/stub/query_started"
mk_final "${L}/tars/final.tar"
TE_LOGS_IMPORT_WAIT=60 unpack_bg "${L}/final1" "${L}/tars/final.tar" &
pid=$!
check "final tar stored" wait_file "${R}/.done"
check "final tar waits for the import" wait_file "${L}/stub/query_started"
kill_run "${pid}"
check "final import not requested" test "$(triggers)" -eq 1
echo SUCCESS >"${L}/stub/statuses"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "final import" test "$(triggers)" -eq 2
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
unpack_live "${L}/tars/final.tar"
expect_reply error "already published"
check "requested once" test "$(triggers)" -eq 2
case_done

live_case "normal tar killed before its import is requested"
mk_final "${L}/tars/final.tar"
echo 5 >"${L}/stub/trigger_delay"
unpack_bg "${L}/final1" "${L}/tars/final.tar" &
pid=$!
check "import being requested" wait_file "${L}/stub/trigger_started"
kill_run "${pid}"
rm "${L}/stub/trigger_delay"
check "import still to be requested" test -e "${R}/.live_import"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
check "import requested" test "$(cat "${L}/stub/n")" -eq 1
case_done

live_start "final import requested again after a failed request"
touch "${L}/stub/trigger_fail"
mk_final "${L}/tars/final.tar"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "import still to be requested: $(entries "${R}")" \
    test "$(entries "${R}")" == \
         ".done .live_import .live_import.lock ${FINAL_LAYOUT#.done }"
rm "${L}/stub/trigger_fail"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
check "final import" test "$(cat "${L}/stub/n")" -eq 2
case_done

live_start "failed final extraction keeps the live state"
mk_final "${L}/tars/final.tar"
before="$(snap "${L}/storage")"
touch "${L}/stub/tar.fail"
unpack_live "${L}/tars/final.tar"
expect_reply error "cannot extract" server
check "nothing changed" test "$(snap "${L}/storage")" == "${before}"
rm "${L}/stub/tar.fail"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
case_done

live_start "live: failed extraction is a server fault"
before="$(snap "${L}/storage")"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
touch "${L}/stub/tar.fail"
unpack_live "${L}/tars/2.tar"
expect_reply error "cannot extract" server
check "nothing changed" test "$(snap "${L}/storage")" == "${before}"
check "no import" test "$(triggers)" -eq 1
case_done

live_start "live: lock file that cannot be opened is a server fault"
rm "${R}/.live.lock"
mkdir "${R}/.live.lock"
before="$(snap "${L}/storage")"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
unpack_live "${L}/tars/2.tar"
expect_reply error "cannot lock the run directory" server
check "nothing changed" test "$(snap "${L}/storage")" == "${before}"
check "no import" test "$(triggers)" -eq 1
case_done

live_start "live: busy run directory asks to send the tar again"
before="$(snap "${L}/storage")"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
touch "${L}/stub/flock.timeout"
unpack_live "${L}/tars/2.tar"
expect_reply error "run directory is busy" busy
check "nothing changed" test "$(snap "${L}/storage")" == "${before}"
check "no import" test "$(triggers)" -eq 1
rm "${L}/stub/flock.timeout"
# The delta still applies: the state has not changed
unpack_live "${L}/tars/2.tar"
expect_reply ok
check "fragments" diff -r -q "${L}/state/live" "${R}/raw_log_bundle.live"
check "import" test "$(triggers)" -eq 2
case_done

live_start "final tar: busy run directory asks to send it again"
mk_final "${L}/tars/final.tar"
before="$(snap "${L}/storage")"
touch "${L}/stub/flock.timeout"
unpack_live "${L}/tars/final.tar"
expect_reply error "run directory is busy" busy
check "nothing changed" test "$(snap "${L}/storage")" == "${before}"
rm "${L}/stub/flock.timeout"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
check "final import" test "$(triggers)" -eq 2
case_done

live_start "final tar: busy import asks to send it again"
mk_final "${L}/tars/final.tar"
# Only the import lock wait times out
sed -n 's/^IMPORT_LOCK_WAIT=//p' "${UNPACK}" >"${L}/stub/flock.timeout"
unpack_live "${L}/tars/final.tar"
expect_reply error "import of ${SUBPATH} is busy, send the tar again" busy
check "stored, import owed" test -e "${R}/.done" -a -e "${R}/.live_import"
check "no final import yet" test "$(triggers)" -eq 1
rm "${L}/stub/flock.timeout"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
check "final import" test "$(triggers)" -eq 2
case_done

live_case "missing file is a server fault"
unpack_live "${L}/tars/none.tar"
expect_reply error "no such file" server
case_done

live_start "killed final tar keeps the live state"
mk_final "${L}/tars/final.tar"
before="$(snap "${R}")"
# The final tar stops before it moves the bundle in, and is killed
touch "${L}/stub/mv.pause"
unpack_bg "${L}/final1" "${L}/tars/final.tar" &
pid=$!
check "final tar extracted" wait_file "${L}/stub/mv.paused"
kill_run "${pid}"
rm "${L}/stub/mv.paused"
# Only its staging directory is left
check "live state kept" \
    test "$(snap "${R}" | grep -v '\./\.final\.stage\.')" == "${before}"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
case_done

live_start "final tar sent again after a cut switch"
mk_final "${L}/tars/final.tar"
# The bundle is in place, the rest of the switch was not done
cp "${WORK}/bundle" "${R}/raw_log_bundle.tpxz"
mkdir "${R}/.final.stage.x"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
unpack_live "${L}/tars/2.tar"
expect_reply error "already published"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
case_done

live_start "live: run lock free during Bublik requests"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
echo 1 >"${L}/stub/query_delay"
echo 1 >"${L}/stub/trigger_delay"
rm -f "${L}/stub/query_started" "${L}/stub/trigger_started"
unpack_bg "${L}/live2" "${L}/tars/2.tar" &
pid=$!
check "status asked" wait_file "${L}/stub/query_started"
check "readers not blocked while status is asked" \
    flock -s -w 0.5 "${R}/.live.lock" true
check "import requested" wait_file "${L}/stub/trigger_started"
check "readers not blocked while import is requested" \
    flock -s -w 0.5 "${R}/.live.lock" true
wait "${pid}"
load_run "${L}/live2"
expect_reply ok
case_done

PREPARE='echo b2 >"${L}/state/live/b"' BAD_EDIT='.seq = 1' \
    live_resend "sequence number not after the stored one" live/b

live_start "live: full tar with an old sequence number"
echo b2 >"${L}/state/live/b"
mk_live "${L}/tars/2.tar" live/b
unpack_live "${L}/tars/2.tar"
expect_reply ok
# A restarted sender starts from 1 with a full tar
echo b3 >"${L}/state/live/b"
MANIFEST_EDIT='.seq = 1' mk_live "${L}/tars/3.tar" live/a live/b live/c \
    attachments/node_id1/out.txt
unpack_live "${L}/tars/3.tar"
expect_reply ok
check "fragments" diff -r -q "${L}/state/live" "${R}/raw_log_bundle.live"
check "manifest" cmp -s "${L}/manifest.json" "${R}/live_manifest.json"
case_done

live_start "final import requested once for two copies of the final tar"
mk_final "${L}/tars/final.tar"
# The final tar stops while it holds the run lock, then once more before
# it takes the import lock; meanwhile a copy of it arrives
touch "${L}/stub/mv.pause"
unpack_bg "${L}/final1" "${L}/tars/final.tar" &
pid=$!
check "final tar holds the run lock" wait_file "${L}/stub/mv.paused"
touch "${L}/stub/flock.pause"
rm "${L}/stub/mv.paused"
check "final tar stops before the import lock" \
    wait_file "${L}/stub/flock.paused"
check "final tar stored" test -e "${R}/.done"
unpack_live "${L}/tars/final.tar"
expect_reply ok
rm "${L}/stub/flock.paused"
wait "${pid}"
load_run "${L}/final1"
expect_reply ok
check "one final import" test "$(triggers)" -eq 2
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
case_done

live_start "live resend: sequence number older than the stored one"
for n in 2 3 ; do
    echo "b${n}" >"${L}/state/live/b"
    mk_live "${L}/tars/${n}.tar" live/b
    unpack_live "${L}/tars/${n}.tar"
    expect_reply ok
done
before="$(snap "${L}/storage")"
echo b4 >"${L}/state/live/b"
MANIFEST_EDIT='.seq = 2' mk_live "${L}/tars/4.tar" live/b
unpack_live "${L}/tars/4.tar"
expect_reply resend
check "nothing changed" test "$(snap "${L}/storage")" == "${before}"
check "no import" test "$(triggers)" -eq 3
case_done

live_start "import wait ends in time with a slow status request"
# Each status request takes 1.8 s and the import stays in flight: one
# more request would end after TE_LOGS_IMPORT_WAIT
echo STARTED >"${L}/stub/statuses"
echo 1.8 >"${L}/stub/query_delay"
mk_final "${L}/tars/final.tar"
start="$(date +%s%N)"
TE_LOGS_IMPORT_WAIT=2 unpack_live "${L}/tars/final.tar"
elapsed=$(( ($(date +%s%N) - start) / 1000000 ))
expect_reply ok
check "call took ${elapsed} ms, wait limit 2000 ms" test "${elapsed}" -lt 3000
check "status asked once" test "$(queries)" -eq 1
check "final import" test "$(triggers)" -eq 2
case_done

CASE="time budget of one call"
CASE_FAILED=
ERR=
budget=0
for v in LOCK_WAIT IMPORT_LOCK_WAIT TRIGGER_TIMEOUT IMPORT_WAIT_MAX ; do
    val="$(sed -n -e "s/^${v}=\([0-9][0-9]*\)$/\1/p" \
        -e "s/^${v}=\"\${TE_LOGS_IMPORT_WAIT:-\([0-9][0-9]*\)}\"$/\1/p" \
        "${UNPACK}")"
    if [[ ! "${val}" =~ ^[0-9]+$ ]] ; then
        fail "cannot read the default of ${v} from the script"
        budget=
        break
    fi
    budget=$((budget + val))
done
if [[ -n "${budget}" ]] ; then
    check "worst case ${budget} s within 240 s" test "${budget}" -le 240
    check "worst case stated in README.md" \
        grep -q "${budget} seconds" "$(dirname "${UNPACK}")/README.md"
fi
case_done

live_start "final tar waits for the import in flight"
printf 'STARTED\nSTARTED\nSUCCESS\n' >"${L}/stub/statuses"
mk_final "${L}/tars/final.tar"
unpack_live "${L}/tars/final.tar"
expect_reply ok
check "status asked until finished" test "$(queries)" -eq 3
check "import after that" \
    test "$(tail -n 1 "${L}/stub/calls")" == "${IMPORT_URL}/${SUBPATH}"
check "layout: $(entries "${R}")" test "$(entries "${R}")" == "${FINAL_LAYOUT}"
case_done

live_start "final tar does not wait for an import forever"
echo STARTED >"${L}/stub/statuses"
mk_final "${L}/tars/final.tar"
TE_LOGS_IMPORT_WAIT=0 unpack_live "${L}/tars/final.tar"
expect_reply ok
check "import" test "$(triggers)" -eq 2
case_done

# A live tar that must be refused with no change on disk.
# Globals: BAD_EDIT, BAD_RAW, BAD_SKIP (MANIFEST_EDIT, MANIFEST_RAW and
# MK_SKIP of the refused tar), NEW_RUN (refused as the first tar)
# Arguments: case name, a part of the expected error message, then
# mk_live arguments of the refused tar
live_refused() {
    local name="$1"
    local msg="$2"
    shift 2
    local before
    local imports=1

    if [[ -n "${NEW_RUN}" ]] ; then
        live_case "refused first live tar: ${name}"
        imports=0
    else
        live_start "refused live tar: ${name}"
    fi
    before="$(snap "${L}/storage")"
    MANIFEST_EDIT="${BAD_EDIT}" MANIFEST_RAW="${BAD_RAW}" \
    MK_SKIP="${BAD_SKIP}" mk_live "${L}/tars/bad.tar" "$@"
    unpack_live "${L}/tars/bad.tar"
    expect_reply error "${msg}"
    check "nothing changed" test "$(snap "${L}/storage")" == "${before}"
    check "no import" test "$(triggers)" -eq "${imports}"
    check "no command from the archive" test -z "$(find "${WORK}" -name PWNED)"
    case_done
}

D="${WORK}/data"
NA="not allowed file:"
NM="not in live_manifest.json:"
BM="invalid live_manifest.json"
live_refused "live/../x" "${NA} live/../x" -- f live/../x "${D}"
NEW_RUN=1 live_refused "live/../x" "${NA} live/../x" -- f live/../x "${D}"
live_refused "absolute name" "${NA} /live/a" -- f /live/a "${D}"
live_refused "./live/a" "${NA} ./live/a" -- f ./live/a "${D}"
live_refused "symlink" "${NA} live/l" -- l live/l /etc/passwd
live_refused "symlink named as a fragment" "${NA} live/a" -- \
    l live/a /etc/passwd
NEW_RUN=1 live_refused "symlink" "${NA} live/a" -- l live/a /etc/passwd
live_refused "symlink as live" "${NA} live" -- l live /tmp
live_refused "device node" "${NA} live/dev" -- c live/dev -
live_refused "fifo" "${NA} live/f" -- p live/f -
live_refused "hard link" "${NA} live/b" live/a -- h live/b live/a
live_refused "space in name" "${NA} live/a b" -- f "live/a b" "${D}"
live_refused "newline in name" "${NA} live/a" -- f $'live/a\nb' "${D}"
live_refused "live/.." "${NA} live/.." -- f live/.. "${D}"
live_refused "live as a file" "${NA} live" -- f live "${D}"
live_refused "option-like name" "${NA} --to-command" -- \
    f "--to-command=touch PWNED" "${D}"
live_refused "entry not in the manifest" "${NM} live/x" -- f live/x "${D}"
NEW_RUN=1 live_refused "entry not in the manifest" "${NM} live/x" -- \
    f live/x "${D}"
live_refused "duplicate entry" "duplicate entry: live/a" live/a -- \
    f live/a "${D}"
live_refused "unknown top-level file" "${NA} extra.txt" -- \
    f extra.txt "${D}"
live_refused "file directly in attachments" "${NA} attachments/a" -- \
    d attachments - f attachments/a "${D}"
live_refused "too deep attachment" "${NA} attachments/node_id1/sub" -- \
    d attachments - d attachments/node_id1 - d attachments/node_id1/sub - \
    f attachments/node_id1/sub/a "${D}"
live_refused "attachment not in the manifest" \
    "${NM} attachments/node_id1/new.txt" -- d attachments - \
    d attachments/node_id1 - f attachments/node_id1/new.txt "${D}"
live_refused "symlink attachment" "${NA} attachments/node_id1/out.txt" -- \
    d attachments - d attachments/node_id1 - \
    l attachments/node_id1/out.txt /etc/passwd
BAD_SKIP=bublik.json live_refused "no bublik.json" \
    "missing mandatory: bublik.json"
BAD_SKIP=meta_data.json live_refused "meta_data.json as a symlink" \
    "not a regular file: meta_data.json" -- l meta_data.json /etc/passwd
BAD_RAW="not json" live_refused "manifest not JSON" "${BM}"
BAD_RAW='{"version": 1, "seq": 1, "files": {}, "attachments": {}} {}' \
    live_refused "manifest of two values" "${BM}"
BAD_EDIT='.version = 2' live_refused "manifest version" "${BM}"
BAD_EDIT='.files = []' live_refused "manifest files not an object" "${BM}"
BAD_EDIT='.files.a = 1' live_refused "manifest entry not an object" "${BM}"
BAD_EDIT='.files[".."] = .files.a' live_refused "manifest name .." "${BM}"
BAD_EDIT='.files["../x"] = .files.a' live_refused "manifest name ../x" "${BM}"
BAD_EDIT='.files["a\nb"] = .files.a' \
    live_refused "manifest name with newline" "${BM}"
BAD_EDIT='.attachments["node_id1/../../x"] = .files.a' \
    live_refused "manifest attachment name" "${BM}"
BAD_EDIT='.files.a.sha256 = "xyz"' live_refused "manifest checksum" "${BM}"
BAD_EDIT='.files.a.size = -1' live_refused "manifest negative size" "${BM}"
BAD_EDIT='.files.a.size = 1.5' live_refused "manifest fractional size" "${BM}"

exit "${failed}"
