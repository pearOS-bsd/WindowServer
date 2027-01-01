#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# On pearOS (FreeBSD with darwinator.ko): the protocol tests against the Mach-O WindowServer, both ends Mach-O.  The system's WindowServer may keep running:
# every test uses a socket of its own.  Made by test/macho/build.sh.   sh test/macho/check.sh; exit status: the number of tests that failed.
cd "$(dirname "$0")/../.." || exit 1
fail=0
run() {
	name=$1; shift
	if "$@" > "macho-$name.log" 2>&1; then echo "ok   $name"; else echo "FAIL $name"; tail -15 "macho-$name.log"; fail=$((fail+1)); fi
}
run wire sh test/run_wire.sh
run interactive sh test/run_interactive.sh
run robust sh test/run_robust.sh
run golden sh test/run_golden.sh
run generic sh test/run_one.sh test_generic
run props sh test/run_one.sh test_props
run window_release sh test/run_one.sh test_window_release
run opset26 env WSD_OPSET=26 sh test/run_one.sh test_opset26
run cadelete sh test/run_cadelete.sh
run shim sh test/run_shim.sh test_shim shim_basic
run shim2 sh test/run_shim.sh test_shim2 shim_api2
run shim3 sh test/run_shim.sh test_shim3 shim_api3
run shim4 sh test/run_shim.sh test_shim4 shim_api4
echo "$fail failed"
exit $fail
