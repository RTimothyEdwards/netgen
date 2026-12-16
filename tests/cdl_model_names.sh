#!/bin/sh
# Run with the path to an installed Tcl-enabled Netgen executable.
set -eu
netgen=${1:?Usage: sh tests/cdl_model_names.sh /absolute/path/to/netgen}
tmpdir=$(mktemp -d)
trap 'rm -rf "$tmpdir"' EXIT
cd "$tmpdir"
: > setup.tcl

cat >plain.sp <<'SPICE'
.subckt top a b c
R1 a b rpoly 10
C1 b c cmetal 1p
.ends top
SPICE

cat >wrapped.sp <<'SPICE'
.subckt top a b c
R1 a b $[rpoly] 10
C1 b c $[cmetal] 1p
.ends top
SPICE

cat >value_first.sp <<'SPICE'
.subckt top a b c
R1 a b 10 $[rpoly]
C1 b c 1p $[cmetal]
.ends top
SPICE

sed 's/rpoly/other_resistor/' wrapped.sp > different.sp

for variant in wrapped value_first different; do
    "$netgen" -batch lvs 'plain.sp top' "$variant.sp top" setup.tcl "$variant.log" >"$variant.out"
    case "$variant" in
        different) expected='Final result: Netlists do not match.' ;;
        *) expected='Final result: Circuits match uniquely.' ;;
    esac
    if ! grep -Fq "$expected" "$variant.log"; then
        cat "$variant.log"
        exit 1
    fi
done
