#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")"
prod=../../drivers/xp-neptune
display=../../drivers/xp-vbe
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/src/triton9/compat"
for file in build.cmd status.cmd lab.c xptri.c d3d9test.cpp d3d8test.cpp ddrawtest.cpp gltest.cpp wglgears.cpp; do
    perl -pe 's/\r?\n/\r\n/' "$file" > "$work/src/$file"
done
for file in xpnpt.c xpnpt.inf xpnpt_ioctl.h xpnpt_d3d11.h xpnpt_d3d11.c xpd3d9.cpp xpd3d9.def \
    xpd3d8.cpp xpd3d8.def d3d8_min.h xpddraw.cpp xpddraw.def ddraw7_min.h \
    xpopengl32.cpp xpopengl32.def xpicd.def xpgl_icd_table.h; do
    perl -pe 's/\r?\n/\r\n/' "$prod/$file" > "$work/src/$file"
done
for file in vagvbe.c videoprt_min.h vagdisp.c vagdd.c vagregistryhash.h vagnptring.h vagnptring.c vagshaders.h build-display.cmd \
    vagcursor.h vagcursor-miniport.c vagkernelnpt.h vagkernelnpt-miniport.c vagxp-version.rc vagdisplaymode.h \
    vag_triton_bridge.cpp vag_triton_bridge.h triton_kern_compat.h; do
    perl -pe 's/\r?\n/\r\n/' "$display/$file" > "$work/src/$file"
done
for file in tritonDDI9.h tritonDDI9_ff.c tritonDDI9_shader.c tritonDDI9_sm4.h tritonDxbc.c tritonDxbc.h; do
    perl -pe 's/\r?\n/\r\n/' "$prod/triton9/$file" > "$work/src/triton9/$file"
done
for file in stdint.h triton_log.h npt_workaround.h; do
    perl -pe 's/\r?\n/\r\n/' "$prod/triton9/compat/$file" > "$work/src/triton9/compat/$file"
done
out=$(mktemp -d)/xpnpt.iso
hdiutil makehybrid -iso -joliet -default-volume-name XPNPT -o "$out" "$work/src"
echo "$out"
