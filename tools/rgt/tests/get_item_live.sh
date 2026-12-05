#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (C) 2026 Konstantin Ushakov
#
# Test that log pages of a run that is still going are served from its
# unpacked fragments (raw_log_bundle.live) exactly as they are served
# from raw_log_bundle.tpxz made from the same raw log, that items which
# need the original raw log are refused while the run is live, and that
# the fragments are read under a shared lock on .live.lock.
#
# Usage: get_item_live.sh <te-bin-dir> <raw-log>
# rgt-log-get-item and rgt-log-bundle-get-item are taken from the source
# tree, the other tools from <te-bin-dir>.

if [[ -z "$1" || -z "$2" ]]; then
    echo "Usage: $0 <te-bin-dir> <raw-log>" >&2
    exit 2
fi
BIN="$(cd "$1" && pwd)" || exit 2
RAW="$(readlink -f "$2")" || exit 2

SRC="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$(mktemp -d)"
trap 'chmod -R u+w "${WORK}"; rm -rf "${WORK}"' EXIT
export LD_LIBRARY_PATH="${BIN}/../lib${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"

UNAVAILABLE="not available while the run is live"
failed=0

fail()
{
    echo "FAIL: $*"
    failed=1
}

# The scripts find the other tools next to themselves, the tools find
# libraries and templates in ../lib and ../share: lay out a scratch
# installation with the scripts under test.
INST="${WORK}/inst/bin"
mkdir -p "${INST}" || exit 2
ln -s "${BIN}/../lib" "${WORK}/inst/lib" || exit 2
ln -s "${BIN}/../share" "${WORK}/inst/share" || exit 2
for f in "${BIN}"/* ; do
    ln -s "${f}" "${INST}/" || exit 2
done
ln -sf "${SRC}/rgt-log-get-item" "${INST}/rgt-log-get-item" || exit 2
ln -sf "${SRC}/rgt-log-bundle/rgt-log-bundle-get-item" \
    "${INST}/rgt-log-bundle-get-item" || exit 2

# Finalized run: the bundle
BUNDLE_RUN="${WORK}/bundle"
mkdir "${BUNDLE_RUN}" || exit 2
"${INST}/rgt-log-bundle-create" --no-sniff-log --raw-log="${RAW}" \
    --bundle="${BUNDLE_RUN}/raw_log_bundle.tpxz" || exit 2

# Live run: the same fragments unpacked, as the live publisher makes
# them before they are tarred. They must stay untouched: make them
# read-only and remember their listing.
LIVE_RUN="${WORK}/live"
LIVE_DIR="${LIVE_RUN}/raw_log_bundle.live"
mkdir -p "${LIVE_DIR}" || exit 2
"${INST}/rgt-conv" --mode=index "${RAW}" "${WORK}/log_idx" || exit 2
LC_NUMERIC=POSIX sort -n "${WORK}/log_idx" >"${WORK}/sorted_log_idx" \
    || exit 2
"${INST}/rgt-log-split" --raw-log="${RAW}" \
    --log-index="${WORK}/sorted_log_idx" --output-dir="${LIVE_DIR}/" \
    || exit 2
touch "${LIVE_RUN}/.live.lock" || exit 2
chmod -R a-w "${LIVE_DIR}" "${LIVE_RUN}/.live.lock" || exit 2
listing()
{
    find "${LIVE_DIR}" "${LIVE_RUN}/.live.lock" -printf '%P %s %T@ %m\n' \
        | sort
}
listing >"${WORK}/live_before"

# Request an item through the wrapper used by the 404 handler.
# Arguments: run directory, item path relative to it
get_item()
{
    "${INST}/rgt-log-get-item" --req-path="$1/$2" \
        >"${WORK}/out" 2>&1
}

# Request an item from both runs and compare the results.
# Arguments: item path relative to the run directory
check_same()
{
    local item="$1"
    local run

    for run in "${BUNDLE_RUN}" "${LIVE_RUN}" ; do
        if ! get_item "${run}" "${item}" ; then
            fail "${item} from ${run##*/}: $(cat "${WORK}/out")"
            return
        fi
        if [[ ! -f "${run}/${item}" ]] ; then
            fail "${item} from ${run##*/}: not generated"
            return
        fi
    done
    if cmp -s "${BUNDLE_RUN}/${item}" "${LIVE_RUN}/${item}" ; then
        echo "ok: ${item} is the same"
    else
        fail "${item} differs"
    fi
}

check_same json/tree.json

# A package with tests in it and its first test
read -r PKG TEST < <(python3 - "${BUNDLE_RUN}/json/tree.json" <<'PY'
import json
import os
import sys

with open(sys.argv[1]) as f:
    log = json.load(f)
tree = log['tree']
for pkg in tree[log['main_package']].get('children', []):
    if tree[pkg]['entity'] != 'pkg':
        continue
    tests = [n for n in tree[pkg].get('children', [])
             if tree[n]['entity'] == 'test']
    if tests:
        print(os.path.splitext(pkg)[0], os.path.splitext(tests[0])[0])
        break
PY
)
if [[ -z "${PKG}" || -z "${TEST}" ]] ; then
    echo "FAIL: no package with tests in tree.json" >&2
    exit 2
fi

check_same "json/${TEST}.json"
check_same "json/${PKG}.json"
check_same "html/${TEST}.html"
check_same log_gist.raw

for item in log.raw log.raw.bz2 log.txt bublik.xml caps ; do
    get_item "${LIVE_RUN}" "${item}"
    rc=$?
    if [[ "${rc}" -ne 2 ]] ; then
        fail "${item} from live: exit status ${rc}, expected 2"
    elif ! grep -qF "${UNAVAILABLE}" "${WORK}/out" ; then
        fail "${item} from live: unexpected message: $(cat "${WORK}/out")"
    elif [[ -e "${LIVE_RUN}/${item}" ]] ; then
        fail "${item} from live: generated anyway"
    else
        echo "ok: ${item} is refused"
    fi
done

# While the log server replaces the fragments (exclusive lock), a page
# request must wait.
item="html/${PKG}.html"
exec {lock_fd}<"${LIVE_RUN}/.live.lock"
flock -x "${lock_fd}"
get_item "${LIVE_RUN}" "${item}" &
pid=$!
sleep 1
if ! kill -0 "${pid}" 2>/dev/null || [[ -e "${LIVE_RUN}/${item}" ]] ; then
    fail "${item} request did not wait for the lock"
fi
flock -u "${lock_fd}"
exec {lock_fd}<&-
if ! wait "${pid}" ; then
    fail "${item} from live after unlock: $(cat "${WORK}/out")"
else
    echo "ok: ${item} waited for the lock"
fi
get_item "${BUNDLE_RUN}" "${item}" \
    || fail "${item} from bundle: $(cat "${WORK}/out")"
cmp -s "${BUNDLE_RUN}/${item}" "${LIVE_RUN}/${item}" \
    || fail "${item} differs"

# A run finalized after its fragments directory was found (the lock is
# gone, the bundle is there) is served from the bundle, and no lock file
# appears in it.
FINAL_RUN="${WORK}/final"
mkdir -p "${FINAL_RUN}/raw_log_bundle.live" || exit 2
cp "${BUNDLE_RUN}/raw_log_bundle.tpxz" "${FINAL_RUN}/" || exit 2
if ! "${INST}/rgt-log-bundle-get-item" \
        --bundle="${FINAL_RUN}/raw_log_bundle.live" \
        --req-path="${FINAL_RUN}/json/tree.json" >"${WORK}/out" 2>&1 ; then
    fail "tree.json of a finalized run: $(cat "${WORK}/out")"
elif ! cmp -s "${BUNDLE_RUN}/json/tree.json" "${FINAL_RUN}/json/tree.json"
then
    fail "tree.json of a finalized run differs"
elif [[ -e "${FINAL_RUN}/.live.lock" ]] ; then
    fail "lock file created in a finalized run"
else
    echo "ok: finalized run is served from its bundle"
fi

listing >"${WORK}/live_after"
cmp -s "${WORK}/live_before" "${WORK}/live_after" \
    || fail "fragments directory or its lock changed"

if [[ "${failed}" -ne 0 ]] ; then
    exit 1
fi
echo "PASS: live fragments are served as the bundle"
