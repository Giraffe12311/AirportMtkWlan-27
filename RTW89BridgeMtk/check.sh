#!/bin/bash
set -eu
cd "$(dirname "$0")"
D=${TOOLBIN:-/Library/Developer/CommandLineTools/usr/bin}
H=${KERNEL_HEADERS:-../R2/kext-src/MacKernelSDK/Headers}
mkdir -p build
for f in *.cpp; do
"$D/clang++" -target x86_64-apple-macos10.15 -std=c++17 -O2 -mkernel -fapple-kext -fno-rtti -fno-exceptions -nostdinc -isystem "$H" -isystem "$("$D/clang" -print-resource-dir)/include" -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -c "$f" -o "build/${f%.cpp}.o"
done
"$D/nm" build/RTW89Bridge.o build/Module.o > build/compiled.nm
awk '$2 ~ /^[tT]$/ {print $3}' analysis/nm.txt | LC_ALL=C sort > build/expected
awk '$2 ~ /^[tT]$/ {print $3}' build/compiled.nm | LC_ALL=C sort > build/actual
LC_ALL=C comm -23 build/expected build/actual > build/missing
if test -s build/missing; then cat build/missing; exit 1; fi
echo "Matched all $(awk 'END{print NR}' build/expected) original text symbols."
awk '$1=="U" {print $2}' analysis/nm.txt | LC_ALL=C sort -u > build/imports.original
awk '$1=="U" {print $2}' build/compiled.nm | LC_ALL=C sort -u > build/imports.rebuilt
diff -u build/imports.original build/imports.rebuilt
echo "Matched all $(awk 'END{print NR}' build/imports.original) imported symbol names."
