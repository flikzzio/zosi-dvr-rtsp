#!/bin/sh
# Cross-compiles both pieces with Zig. Usage: ZIG="python -m ziglang" ./build.sh
set -e
ZIG="${ZIG:-zig}"; mkdir -p out
T="-target arm-linux-musleabi -mcpu=cortex_a7 -mfloat-abi=soft -marm -Os -Wall -Wextra"
echo "" > out/stub.c
$ZIG cc $T -shared -nostdlib -fPIC -Wl,-soname,libhi3515r.so -o out/libhi3515r.so out/stub.c
$ZIG cc $T -shared -nostdlib -fPIC -ffreestanding -fno-builtin -fvisibility=hidden -fno-stack-protector \
  -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-sanitize=all -Wl,--hash-style=sysv -Wl,-z,lazy \
  -Wl,-z,norelro -Wl,-soname,libhi3515.so -s -o out/vtap.so vtap.c \
  -Wl,--no-as-needed out/libhi3515r.so
$ZIG cc $T -static -fno-sanitize=all -s -o out/dvrtsp dvrtsp.c
rm -f out/stub.c out/libhi3515r.so
ls -l out
