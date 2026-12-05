#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#
# Regression suite for the compiler: compiles every example through the llvm
# and gcc backends and checks the result against known-good behavior.
set -eu

BUILD_DIR="${1:-build}"
AGNOSTIC="$BUILD_DIR/src/cli/agnostic"
WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT
export XDG_CACHE_HOME="$WORK_DIR/cache"

fail=0

expect_run() {
    backend=$1
    name=$2
    path=$3
    expected_stdout=$4
    out="$WORK_DIR/${name}_${backend}"

    if ! "$AGNOSTIC" "$path" --backend="$backend" --output="$out" >/dev/null 2>&1; then
        echo "FAIL: $name ($backend) did not compile"
        fail=1
        return
    fi

    actual_stdout="$("$out")"
    if [ "$actual_stdout" != "$expected_stdout" ]; then
        echo "FAIL: $name ($backend) stdout mismatch"
        echo "  expected: $expected_stdout"
        echo "  actual:   $actual_stdout"
        fail=1
        return
    fi
    echo "PASS: $name ($backend)"
}

expect_llvm_run() { expect_run llvm "$1" "$2" "$3"; }

expect_limited_run() {
    name=$1
    path=$2
    expected_stdout=$3
    backend=${4:-llvm}
    limit_kb=${5:-262144}
    out="$WORK_DIR/${name}_limited_${backend}"

    if ! "$AGNOSTIC" "$path" --backend="$backend" --output="$out" >/dev/null 2>&1; then
        echo "FAIL: $name (limited, $backend) did not compile"
        fail=1
        return
    fi

    actual_stdout="$(ulimit -v "$limit_kb"; "$out")"
    if [ "$actual_stdout" != "$expected_stdout" ]; then
        echo "FAIL: $name (limited, $backend) stdout mismatch"
        echo "  expected: $expected_stdout"
        echo "  actual:   $actual_stdout"
        fail=1
        return
    fi
    echo "PASS: $name (limited, $backend)"
}

expect_gcc_run() { expect_run gcc "$1" "$2" "$3"; }

expect_fatal() {
    name=$1
    path=$2
    expected_stderr=$3
    expected_code=$4
    out="$WORK_DIR/${name}_fatal"

    if ! "$AGNOSTIC" "$path" --output="$out" >/dev/null 2>&1; then
        echo "FAIL: $name (fatal) did not compile"
        fail=1
        return
    fi

    if actual_stderr="$(ulimit -v 262144; "$out" 2>&1 >/dev/null)"; then code=0; else code=$?; fi
    if [ "$code" != "$expected_code" ] || [ "$actual_stderr" != "$expected_stderr" ]; then
        echo "FAIL: $name expected exit $expected_code with: $expected_stderr"
        echo "  actual: exit $code with: $actual_stderr"
        fail=1
        return
    fi
    echo "PASS: $name (fatal)"
}

expect_hurd_compile() {
    name=$1
    path=$2
    out="$WORK_DIR/${name}_hurd"

    if ! "$AGNOSTIC" "$path" --target-os=hurd --output="$out" >/dev/null 2>&1; then
        echo "FAIL: $name (hurd) did not compile"
        fail=1
        return
    fi
    echo "PASS: $name (hurd, compile-only; not executed)"
}

expect_windows_run() {
    name=$1
    path=$2
    expected_stdout=$3
    out="$WORK_DIR/${name}_windows"

    if ! command -v wine >/dev/null 2>&1 || ! command -v lld-link >/dev/null 2>&1; then
        echo "SKIP: $name (windows; needs wine and lld-link)"
        return
    fi
    if ! "$AGNOSTIC" "$path" --target-os=windows --output="$out" >/dev/null 2>&1; then
        echo "FAIL: $name (windows) did not compile"
        fail=1
        return
    fi

    actual_stdout="$(WINEDEBUG=-all wine "$out.exe" 2>/dev/null)"
    if [ "$actual_stdout" != "$expected_stdout" ]; then
        echo "FAIL: $name (windows) stdout mismatch"
        echo "  expected: $expected_stdout"
        echo "  actual:   $actual_stdout"
        fail=1
        return
    fi
    echo "PASS: $name (windows)"
}

expect_freebsd_compile() {
    name=$1
    path=$2
    out="$WORK_DIR/${name}_freebsd"

    if ! "$AGNOSTIC" "$path" --backend=llvm --target-os=freebsd --output="$out" >/dev/null 2>&1; then
        echo "FAIL: $name (freebsd) did not compile"
        fail=1
        return
    fi
    echo "PASS: $name (freebsd, compile-only; llvm+gcc execution verified manually on a FreeBSD VM, not in CI)"
}

expect_reject() {
    name=$1
    path=$2
    expected_error=$3
    out="$WORK_DIR/${name}_reject"

    if "$AGNOSTIC" "$path" --backend=llvm --output="$out" >"$out.log" 2>&1; then
        echo "FAIL: $name expected a compile error, but compiled"
        fail=1
        return
    fi
    if ! grep -qF "$expected_error" "$out.log"; then
        echo "FAIL: $name error message mismatch"
        echo "  expected: $expected_error"
        fail=1
        return
    fi
    echo "PASS: $name (reject)"
}

expect_llvm_run closures "examples/closures.agn" "$(printf '1\n2\n3\n42')"
expect_llvm_run structs "examples/structs.agn" "$(printf '25\n4\n5\n10')"
expect_llvm_run comptime_platform "examples/comptime_platform.agn" "1"
expect_llvm_run hello "examples/hello.agn" "Hello, World!"
expect_llvm_run "odd path \"dq\" 'sq' \$(exit 1)" "examples/hello.agn" "Hello, World!"
expect_llvm_run fizzbuzz "examples/fizzbuzz.agn" \
    "$(printf '1\n2\nFizz\n4\nBuzz\nFizz\n7\n8\nFizz\nBuzz\n11\nFizz\n13\n14\nFizzBuzz\n16\n17\nFizz\n19\nBuzz\nFizz\n22\n23\nFizz\nBuzz\n26\nFizz\n28\n29\nFizzBuzz')"
expect_llvm_run primes "examples/primes.agn" "$(printf '2\n3\n5\n7\n11\n13\n17\n19\n23\n29')"
expect_llvm_run bubble_sort "examples/bubble_sort.agn" "$(printf '1\n2\n3\n4\n5\n7\n8\n9')"
expect_llvm_run strings_demo "examples/strings_demo.agn" "$(printf 'Hello, Agnostic!\n16\n-1\n1\n0\ntrue\nfalse')"
expect_llvm_run fibonacci "examples/fibonacci.agn" \
    "$(printf '0\n1\n1\n2\n3\n5\n8\n13\n21\n34\n55\n89\n144\n233\n377')"
expect_llvm_run generics "examples/generics.agn" "$(printf 'true\n5\nfalse\ndivide by zero\ntrue\n3\nfalse')"
expect_llvm_run floats "examples/floats.agn" \
    "$(printf '12.566360\n4.000000\n-1.000000\n3.750000\n0.600000\n-1.500000\nx < y\n2.000000\n5.500000')"
expect_llvm_run comptime_eval "examples/comptime_eval.agn" "$(printf '55\n10\ncombined true')"
expect_llvm_run comptime_generics "examples/comptime_generics.agn" "$(printf '7\n10\n42\n5\n6')"
expect_llvm_run comptime_generic_values "examples/comptime_generic_values.agn" "$(printf '15\n15\n42\n21')"
expect_llvm_run casts "examples/casts.agn" "$(printf '44\n255\n-56\n3\n1\n42\nhi')"

expect_gcc_run closures "examples/closures.agn" "$(printf '1\n2\n3\n42')"
expect_gcc_run structs "examples/structs.agn" "$(printf '25\n4\n5\n10')"
expect_gcc_run comptime_platform "examples/comptime_platform.agn" "1"
expect_gcc_run hello "examples/hello.agn" "Hello, World!"
expect_gcc_run fizzbuzz "examples/fizzbuzz.agn" \
    "$(printf '1\n2\nFizz\n4\nBuzz\nFizz\n7\n8\nFizz\nBuzz\n11\nFizz\n13\n14\nFizzBuzz\n16\n17\nFizz\n19\nBuzz\nFizz\n22\n23\nFizz\nBuzz\n26\nFizz\n28\n29\nFizzBuzz')"
expect_gcc_run primes "examples/primes.agn" "$(printf '2\n3\n5\n7\n11\n13\n17\n19\n23\n29')"
expect_gcc_run bubble_sort "examples/bubble_sort.agn" "$(printf '1\n2\n3\n4\n5\n7\n8\n9')"
expect_gcc_run strings_demo "examples/strings_demo.agn" "$(printf 'Hello, Agnostic!\n16\n-1\n1\n0\ntrue\nfalse')"
expect_gcc_run fibonacci "examples/fibonacci.agn" \
    "$(printf '0\n1\n1\n2\n3\n5\n8\n13\n21\n34\n55\n89\n144\n233\n377')"
expect_gcc_run generics "examples/generics.agn" "$(printf 'true\n5\nfalse\ndivide by zero\ntrue\n3\nfalse')"
expect_gcc_run floats "examples/floats.agn" \
    "$(printf '12.566360\n4.000000\n-1.000000\n3.750000\n0.600000\n-1.500000\nx < y\n2.000000\n5.500000')"
expect_gcc_run comptime_eval "examples/comptime_eval.agn" "$(printf '55\n10\ncombined true')"
expect_gcc_run comptime_generics "examples/comptime_generics.agn" "$(printf '7\n10\n42\n5\n6')"
expect_gcc_run comptime_generic_values "examples/comptime_generic_values.agn" "$(printf '15\n15\n42\n21')"
expect_gcc_run casts "examples/casts.agn" "$(printf '44\n255\n-56\n3\n1\n42\nhi')"

expect_llvm_run math_stdlib "scripts/testdata/math_test.agn" \
    "$(printf '7\n3\n1024\n9\n6\n12\n120\ntrue\nfalse\n10\n55\ntrue\nfalse\n55')"
expect_llvm_run strings_runtime "scripts/testdata/strings_runtime_test.agn" \
    "$(printf 'foobar\nhello Agnostic, value=00042')"
expect_llvm_run string_stdlib "scripts/testdata/string_test.agn" \
    "$(printf '5\n0\n-1\n1\nfoobar\ntrue\nfalse')"

expect_gcc_run math_stdlib "scripts/testdata/math_test.agn" \
    "$(printf '7\n3\n1024\n9\n6\n12\n120\ntrue\nfalse\n10\n55\ntrue\nfalse\n55')"
expect_gcc_run strings_runtime "scripts/testdata/strings_runtime_test.agn" \
    "$(printf 'foobar\nhello Agnostic, value=00042')"
expect_gcc_run string_stdlib "scripts/testdata/string_test.agn" \
    "$(printf '5\n0\n-1\n1\nfoobar\ntrue\nfalse')"

expect_llvm_run os_string "scripts/testdata/os_string_test.agn" \
    "$(printf 'HELLO\nworld\ntrue\n6\nfalse\ntrue\nfalse\ntrue\nfalse\ntrue\nfalse\ntrue\n101\nworld\nargcount_ok\ntrue\n9')"
expect_llvm_run loop_locals "scripts/testdata/loop_locals_test.agn" "1999999"
expect_llvm_run long_strings "scripts/testdata/long_strings_test.agn" \
    "$(printf '3000\n3050\ntrue\n000255|ff|  255|\n-9223372036854775808')"
expect_llvm_run numeric_conversions "scripts/testdata/numeric_conversions_test.agn" \
    "$(printf '%s\n' -100 200 200 -73 -200 203.000000 100.000000 4 8 4 127 true)"
expect_gcc_run os_string "scripts/testdata/os_string_test.agn" \
    "$(printf 'HELLO\nworld\ntrue\n6\nfalse\ntrue\nfalse\ntrue\nfalse\ntrue\nfalse\ntrue\n101\nworld\nargcount_ok\ntrue\n9')"
expect_gcc_run loop_locals "scripts/testdata/loop_locals_test.agn" "1999999"
expect_gcc_run long_strings "scripts/testdata/long_strings_test.agn" \
    "$(printf '3000\n3050\ntrue\n000255|ff|  255|\n-9223372036854775808')"
expect_gcc_run numeric_conversions "scripts/testdata/numeric_conversions_test.agn" \
    "$(printf '%s\n' -100 200 200 -73 -200 203.000000 100.000000 4 8 4 127 true)"

expect_llvm_run module_structs "scripts/testdata/modules/module_structs_test.agn" "5"
expect_gcc_run module_structs "scripts/testdata/modules/module_structs_test.agn" "5"
for backend in llvm gcc; do
    expect_limited_run folders "scripts/testdata/packages/folders_test.agn" "$(printf '12714\nab\n120002\nnmxy\n120\n21\n2')" "$backend" 262144
done
expect_windows_run folders "scripts/testdata/packages/folders_test.agn" "$(printf '12714\nab\n120002\nnmxy\n120\n21\n2')"
expect_llvm_run constants "scripts/testdata/modules/constants_test.agn" "$(printf '7\n42\n200\nagn\n7\n2\n10')"
expect_gcc_run constants "scripts/testdata/modules/constants_test.agn" "$(printf '7\n42\n200\nagn\n7\n2\n10')"
expect_llvm_run branch_returns "scripts/testdata/branch_returns_test.agn" "a"
expect_gcc_run branch_returns "scripts/testdata/branch_returns_test.agn" "a"
expect_llvm_run enum_match "scripts/testdata/modules/enum_match_test.agn" "$(printf '4\n3\n2\n0\nzero\nsmall\nlimit\nother\n3\ntrue')"
expect_gcc_run enum_match "scripts/testdata/modules/enum_match_test.agn" "$(printf '4\n3\n2\n0\nzero\nsmall\nlimit\nother\n3\ntrue')"
expect_llvm_run comptime_infer "scripts/testdata/comptime_infer_test.agn" "$(printf '7\n8\n200\n5\n10\n11\n0\n12\ntext\n1\n15\n25\n13\n14\n125')"
expect_gcc_run comptime_infer "scripts/testdata/comptime_infer_test.agn" "$(printf '7\n8\n200\n5\n10\n11\n0\n12\ntext\n1\n15\n25\n13\n14\n125')"
expect_llvm_run slices "scripts/testdata/slices_test.agn" "$(printf '60\n14\n3\n36\n100\n25\n0\n0\n110\n100\n12\n1\n200\n55\n58\nvalue 55 0055')"
expect_gcc_run slices "scripts/testdata/slices_test.agn" "$(printf '60\n14\n3\n36\n100\n25\n0\n0\n110\n100\n12\n1\n200\n55\n58\nvalue 55 0055')"
expect_fatal slice_index_oob "scripts/testdata/slice_index_oob_test.agn" "fatal error: index out of range" 2
expect_fatal slice_bounds_oob "scripts/testdata/slice_bounds_oob_test.agn" "fatal error: slice bounds out of range" 2
expect_freebsd_compile slices "scripts/testdata/slices_test.agn"
expect_hurd_compile slices "scripts/testdata/slices_test.agn"
expect_llvm_run block_scope "scripts/testdata/block_scope_test.agn" "$(printf '2\n1\ninner\ninner\n1')"
expect_gcc_run block_scope "scripts/testdata/block_scope_test.agn" "$(printf '2\n1\ninner\ninner\n1')"
expect_llvm_run param_modes "scripts/testdata/param_modes_test.agn" "$(printf '4\n11\n3\n6\n7\n9\n5\n1005\n5\nabc\n42\n77')"
expect_gcc_run param_modes "scripts/testdata/param_modes_test.agn" "$(printf '4\n11\n3\n6\n7\n9\n5\n1005\n5\nabc\n42\n77')"
expect_llvm_run moves "scripts/testdata/moves_test.agn" "$(printf 'z\nxy\nxy\nxy\nann\nbob\nann\nRL\n21\n27\nann\nloop!!!\nm')"
expect_gcc_run moves "scripts/testdata/moves_test.agn" "$(printf 'z\nxy\nxy\nxy\nann\nbob\nann\nRL\n21\n27\nann\nloop!!!\nm')"
expect_llvm_run exclusivity "scripts/testdata/exclusivity_test.agn" "$(printf '24\n6\n21')"
expect_gcc_run exclusivity "scripts/testdata/exclusivity_test.agn" "$(printf '24\n6\n21')"
expect_llvm_run closure_capture "scripts/testdata/closure_capture_test.agn" "$(printf '100\n2\n3\n5\n5\n13\n5\nowned\n7\n4')"
expect_gcc_run closure_capture "scripts/testdata/closure_capture_test.agn" "$(printf '100\n2\n3\n5\n5\n13\n5\nowned\n7\n4')"
expect_llvm_run unsafe "scripts/testdata/unsafe_test.agn" "$(printf '5\n720\nok')"
expect_gcc_run unsafe "scripts/testdata/unsafe_test.agn" "$(printf '5\n720\nok')"

expect_freebsd_compile closures "examples/closures.agn"
expect_freebsd_compile structs "examples/structs.agn"
expect_freebsd_compile comptime_platform "examples/comptime_platform.agn"
expect_freebsd_compile hello "examples/hello.agn"
expect_freebsd_compile fizzbuzz "examples/fizzbuzz.agn"
expect_freebsd_compile primes "examples/primes.agn"
expect_freebsd_compile bubble_sort "examples/bubble_sort.agn"
expect_freebsd_compile strings_demo "examples/strings_demo.agn"
expect_freebsd_compile fibonacci "examples/fibonacci.agn"
expect_freebsd_compile generics "examples/generics.agn"
expect_freebsd_compile floats "examples/floats.agn"
expect_freebsd_compile comptime_eval "examples/comptime_eval.agn"
expect_freebsd_compile comptime_generics "examples/comptime_generics.agn"
expect_freebsd_compile comptime_generic_values "examples/comptime_generic_values.agn"
expect_freebsd_compile casts "examples/casts.agn"
expect_freebsd_compile math_stdlib "scripts/testdata/math_test.agn"
expect_freebsd_compile strings_runtime "scripts/testdata/strings_runtime_test.agn"
expect_freebsd_compile string_stdlib "scripts/testdata/string_test.agn"
expect_freebsd_compile os_string "scripts/testdata/os_string_test.agn"

expect_hurd_compile closures "examples/closures.agn"
expect_hurd_compile structs "examples/structs.agn"
expect_hurd_compile comptime_platform "examples/comptime_platform.agn"
expect_hurd_compile hello "examples/hello.agn"
expect_hurd_compile fizzbuzz "examples/fizzbuzz.agn"
expect_hurd_compile primes "examples/primes.agn"
expect_hurd_compile bubble_sort "examples/bubble_sort.agn"
expect_hurd_compile strings_demo "examples/strings_demo.agn"
expect_hurd_compile fibonacci "examples/fibonacci.agn"
expect_hurd_compile generics "examples/generics.agn"
expect_hurd_compile floats "examples/floats.agn"
expect_hurd_compile comptime_eval "examples/comptime_eval.agn"
expect_hurd_compile comptime_generics "examples/comptime_generics.agn"
expect_hurd_compile comptime_generic_values "examples/comptime_generic_values.agn"
expect_hurd_compile casts "examples/casts.agn"
expect_hurd_compile math_stdlib "scripts/testdata/math_test.agn"
expect_hurd_compile strings_runtime "scripts/testdata/strings_runtime_test.agn"
expect_hurd_compile string_stdlib "scripts/testdata/string_test.agn"
expect_hurd_compile os_string "scripts/testdata/os_string_test.agn"

expect_limited_run alloc_stress "scripts/testdata/alloc_stress_test.agn" "400000"
expect_limited_run alloc_stress "scripts/testdata/alloc_stress_test.agn" "400000" gcc
expect_limited_run long_strings "scripts/testdata/long_strings_test.agn" \
    "$(printf '3000\n3050\ntrue\n000255|ff|  255|\n-9223372036854775808')"
expect_fatal out_of_memory "scripts/testdata/out_of_memory_test.agn" "fatal error: out of memory" 2
expect_limited_run string_ownership "scripts/testdata/string_ownership_test.agn" \
    "$(printf 'hello, own / hello, own\nitem-42\nfilled-3\n8\nabc\n42\nseen-21\n25000000')"
expect_limited_run string_ownership "scripts/testdata/string_ownership_test.agn" \
    "$(printf 'hello, own / hello, own\nitem-42\nfilled-3\n8\nabc\n42\nseen-21\n25000000')" gcc
for backend in llvm gcc; do
    expect_limited_run drop "scripts/testdata/drop_test.agn" "$(printf '0\n73878\n\n3')" "$backend" 8192
done
expect_windows_run drop "scripts/testdata/drop_test.agn" "$(printf '0\n73878\n\n3')"

box_output="$(printf '55\n12\nabcz\nz\n0\n1\nboxed\n420000')"
for backend in llvm gcc; do
    expect_limited_run box "scripts/testdata/box_test.agn" "$box_output" "$backend" 8192
done
expect_windows_run box "scripts/testdata/box_test.agn" "$box_output"
defaults_output="$(printf '1\n0\n1\n1\n1\n1\n0\n0\n1\n[]\n1.500000 true false 9223372036854775809\n6\n5')"
for backend in llvm gcc; do
    expect_limited_run defaults "scripts/testdata/defaults_test.agn" "$defaults_output" "$backend"
done
expect_windows_run defaults "scripts/testdata/defaults_test.agn" "$defaults_output"

syntax_output="$(printf '27\nabc\n8\n8\nabc+\n13\nxyz+\n-193\n3210\n36\n1\n2\n50982')"
for backend in llvm gcc; do
    expect_limited_run syntax "scripts/testdata/syntax_test.agn" "$syntax_output" "$backend" 8192
done
expect_windows_run syntax "scripts/testdata/syntax_test.agn" "$syntax_output"

chars_output="$(printf '97\n141\n252\n121\ndistance 25')"
for backend in llvm gcc; do
    expect_limited_run chars "scripts/testdata/chars_test.agn" "$chars_output" "$backend"
done
expect_windows_run chars "scripts/testdata/chars_test.agn" "$chars_output"

arrays_output="$(printf '1099\n347\n22\n15\ncdab!\n97 7\n5\nzz\n17\n101\nx1y\npqr\ngh\n3.500000\n3000000')"
for backend in llvm gcc; do
    expect_limited_run arrays "scripts/testdata/arrays_test.agn" "$arrays_output" "$backend" 8192
    expect_limited_run array_large "scripts/testdata/array_large_test.agn" "6" "$backend"
done
expect_windows_run arrays "scripts/testdata/arrays_test.agn" "$arrays_output"

vec_output="$(printf '0\n3015\n233\n304\n712\n0\napple:3 pears:13\napple pears\napple!?apple!z\n21\n60\n7\n499996')"
for backend in llvm gcc; do
    expect_limited_run vec "scripts/testdata/vec_test.agn" "$vec_output" "$backend" 8192
done
expect_windows_run vec "scripts/testdata/vec_test.agn" "$vec_output"

map_output="$(printf '0\nanna=31;bob=41;carl=50;\nbob=41;carl=50;anna=32;filled!=7;\n4541\n0\n1\n5667\n899930\n24989003\n319997\n1 2 high low 3 4\n4\n2 4 pears:13 ripe!\napple pears plum\nzz\n5\n4\n9\nvw\n124000')"
for backend in llvm gcc; do
    expect_limited_run map "scripts/testdata/map_test.agn" "$map_output" "$backend" 8192
done
expect_windows_run map "scripts/testdata/map_test.agn" "$map_output"

comptime_values_output="$(printf 'true\nfalse\ntrue\n0.750000 -1.125000\n4294967949')"
for backend in llvm gcc; do
    expect_limited_run comptime_values "scripts/testdata/comptime_values_test.agn" "$comptime_values_output" "$backend" 8192
done

logic_output="$(printf 'false\ntrue\nfalse\ntrue\n2\n27000')"
for backend in llvm gcc; do
    expect_limited_run logic "scripts/testdata/logic_test.agn" "$logic_output" "$backend" 8192
done

layout_output="$(printf '40\n\nabcde 10 c7 d\n(xy (many -))\n4\npqrstu\n5\n250000')"
for backend in llvm gcc; do
    expect_limited_run enum_layout "scripts/testdata/enum_layout_test.agn" "$layout_output" "$backend" 8192
done
expect_windows_run enum_layout "scripts/testdata/enum_layout_test.agn" "$layout_output"

enum_output="$(printf '0\n132301\nnamed boxy figure empty\nboxynamed boxy\n4\nheld\nheld!\n4\n16\n1\n650006')"
for backend in llvm gcc; do
    expect_limited_run enum_data "scripts/testdata/enum_data_test.agn" "$enum_output" "$backend" 8192
done
expect_windows_run enum_data "scripts/testdata/enum_data_test.agn" "$enum_output"
expect_fatal array_oob "scripts/testdata/array_oob_test.agn" "fatal error: index out of range" 2
expect_fatal div_zero "scripts/testdata/div_zero_test.agn" "fatal error: division by zero" 2
expect_fatal div_overflow "scripts/testdata/div_overflow_test.agn" "fatal error: integer overflow in division" 2
expect_fatal empty_function "scripts/testdata/empty_function_test.agn" "fatal error: call of an empty function value" 2
expect_fatal box_empty "scripts/testdata/box_empty_test.agn" "fatal error: access to an empty box" 2

expect_windows_run closures "examples/closures.agn" "$(printf '1\n2\n3\n42')"
expect_windows_run structs "examples/structs.agn" "$(printf '25\n4\n5\n10')"
expect_windows_run comptime_platform "examples/comptime_platform.agn" "0"
expect_windows_run hello "examples/hello.agn" "Hello, World!"
expect_windows_run "odd path 'sq' \$(exit 1)" "examples/hello.agn" "Hello, World!"
expect_windows_run fizzbuzz "examples/fizzbuzz.agn" \
    "$(printf '1\n2\nFizz\n4\nBuzz\nFizz\n7\n8\nFizz\nBuzz\n11\nFizz\n13\n14\nFizzBuzz\n16\n17\nFizz\n19\nBuzz\nFizz\n22\n23\nFizz\nBuzz\n26\nFizz\n28\n29\nFizzBuzz')"
expect_windows_run primes "examples/primes.agn" "$(printf '2\n3\n5\n7\n11\n13\n17\n19\n23\n29')"
expect_windows_run bubble_sort "examples/bubble_sort.agn" "$(printf '1\n2\n3\n4\n5\n7\n8\n9')"
expect_windows_run strings_demo "examples/strings_demo.agn" "$(printf 'Hello, Agnostic!\n16\n-1\n1\n0\ntrue\nfalse')"
expect_windows_run fibonacci "examples/fibonacci.agn" \
    "$(printf '0\n1\n1\n2\n3\n5\n8\n13\n21\n34\n55\n89\n144\n233\n377')"
expect_windows_run generics "examples/generics.agn" "$(printf 'true\n5\nfalse\ndivide by zero\ntrue\n3\nfalse')"
expect_windows_run floats "examples/floats.agn" \
    "$(printf '12.566360\n4.000000\n-1.000000\n3.750000\n0.600000\n-1.500000\nx < y\n2.000000\n5.500000')"
expect_windows_run comptime_eval "examples/comptime_eval.agn" "$(printf '55\n10\ncombined false')"
expect_windows_run comptime_generics "examples/comptime_generics.agn" "$(printf '7\n10\n42\n5\n6')"
expect_windows_run comptime_generic_values "examples/comptime_generic_values.agn" "$(printf '15\n15\n42\n21')"
expect_windows_run casts "examples/casts.agn" "$(printf '44\n255\n-56\n3\n1\n42\nhi')"
expect_windows_run math_stdlib "scripts/testdata/math_test.agn" \
    "$(printf '7\n3\n1024\n9\n6\n12\n120\ntrue\nfalse\n10\n55\ntrue\nfalse\n55')"
expect_windows_run strings_runtime "scripts/testdata/strings_runtime_test.agn" \
    "$(printf 'foobar\nhello Agnostic, value=00042')"
expect_windows_run string_stdlib "scripts/testdata/string_test.agn" \
    "$(printf '5\n0\n-1\n1\nfoobar\ntrue\nfalse')"
expect_windows_run os_string "scripts/testdata/os_string_test.agn" \
    "$(printf 'HELLO\nworld\ntrue\n6\nfalse\ntrue\nfalse\ntrue\nfalse\ntrue\nfalse\ntrue\n101\nworld\nargcount_ok\ntrue\n9')"
expect_windows_run loop_locals "scripts/testdata/loop_locals_test.agn" "1999999"
expect_windows_run long_strings "scripts/testdata/long_strings_test.agn" \
    "$(printf '3000\n3050\ntrue\n000255|ff|  255|\n-9223372036854775808')"
expect_windows_run numeric_conversions "scripts/testdata/numeric_conversions_test.agn" \
    "$(printf '%s\n' -100 200 200 -73 -200 203.000000 100.000000 4 8 4 127 true)"

expect_windows_run branch_returns "scripts/testdata/branch_returns_test.agn" "a"
expect_windows_run module_structs "scripts/testdata/modules/module_structs_test.agn" "5"
expect_windows_run constants "scripts/testdata/modules/constants_test.agn" "$(printf '7\n42\n200\nagn\n7\n2\n10')"
expect_windows_run enum_match "scripts/testdata/modules/enum_match_test.agn" "$(printf '4\n3\n2\n0\nzero\nsmall\nlimit\nother\n3\ntrue')"
expect_windows_run comptime_infer "scripts/testdata/comptime_infer_test.agn" "$(printf '7\n8\n200\n5\n10\n11\n0\n12\ntext\n1\n15\n25\n13\n14\n125')"
expect_windows_run slices "scripts/testdata/slices_test.agn" "$(printf '60\n14\n3\n36\n100\n25\n0\n0\n110\n100\n12\n1\n200\n55\n58\nvalue 55 0055')"

expect_reject bool_to_int "scripts/testdata/reject/bool_to_int.agn" "declared as i64, initialized with bool"
expect_reject int_to_bool "scripts/testdata/reject/int_to_bool.agn" "declared as bool, initialized with i64"
expect_reject ptr_to_int "scripts/testdata/reject/ptr_to_int.agn" "declared as i64, initialized with *i64"
expect_reject int_to_ptr "scripts/testdata/reject/int_to_ptr.agn" "declared as *i64, initialized with i64"
expect_reject ptr_store "scripts/testdata/reject/ptr_store.agn" "pointer assignment: expected i64, got bool"
expect_reject int_condition "scripts/testdata/reject/int_condition.agn" "condition must be bool, got i64"
expect_reject bool_int_compare "scripts/testdata/reject/bool_int_compare.agn" "cannot compare bool with i64"
expect_reject cast_to_bool "scripts/testdata/reject/cast_to_bool.agn" "cannot cast i64 to bool"
expect_reject ptr_cast_width "scripts/testdata/reject/ptr_cast_width.agn" "cannot cast *i64 to i32"
expect_reject unknown_var_type "scripts/testdata/reject/unknown_var_type.agn" "unknown type 'i46' for variable 'x'"
expect_reject unknown_param_type "scripts/testdata/reject/unknown_param_type.agn" "unknown type 'strng' for parameter 'a' (did you mean 'string'?)"
expect_reject unknown_return_type "scripts/testdata/reject/unknown_return_type.agn" "unknown type 'boool' for the return value"
expect_reject unknown_field_type "scripts/testdata/reject/unknown_field_type.agn" "unknown type 'i46' for field 'x' of struct 'Point'"
expect_reject unknown_array_type "scripts/testdata/reject/unknown_array_type.agn" "unknown type 'u9' for variable 'arr'"
expect_reject unknown_pointee_type "scripts/testdata/reject/unknown_pointee_type.agn" "unknown type 'flot' for variable 'p'"
expect_reject narrow_int "scripts/testdata/reject/narrow_int.agn" "declared as i8, initialized with i64 (convert explicitly with 'as i8')"
expect_reject float_to_int "scripts/testdata/reject/float_to_int.agn" "declared as i64, initialized with f64 (convert explicitly with 'as i64')"
expect_reject int64_to_float "scripts/testdata/reject/int64_to_float.agn" "declared as f64, initialized with i64 (convert explicitly with 'as f64')"
expect_reject signed_to_unsigned "scripts/testdata/reject/signed_to_unsigned.agn" "declared as u64, initialized with i8 (convert explicitly with 'as u64')"
expect_reject constant_overflow "scripts/testdata/reject/constant_overflow.agn" "declared as u8, initialized with i64 (constant 256 does not fit in u8)"
expect_reject negative_unsigned "scripts/testdata/reject/negative_unsigned.agn" "(constant -1 does not fit in u32)"
expect_reject operand_constant_overflow "scripts/testdata/reject/operand_constant_overflow.agn" "constant 200 does not fit in i8"
expect_reject mixed_float_int "scripts/testdata/reject/mixed_float_int.agn" "mismatched operand types f64 and i64 (convert one side explicitly with 'as')"
expect_reject mixed_signedness "scripts/testdata/reject/mixed_signedness.agn" "mismatched operand types i32 and u32"
expect_reject narrow_return "scripts/testdata/reject/narrow_return.agn" "return type mismatch: expected u8, got i64 (convert explicitly with 'as u8')"
expect_reject narrow_argument "scripts/testdata/reject/narrow_argument.agn" "argument 0 of 'take': expected i32, got i64 (convert explicitly with 'as i32')"
expect_reject lex_unexpected_char "scripts/testdata/reject/lex_unexpected_char.agn" "lex_unexpected_char.agn:7:19"
expect_reject parse_missing_name "scripts/testdata/reject/parse_missing_name.agn" "expected variable name"
expect_reject generic_type_arg "scripts/testdata/reject/generic_type_arg.agn" "argument 0 of 'identity' must be a type name (in main)"
expect_reject generic_value_arg "scripts/testdata/reject/generic_value_arg.agn" "argument 0 of 'scale' must be a compile-time constant"
expect_reject generic_arity "scripts/testdata/reject/generic_arity.agn" "'Box' expects 1 type argument(s), got 2 (in main)"
expect_reject generic_recursive "scripts/testdata/reject/generic_recursive.agn" "recursive generic instantiation of 'Node' (in Node)"
expect_reject import_cycle "scripts/testdata/reject/import_cycle.agn" "import cycle: cycle_a -> cycle_b -> cycle_a"
expect_reject recursive_struct "scripts/testdata/reject/recursive_struct.agn" "struct 'A' contains itself by value"
expect_reject duplicate_struct "scripts/testdata/reject/duplicate_struct.agn" "struct 'P' declared more than once"
expect_reject const_assign "scripts/testdata/reject/const_assign.agn" "cannot assign to constant 'N'"
expect_reject const_overflow "scripts/testdata/reject/const_overflow.agn" "constant 'N': 300 does not fit in u8"
expect_reject array_size_not_const "scripts/testdata/reject/array_size_not_const.agn" "array size must be a positive integer constant, got 'n'"
expect_reject match_not_exhaustive "scripts/testdata/reject/match_not_exhaustive.agn" "match is not exhaustive, missing Color.Green"
expect_reject match_duplicate "scripts/testdata/reject/match_duplicate.agn" "duplicate match pattern"
expect_reject enum_to_int "scripts/testdata/reject/enum_to_int.agn" "declared as i64, initialized with Color (convert explicitly with 'as i64')"
expect_reject int_to_enum "scripts/testdata/reject/int_to_enum.agn" "expected Color, got i64"
expect_reject enum_unknown_variant "scripts/testdata/reject/enum_unknown_variant.agn" "enum 'Color' has no variant 'Gren' (did you mean 'Green'?)"
expect_reject infer_conflict "scripts/testdata/reject/infer_conflict.agn" "conflicting types for 'T': i64 and string"
expect_reject infer_unbound "scripts/testdata/reject/infer_unbound.agn" "cannot infer type argument 'T' of 'get'"
expect_reject slice_len_assign "scripts/testdata/reject/slice_len_assign.agn" "field assignment requires a struct type, got []i64"
expect_reject out_of_scope "scripts/testdata/reject/out_of_scope.agn" "variable 'inner' not declared"
expect_reject readonly_assign "scripts/testdata/reject/readonly_assign.agn" "cannot assign to 'x': it is a read-only parameter"
expect_reject readonly_method "scripts/testdata/reject/readonly_method.agn" "cannot call a 'mut' method on 'c': it is a read-only parameter"
expect_reject readonly_slice "scripts/testdata/reject/readonly_slice.agn" "cannot modify 's': it is a read-only parameter"
expect_reject missing_mut "scripts/testdata/reject/missing_mut.agn" "argument 0 of 'bump' is modified by the call, write 'mut' before the argument"
expect_reject missing_own "scripts/testdata/reject/missing_own.agn" "argument 0 of 'keep' takes ownership, write 'own' before the argument"
expect_reject extra_mut "scripts/testdata/reject/extra_mut.agn" "argument 0 of 'show' is read-only, remove 'mut' or 'own'"
expect_reject use_after_move "scripts/testdata/reject/use_after_move.agn" "use of moved value 'a'"
expect_reject move_in_branch "scripts/testdata/reject/move_in_branch.agn" "use of moved value 'a'"
expect_reject move_in_loop "scripts/testdata/reject/move_in_loop.agn" "'a' is moved inside a loop"
expect_reject move_in_match "scripts/testdata/reject/move_in_match.agn" "use of moved value 'a'"
expect_reject move_field "scripts/testdata/reject/move_field.agn" "cannot move a field out of its owner"
expect_reject move_borrowed "scripts/testdata/reject/move_borrowed.agn" "cannot move 's': the function does not own this parameter"
expect_reject excl_same "scripts/testdata/reject/excl_same.agn" "conflicting access: 'p.x' and 'p.x'"
expect_reject excl_elements "scripts/testdata/reject/excl_elements.agn" "conflicting access: 'arr[]' and 'arr[]'"
expect_reject excl_part "scripts/testdata/reject/excl_part.agn" "conflicting access: 'p' and 'p.name'"
expect_reject excl_move "scripts/testdata/reject/excl_move.agn" "conflicting access: 's' and 's'"
expect_reject excl_closure "scripts/testdata/reject/excl_closure.agn" "conflicting access: 'p' and 'p'"
expect_reject slice_local "scripts/testdata/reject/slice_local.agn" "cannot be stored in a variable"
expect_reject slice_field "scripts/testdata/reject/slice_field.agn" "cannot be stored in a struct field"
expect_reject slice_return "scripts/testdata/reject/slice_return.agn" "cannot be returned"
expect_reject slice_own "scripts/testdata/reject/slice_own.agn" "a slice parameter cannot be 'own'"
expect_reject slice_address "scripts/testdata/reject/slice_address.agn" "cannot take the address of a slice"
expect_reject slice_missing_mut "scripts/testdata/reject/slice_missing_mut.agn" "write 'mut' before the argument"
expect_reject closure_moves_capture "scripts/testdata/reject/closure_moves_capture.agn" "use of moved value 's'"
expect_reject closure_escapes "scripts/testdata/reject/closure_escapes.agn" "cannot move 'f': the function does not own this parameter"
expect_reject closure_captures_slice "scripts/testdata/reject/closure_captures_slice.agn" "cannot capture slice 's'"
expect_reject closure_captures_borrow "scripts/testdata/reject/closure_captures_borrow.agn" "cannot move 's': the function does not own this parameter"
expect_reject unsafe_read "scripts/testdata/reject/unsafe_read.agn" "reading through a raw pointer requires an unsafe block"
expect_reject unsafe_write "scripts/testdata/reject/unsafe_write.agn" "writing through a raw pointer requires an unsafe block"
expect_reject unsafe_cast "scripts/testdata/reject/unsafe_cast.agn" "casting u64 to *i64 requires an unsafe block"
expect_reject unsafe_slice "scripts/testdata/reject/unsafe_slice.agn" "building a slice from a raw pointer requires an unsafe block"
expect_reject unsafe_call "scripts/testdata/reject/unsafe_call.agn" "calling unsafe function 'danger' requires an unsafe block"
expect_reject unsafe_value "scripts/testdata/reject/unsafe_value.agn" "unsafe function 'danger' cannot be used as a value"
expect_reject unsafe_implicit_string "scripts/testdata/reject/unsafe_implicit_string.agn" "type mismatch in variable 's'"
expect_reject unsafe_deref_move "scripts/testdata/reject/unsafe_deref_move.agn" "cannot move a value out through a raw pointer"
expect_reject unsafe_keeps_moves "scripts/testdata/reject/unsafe_keeps_moves.agn" "use of moved value 'a'"

expect_reject box_move_value "scripts/testdata/reject/box_move_value.agn" "cannot move a field out of its owner"
expect_reject box_use_after_move "scripts/testdata/reject/box_use_after_move.agn" "use of moved value 's'"
expect_reject box_mode "scripts/testdata/reject/box_mode.agn" "the value passed to 'box' takes no 'mut' or 'own'"
expect_reject box_type "scripts/testdata/reject/box_type.agn" "declared as Box<string>"
expect_reject box_readonly "scripts/testdata/reject/box_readonly.agn" "cannot modify 'b'"
expect_reject box_self_assign "scripts/testdata/reject/box_self_assign.agn" "use of moved value 'n'"
expect_reject box_exclusive "scripts/testdata/reject/box_exclusive.agn" "conflicting access"
expect_reject box_field "scripts/testdata/reject/box_field.agn" "a Box has only the 'value' and 'isEmpty' fields"
expect_reject const_index "scripts/testdata/reject/const_index.agn" "index 4 is out of range for an array of size 4"
expect_reject const_division "scripts/testdata/reject/const_division.agn" "division by zero"
expect_reject missing_return "scripts/testdata/reject/missing_return.agn" "'f' must return a value of type i64 on every path"
expect_reject literal_missing_return "scripts/testdata/reject/literal_missing_return.agn" "a function literal must return a value"
expect_reject duplicate_variable "scripts/testdata/reject/duplicate_variable.agn" "'x' is already declared in this block"
expect_reject duplicate_param "scripts/testdata/reject/duplicate_param.agn" "'a' is already declared in this block"
expect_reject duplicate_function "scripts/testdata/reject/duplicate_function.agn" "function 'f' is declared more than once"
expect_reject duplicate_literal_field "scripts/testdata/reject/duplicate_literal_field.agn" "field 'v' is given more than once"
expect_reject struct_compare "scripts/testdata/reject/struct_compare.agn" "values of type P cannot be compared"
expect_reject bool_order "scripts/testdata/reject/bool_order.agn" "values of type bool cannot be ordered"
expect_reject template_struct "scripts/testdata/reject/template_struct.agn" "cannot be put into a string"
expect_reject main_signature "scripts/testdata/reject/main_signature.agn" "'main' takes no parameters"
expect_reject builtin_type_name "scripts/testdata/reject/builtin_type_name.agn" "'int' is a built-in type name"
expect_reject no_main "scripts/testdata/reject/no_main.agn" "has no 'main' function"
expect_reject print_float "scripts/testdata/reject/print_float.agn" "use stdio.PrintlnFloat"
expect_reject string_plus "scripts/testdata/reject/string_plus.agn" "use '++' to join strings"
expect_reject missing_import "scripts/testdata/reject/missing_import.agn" 'add: import "math"'
expect_reject unclosed_string "scripts/testdata/reject/unclosed_string.agn" "this string is never closed"
expect_reject unclosed_comment "scripts/testdata/reject/unclosed_comment.agn" "this comment is never closed"
expect_reject unclosed_block "scripts/testdata/reject/unclosed_block.agn" "this block is never closed with '}'"
expect_reject unknown_escape "scripts/testdata/reject/unknown_escape.agn" "unknown escape '\\q'"
expect_reject big_literal "scripts/testdata/reject/big_literal.agn" "integer literal is too large"
expect_reject bad_number "scripts/testdata/reject/bad_number.agn" "invalid number"
expect_reject char_literal "scripts/testdata/reject/char_literal.agn" "invalid character literal"
expect_reject semicolon "scripts/testdata/reject/semicolon.agn" "';' is not used"
expect_reject short_declaration "scripts/testdata/reject/short_declaration.agn" "write 'var name = value'"
expect_reject increment "scripts/testdata/reject/increment.agn" "to add one write 'i += 1'"
expect_reject decrement "scripts/testdata/reject/decrement.agn" "write 'i -= 1'"
expect_reject unused_expression "scripts/testdata/reject/unused_expression.agn" "this expression does nothing"
expect_reject concat_number "scripts/testdata/reject/concat_number.agn" "'++' joins strings, got i64"
expect_reject assign_call "scripts/testdata/reject/assign_call.agn" "this expression cannot be assigned to"
expect_reject compound_call_index "scripts/testdata/reject/compound_call_index.agn" "the left side of a compound assignment"
expect_reject array_literal "scripts/testdata/reject/array_literal.agn" "declared as [2]i64, initialized with [3]i64"
expect_reject array_param "scripts/testdata/reject/array_param.agn" "expected [3]i64, got [2]i64"
expect_reject c_style_for "scripts/testdata/reject/c_style_for.agn" "'for' takes only a condition"
expect_reject template_unclosed "scripts/testdata/reject/template_unclosed.agn" "'\$(' in this string is never closed"
expect_reject template_expression "scripts/testdata/reject/template_expression.agn" "in '\$(1 + )': expected an expression"
expect_reject chain_readonly "scripts/testdata/reject/chain_readonly.agn" "cannot call a 'mut' method on 'o'"
expect_reject chain_exclusive "scripts/testdata/reject/chain_exclusive.agn" "conflicting access"
expect_reject chain_move "scripts/testdata/reject/chain_move.agn" "cannot move a field out of its owner"
expect_fatal string_oob "scripts/testdata/string_oob_test.agn" "fatal error: index out of range" 2
expect_fatal stack_overflow "scripts/testdata/stack_overflow_test.agn" "fatal error: stack overflow (is a recursion too deep?)" 2
expect_fatal memory_fault "scripts/testdata/memory_fault_test.agn" "fatal error: invalid memory access" 2
expect_reject string_write "scripts/testdata/reject/string_write.agn" "strings cannot be modified"
expect_reject spaced_compound "scripts/testdata/reject/spaced_compound.agn" "expected an expression"
expect_reject array_moved_twice "scripts/testdata/reject/array_moved_twice.agn" "use of moved value 's'"
expect_reject array_mixed "scripts/testdata/reject/array_mixed.agn" "array literal mixes string and i64"
expect_reject array_empty "scripts/testdata/reject/array_empty.agn" "an array literal needs at least one element"
expect_reject array_move_element "scripts/testdata/reject/array_move_element.agn" "cannot move an element out of its owner"
expect_reject array_temporary "scripts/testdata/reject/array_temporary.agn" "cannot assign to an element of a temporary value"
expect_reject array_too_large "scripts/testdata/reject/array_too_large.agn" "is too large to copy"
expect_reject array_field_exclusive "scripts/testdata/reject/array_field_exclusive.agn" "conflicting access"
expect_reject array_zero_size "scripts/testdata/reject/array_zero_size.agn" "array size must be a positive integer constant"
expect_fatal map_missing_key "scripts/testdata/map_missing_key_test.agn" "fatal error: key not found in a Map" 2
expect_reject map_key_type "scripts/testdata/reject/map_key_type.agn" "a Map key must be an integer, a bool, a string, or an enum without data, not f64"
expect_reject map_type_arguments "scripts/testdata/reject/map_type_arguments.agn" "a Map takes two types"
expect_reject map_wrong_key "scripts/testdata/reject/map_wrong_key.agn" "the Map key has type string, got i64"
expect_reject map_method "scripts/testdata/reject/map_method.agn" "a Map has no method 'push'"
expect_reject map_moved_key "scripts/testdata/reject/map_moved_key.agn" "use of moved value 'k'"
expect_reject map_move_element "scripts/testdata/reject/map_move_element.agn" "cannot move an element out of its owner"
expect_reject map_readonly "scripts/testdata/reject/map_readonly.agn" "cannot modify 'm'"
expect_reject map_read_and_modify "scripts/testdata/reject/map_read_and_modify.agn" "conflicting access"
expect_reject map_key_modifies "scripts/testdata/reject/map_key_modifies.agn" "the index modifies the container being indexed"
expect_reject map_match_frozen "scripts/testdata/reject/map_match_frozen.agn" "while a match arm borrows its data"
expect_reject map_temporary "scripts/testdata/reject/map_temporary.agn" "'clear' needs a Map stored in a variable"
expect_reject map_clone_strings "scripts/testdata/reject/map_clone_strings.agn" "cannot clone a value of type Map<i64,string>"
expect_fatal vec_pop_empty "scripts/testdata/vec_pop_empty_test.agn" "fatal error: pop from an empty Vec" 2
expect_fatal vec_oob "scripts/testdata/vec_oob_test.agn" "fatal error: index out of range" 2
expect_reject vec_read_and_modify "scripts/testdata/reject/vec_read_and_modify.agn" "conflicting access"
expect_reject vec_receiver_grow "scripts/testdata/reject/vec_receiver_grow.agn" "conflicting access"
expect_reject vec_template_modify "scripts/testdata/reject/vec_template_modify.agn" "conflicting access"
expect_reject vec_string_index_modify "scripts/testdata/reject/vec_string_index_modify.agn" "the index modifies the container being indexed"
expect_reject vec_swap_modify "scripts/testdata/reject/vec_swap_modify.agn" "the index modifies the container being indexed"
expect_reject vec_readonly "scripts/testdata/reject/vec_readonly.agn" "cannot modify 'v'"
expect_reject vec_temporary "scripts/testdata/reject/vec_temporary.agn" "'push' needs a Vec stored in a variable"
expect_reject vec_move_element "scripts/testdata/reject/vec_move_element.agn" "cannot move an element out of its owner"
expect_reject vec_use_after_move "scripts/testdata/reject/vec_use_after_move.agn" "use of moved value 'v'"
expect_reject vec_wrong_type "scripts/testdata/reject/vec_wrong_type.agn" "'push' expects a value of type string, got i64"
expect_reject vec_method "scripts/testdata/reject/vec_method.agn" "a Vec has no method 'add'"
expect_reject enum_clone_box "scripts/testdata/reject/enum_clone_box.agn" "cannot clone 'Tree' yet: its data has type Box<Tree>"
expect_reject vec_clone_strings "scripts/testdata/reject/vec_clone_strings.agn" "cannot clone a value of type Vec<string>"
expect_reject enum_borrow_assign "scripts/testdata/reject/enum_borrow_assign.agn" "cannot assign to 'm' while a match arm borrows its data"
expect_reject enum_borrow_move "scripts/testdata/reject/enum_borrow_move.agn" "cannot move 'm' while a match arm borrows its data"
expect_reject enum_borrow_replace "scripts/testdata/reject/enum_borrow_replace.agn" "cannot modify 'm' while a match arm borrows its data"
expect_reject enum_binding_move "scripts/testdata/reject/enum_binding_move.agn" "a match binding only borrows"
expect_reject enum_binding_assign "scripts/testdata/reject/enum_binding_assign.agn" "use 'match own' to take the data"
expect_reject enum_use_after_match_own "scripts/testdata/reject/enum_use_after_match_own.agn" "use of moved value 'm'"
expect_reject enum_missing_arm "scripts/testdata/reject/enum_missing_arm.agn" "match is not exhaustive, missing Msg.Empty"
expect_reject enum_pattern_count "scripts/testdata/reject/enum_pattern_count.agn" "variant 'Msg.Text' has 1 value(s), the pattern names 2"
expect_reject enum_argument_count "scripts/testdata/reject/enum_argument_count.agn" "variant 'Msg.Text' takes 1 value(s), got 0"
expect_reject enum_argument_type "scripts/testdata/reject/enum_argument_type.agn" "variant 'Msg.Text' expects string, got i64"
expect_reject enum_data_compare "scripts/testdata/reject/enum_data_compare.agn" "cannot be compared with '==' or '!='"
expect_reject enum_field_access "scripts/testdata/reject/enum_field_access.agn" "'Msg' is an enum, use 'match' to get its data"
expect_reject enum_struct_literal "scripts/testdata/reject/enum_struct_literal.agn" "'Msg' is an enum, create it as 'Msg.Text'"
expect_reject enum_contains_itself "scripts/testdata/reject/enum_contains_itself.agn" "enum 'List' contains itself by value (use a Box)"
expect_reject enum_generic "scripts/testdata/reject/enum_generic.agn" "generic enums are not supported"
expect_reject match_own_int "scripts/testdata/reject/match_own_int.agn" "'match own' needs an enum with data"
expect_reject module_private_function "scripts/testdata/reject/module_private_function.agn" "'helper' in module 'lib' is private"
expect_reject module_private_constant "scripts/testdata/reject/module_private_constant.agn" "'secret' in module 'lib' is private"
expect_reject module_private_type "scripts/testdata/reject/module_private_type.agn" "'Hidden' in module 'lib' is private"
expect_reject module_private_literal "scripts/testdata/reject/module_private_literal.agn" "'Hidden' in module 'lib' is private"
expect_reject module_private_enum "scripts/testdata/reject/module_private_enum.agn" "'Mode' in module 'lib' is private"
expect_reject module_private_method "scripts/testdata/reject/module_private_method.agn" "method 'private' of 'lib.Visible' is private"
expect_reject module_unqualified_type "scripts/testdata/reject/module_unqualified_type.agn" "unknown type 'Visible'"
expect_reject module_unqualified_call "scripts/testdata/reject/module_unqualified_call.agn" "function 'Get' not declared"
expect_reject module_transitive_constant "scripts/testdata/reject/module_transitive_constant.agn" "module 'lib' is not imported"
expect_reject module_transitive_type "scripts/testdata/reject/module_transitive_type.agn" "'lib' is not an imported module"
expect_reject module_foreign_method "scripts/testdata/reject/module_foreign_method.agn" "a method must be declared in the module of its type"
expect_reject module_alias_clash "scripts/testdata/reject/module_alias_clash.agn" "two imports are named 'lib'"
expect_reject module_package_name "scripts/testdata/reject/module_package_name.agn" "files in this folder must declare 'package wrong'"
expect_reject module_shadows_stdlib "scripts/testdata/reject/module_shadows_stdlib.agn" "both in the project and in the standard library"
expect_reject module_single_file "scripts/testdata/reject/module_single_file.agn" "a module is a folder"
expect_reject module_path_escape "scripts/testdata/reject/module_path_escape.agn" "is not a module path"
expect_reject module_unknown_function "scripts/testdata/reject/module_unknown_function.agn" "module 'lib' has no function 'Gett'"
expect_reject module_unknown_constant "scripts/testdata/reject/module_unknown_constant.agn" "module 'lib' has no constant 'Opem'"
expect_reject module_unknown_type "scripts/testdata/reject/module_unknown_type.agn" "module 'lib' has no type 'Visibl'"
expect_reject module_uses_main "scripts/testdata/reject/module_uses_main.agn" "type 'Mine' is not declared in module 'leak'"

AGNOSTIC_PATH="$(cd "$(dirname "$AGNOSTIC")" && pwd)/agnostic"

expect_project() {
    name=$1
    directory=$2
    backend=$3
    expected_code=$4
    expected_stdout=$5
    actual_code=0
    actual_stdout="$(cd "$directory" && ulimit -v 1048576 && "$AGNOSTIC_PATH" run --backend="$backend" -- one two 2>&1)" \
        || actual_code=$?
    if [ "$actual_code" != "$expected_code" ] || [ "$actual_stdout" != "$expected_stdout" ]; then
        echo "FAIL: $name (project, $backend) exit $actual_code"
        echo "  expected: $expected_stdout"
        echo "  actual:   $actual_stdout"
        fail=1
        return
    fi
    echo "PASS: $name (project, $backend)"
}

expect_manifest_error() {
    directory="$WORK_DIR/manifest_$1"
    mkdir -p "$directory"
    printf '%b' "$2" > "$directory/agnostic.toml"
    printf 'package main\n\nfunc main() {\n}\n' > "$directory/main.agn"
    if output="$(cd "$directory" && "$AGNOSTIC_PATH" build 2>&1)"; then
        echo "FAIL: $1 (manifest) was accepted"
        fail=1
        return
    fi
    case "$output" in
        *"$3"*) echo "PASS: $1 (manifest)" ;;
        *)
            echo "FAIL: $1 (manifest) error message mismatch"
            echo "  expected: $3"
            echo "  actual:   $output"
            fail=1
            ;;
    esac
}

project_output="$(printf '146\n42\nhelper\none\ntwo')"
for backend in llvm gcc; do
    expect_project basic scripts/testdata/projects/basic/app "$backend" 3 "$project_output"
done

HEAD_TOML='[package]\nname = "app"\nversion = "0.1.0"\n'
expect_manifest_error missing_package '[dependencies]\n' 'missing the [package] table'
expect_manifest_error missing_version '[package]\nname = "app"\n' "missing 'version' in [package]"
expect_manifest_error bad_version '[package]\nname = "app"\nversion = "1.0"\n' "is not of the form 1.2.3"
expect_manifest_error bad_name '[package]\nname = "my-app"\nversion = "1.0.0"\n' "may contain only letters"
expect_manifest_error unknown_key "$HEAD_TOML"'licence = "x"\n' "agnostic.toml:4: unknown key 'licence'"
expect_manifest_error duplicate_key "$HEAD_TOML"'name = "b"\n' "key 'name' is set twice"
expect_manifest_error duplicate_table "$HEAD_TOML"'[package]\n' 'a table is defined twice'
expect_manifest_error unterminated '[package]\nname = "app\n' 'agnostic.toml:2: unterminated string'
expect_manifest_error multiline_string '[package]\nname = """app"""\n' 'multi-line strings are not supported'
expect_manifest_error float_value "$HEAD_TOML"'x = 1.5\n' "unsupported value '1.5'"
expect_manifest_error dotted_key "$HEAD_TOML"'a.b = 1\n' 'dotted keys are not supported'
expect_manifest_error trailing_text "$HEAD_TOML"'x = 1 y\n' 'unexpected text at the end of the line'
expect_manifest_error bad_dependency "$HEAD_TOML"'[dependencies]\nx = "1.0.0"\n' "must be a table with 'git' and 'version', or with 'path'"
expect_manifest_error missing_folder "$HEAD_TOML"'[dependencies]\nx = { path = "nowhere" }\n' "no folder"

for backend in llvm gcc; do
    expect_project native scripts/testdata/projects/native/app "$backend" 0 "$(printf -- '-1792535898324117685\nababab\n8366\n42')"
done
extern_output="$(printf 'abcd!\n\n105')"
expect_limited_run extern scripts/testdata/extern/extern_test.agn "$extern_output" llvm 8192
expect_limited_run extern scripts/testdata/extern/extern_test.agn "$extern_output" gcc 8192
expect_windows_run extern scripts/testdata/extern/extern_test.agn "$extern_output"
expect_reject extern_unsafe "scripts/testdata/reject/extern_unsafe.agn" "unsafe"
expect_reject extern_body "scripts/testdata/reject/extern_body.agn" "has no body"
expect_reject extern_mut "scripts/testdata/reject/extern_mut.agn" "cannot be 'mut' or 'own'"
expect_reject extern_struct "scripts/testdata/reject/extern_struct.agn" "takes only numbers"
expect_reject extern_slice "scripts/testdata/reject/extern_slice.agn" "takes only numbers"
expect_reject extern_method "scripts/testdata/reject/extern_method.agn" "a method cannot be 'extern'"
commit_files() {
    [ -d "$1" ] || git init --quiet --bare "$1"
    {
        printf 'commit refs/heads/main\ncommitter test <test@example.invalid> 0 +0000\ndata 0\n'
        if git -C "$1" rev-parse --verify --quiet refs/heads/main >/dev/null; then
            printf 'from refs/heads/main^0\n'
        fi
        printf 'deleteall\n'
        (cd "$2" && find . -type f | sort) | while IFS= read -r file; do
            printf 'M 100644 inline %s\ndata %s\n' "${file#./}" "$(wc -c < "$2/$file" | tr -d ' ')"
            cat "$2/$file"
            printf '\n'
        done
        if [ "${4:-}" = annotated ]; then
            printf 'tag %s\nfrom refs/heads/main\ntagger test <test@example.invalid> 0 +0000\ndata 0\n' "$3"
        else
            printf 'reset refs/tags/%s\nfrom refs/heads/main\n\n' "$3"
        fi
    } | git -C "$1" fast-import --quiet --force
}

REPOS="$WORK_DIR/repos"
mkdir -p "$REPOS"

make_version() {
    source_dir="$WORK_DIR/sources/$1-$2"
    mkdir -p "$source_dir"
    printf '[package]\nname = "%s"\nversion = "%s"\n\n[dependencies]\n%b' "$1" "$2" "$3" > "$source_dir/agnostic.toml"
    printf 'package %s\n\n%b' "$1" "$4" > "$source_dir/$1.agn"
}

for version in 1.0.0:100 1.2.0:120 1.3.0:130 2.0.0:200; do
    make_version base "${version%:*}" '' "pub func V() -> int {\n    return ${version#*:}\n}\n"
    commit_files "$REPOS/base" "$WORK_DIR/sources/base-${version%:*}" "v${version%:*}"
done
make_version mid 1.0.0 "base = { git = \"$REPOS/base\", version = \"1.2.0\" }\n" \
    'import "base"\n\npub func V() -> int {\n    return base.V() + 1\n}\n'
commit_files "$REPOS/mid" "$WORK_DIR/sources/mid-1.0.0" v1.0.0 annotated

expect_command() {
    name=$1
    expected_status=$2
    expected_output=$3
    shift 3
    actual_status=0
    actual_output="$(cd "$GIT_APP" && ulimit -v 4194304 && "$AGNOSTIC_PATH" "$@" 2>&1)" || actual_status=1
    case "$actual_output" in
        *"$expected_output"*) matched=1 ;;
        *) matched=0 ;;
    esac
    if [ "$actual_status" != "$expected_status" ] || [ "$matched" != 1 ]; then
        echo "FAIL: $name (packages) exit $actual_status"
        echo "  expected: $expected_output"
        echo "  actual:   $actual_output"
        fail=1
        return
    fi
    echo "PASS: $name (packages)"
}

expect_state() {
    if (cd "$GIT_APP" && eval "$2"); then
        echo "PASS: $1 (packages)"
    else
        echo "FAIL: $1 (packages): $2"
        fail=1
    fi
}

GIT_APP="$WORK_DIR/gitapp"
mkdir -p "$GIT_APP"
expect_command init 0 "Created program 'app'" init app
expect_command add_version 0 "Added 'base' v1.0.0" add "$REPOS/base@1.0.0"
expect_command add_alias 0 "Added 'm' v1.0.0" add "file://$REPOS/mid/" --as m
printf 'package main\n\nimport "stdio"\nimport "base"\nimport "m"\n\nfunc main() {\n    stdio.Println(base.V())\n    stdio.Println(m.V())\n}\n' \
    > "$GIT_APP/main.agn"
expect_command minimal_version 0 "$(printf '120\n121')" run
expect_state lock_content 'grep -q "^\[\[required\]\]" agnostic.lock && grep -q "version = \"1.2.0\"" agnostic.lock'
expect_command offline_locked 0 'Compilation successful' build --offline --locked
expect_state no_build_folders '[ "$(ls | tr "\n" " ")" = "agnostic.lock agnostic.toml app main.agn " ]'
expect_command clean 0 'Cleared' clean
expect_command offline_empty_cache 1 'is not in the cache' build --offline
expect_command fetch 0 'Downloading' fetch
expect_command update 0 "Updated 'base' v1.0.0 -> v1.3.0" update
expect_command updated_run 0 "$(printf '130\n131')" run
expect_command two_majors 1 'is required in two major versions' add "$REPOS/base@2.0.0" --as other
expect_command missing_tag 1 'has no tag v1.9.0 (it has v1.0.0, v1.2.0, v1.3.0, v2.0.0)' add "$REPOS/base@1.9.0" --as other
expect_state failed_add_restores '! grep -q other agnostic.toml'
expect_command ssh_rejected 1 'unsupported repository address' add git@example.invalid:a/b
expect_command duplicate_name 1 "already has a dependency 'base'" add "$REPOS/base@1.0.0"

cp "$GIT_APP/agnostic.toml" "$WORK_DIR/gitapp.toml"
sed 's/version = "1.3.0"/version = "1.2.0"/' "$WORK_DIR/gitapp.toml" > "$GIT_APP/agnostic.toml"
expect_command locked_mismatch 1 'does not match the manifests' build --locked
cp "$WORK_DIR/gitapp.toml" "$GIT_APP/agnostic.toml"

make_version base 1.3.0 '' 'pub func V() -> int {\n    return 131\n}\n'
commit_files "$REPOS/base" "$WORK_DIR/sources/base-1.3.0" v1.3.0
expect_command moved_tag_cached 0 "$(printf '130\n131')" run
expect_command clean_again 0 'Cleared' clean
expect_command moved_tag 1 'now points to commit' run
expect_command moved_tag_update 0 'warning: tag v1.3.0' update base
expect_command moved_tag_accepted 0 "$(printf '131\n132')" run

printf 'package main\n\nimport "stdio"\nimport "base"\n\nfunc main() {\n    stdio.Println(base.V())\n}\n' > "$GIT_APP/main.agn"
expect_command remove 0 "Removed 'm'" remove m
expect_state lock_pruned '! grep -q mid agnostic.lock'
expect_command remove_unknown 1 "no dependency 'nothing'" remove nothing

mkdir -p "$WORK_DIR/sources/plain"
printf 'x\n' > "$WORK_DIR/sources/plain/README"
commit_files "$REPOS/plain" "$WORK_DIR/sources/plain" v1.0.0
expect_command not_a_package 1 'is not an Agnostic package' add "$REPOS/plain"

make_version escape 1.0.0 'out = { path = "../outside" }\n' ''
mkdir -p "$WORK_DIR/sources/outside"
commit_files "$REPOS/escape" "$WORK_DIR/sources/escape-1.0.0" v1.0.0
expect_command path_escape 1 "dependency 'out'" add "$REPOS/escape"

make_version linked 1.0.0 '' ''
git init --quiet --bare "$REPOS/linked"
{
    printf 'commit refs/heads/main\ncommitter test <test@example.invalid> 0 +0000\ndata 0\n'
    printf 'M 120000 inline link\ndata 11\n/etc/passwd\n'
    printf 'reset refs/tags/v1.0.0\nfrom refs/heads/main\n\n'
} | git -C "$REPOS/linked" fast-import --quiet
expect_command symlink_rejected 1 'symbolic link or submodule' add "$REPOS/linked"

mkdir -p "$GIT_APP/vendor/local"
printf '[package]\nname = "local"\nversion = "0.1.0"\n' > "$GIT_APP/vendor/local/agnostic.toml"
printf 'package local\n\npub func V() -> int {\n    return 5\n}\n' > "$GIT_APP/vendor/local/local.agn"
expect_command add_path 0 "Added 'local'" add --path vendor/local
expect_state path_is_relative 'grep -q "local = { path = \"vendor/local\" }" agnostic.toml'


for backend in llvm gcc; do
    expect_project scripted scripts/testdata/projects/scripted/app "$backend" 0 "$(printf 'note: generating\n114')"
done

make_version scripted 1.0.0 '' 'pub func V() -> int {\n    return 9\n}\n'
printf 'package main\n\nimport "stdio"\n\nfunc main() {\n    stdio.PrintlnStr("agn:file=.:missing.agn")\n}\n' \
    > "$WORK_DIR/sources/scripted-1.0.0/build.agn"
commit_files "$REPOS/scripted" "$WORK_DIR/sources/scripted-1.0.0" v1.0.0
GIT_APP="$WORK_DIR/scriptapp"
mkdir -p "$GIT_APP"
expect_command script_init 0 "Created program 'scriptapp'" init scriptapp
expect_command script_add_does_not_run 0 "Added 'scripted'" add "$REPOS/scripted"
expect_command script_denied 1 "add \"scripted\" to 'allow-build'" build
expect_state script_not_in_lock '! grep -q "build = true" agnostic.lock'
sed 's/^version = "0.1.0"$/&\nallow-build = ["scripted"]/' "$GIT_APP/agnostic.toml" > "$WORK_DIR/scriptapp.toml"
cp "$WORK_DIR/scriptapp.toml" "$GIT_APP/agnostic.toml"
expect_command script_missing_file 1 "did not create the file 'missing.agn'" build
expect_state script_in_lock 'grep -q "^build = true" agnostic.lock'
sed "s/\"scripted\"\]/\"scripted\", \"absent\"]/" "$WORK_DIR/scriptapp.toml" > "$GIT_APP/agnostic.toml"
expect_command script_unknown_permission 1 "'allow-build' names 'absent'" build

expect_reject generic_name "scripts/testdata/reject/generic_name.agn" "(in wrong<string>)"
expect_reject module_alias_name "scripts/testdata/reject/module_alias_name.agn" "module 'short' has no function 'Missing'"
exit $fail
