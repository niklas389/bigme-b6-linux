#!/bin/sh
# tools/run_tests.sh [-j JOBS] [TEST.py ...]: the self-tests (default: all tools/tests/test_*.py) in parallel.
# A test that fails is run again alone, one after the other: some tests time a live program and can miss their
# window on a loaded machine. Only the result of the second run counts, and its output is shown; "repeated"
# names the tests that needed it. Exit status 1 when a test fails alone too.
# JOBS default: the number of processors, at most 8. Logs of the last run: work/test-logs/.
# Test: tools/tests/test_ci.py.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
J=$(nproc); [ "$J" -le 8 ] || J=8
if [ "${1:-}" = -j ]; then J=$2; shift 2; fi
[ $# -gt 0 ] || set -- "$REPO"/tools/tests/test_*.py
L=${B6_TEST_LOGS:-$REPO/work/test-logs}
rm -rf "$L"
mkdir -p "$L"
export L
printf '%s\0' "$@" | xargs -0 -n 1 -P "$J" sh -c '
	n=$(basename "$0" .py)
	python3 "$0" > "$L/$n.log" 2>&1 || printf "%s\n" "$0" > "$L/$n.failed"'
fail=0; again=
for f in "$L"/*.failed; do
	[ -e "$f" ] || continue
	t=$(cat "$f"); n=$(basename "$t" .py)
	if python3 "$t" > "$L/$n.again.log" 2>&1; then
		again="$again $n"
	else
		fail=$((fail + 1))
		echo "==== FAILED $n"
		tail -n 40 "$L/$n.again.log"
		[ -z "${GITHUB_ACTIONS:-}" ] || echo "::error::$n failed"
	fi
done
echo "self-tests: $# run, $fail failed${again:+, repeated alone and passed:$again}"
[ "$fail" = 0 ]
