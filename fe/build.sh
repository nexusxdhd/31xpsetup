#!/bin/sh
# Builds fe/XPSETUP.EXE (Win16) with Open Watcom v2 (~/tools/ow2 unless WATCOM is set).
set -e
cd "$(dirname "$0")"
OW=${OW:-$HOME/tools/ow2}
export WATCOM=$(cygpath -w "$OW")
export PATH="$OW/binnt64:$OW/binnt:$PATH"
export INCLUDE="$WATCOM\\h;$WATCOM\\h\\win"
mkdir -p ../out/fe
cd ../out/fe
wcl -q -bt=windows -l=windows -ml -zW -ox -w3 $FEFLAGS -fe=XPSETUP.EXE ../../fe/xpsetup.c
python ../../fe/res98.py ../../mini/W98SETUP.BIN res98 ../../ref98/SETUPX.DLL      # 98 Setup's own icons, from the CD
# XP Setup's own screen, from the XP CD
XP=../../xp/xp-original-tree/I386
[ -f res98/tahoma.ttf ] || /c/Windows/System32/expand.exe "$(cygpath -w $XP/TAHOMA.TT_)" "$(cygpath -w res98)\\tahoma.ttf" > /dev/null
[ -f res98/arialbd.ttf ] || /c/Windows/System32/expand.exe "$(cygpath -w $XP/ARIALBD.TT_)" "$(cygpath -w res98)\\arialbd.ttf" > /dev/null
python ../../fe/resxp.py $XP/SYSTEM32/SMSS.EXE res98/tahoma.ttf res98 xpsetup.rc
python ../../fe/billboards.py $XP/WINNTBBU.DLL res98/tahoma.ttf res98/arialbd.ttf res98/screen.png res98 xpsetup.rc
python ../../fe/insertcd.py $XP/SYSTEM32/SMSS.EXE $XP/TXTSETUP.SIF res98 xpsetup.rc
wrc -q -r -bt=windows xpsetup.rc -fo=xpsetup.res
wrc -q -bt=windows xpsetup.res XPSETUP.EXE
echo "Built out/fe/XPSETUP.EXE"
