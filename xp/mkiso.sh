#!/bin/sh
# Builds xp/nt31-xp.iso: the vanilla XP CD with the nt31 native host as
# I386\SYSTEM32\SMSS.EXE. Run from Git Bash after build.cmd.
#
#   xp-original-tree/  untouched copy of the XP CD (never written)
#   tree/              hard-linked copy; changed files are unlinked, then replaced
#
# setupdd.sys stays vanilla. The CD's own SMSS.EXE (USETUP) is kept as
# I386\SYSTEM32\USETUP.EXE (its message table is what setupdd shows); Win 3.1 (MINI.CAB
# from the Win98 CD) with the XPSETUP.EXE front end as its shell goes in I386\WIN31.
set -e
cd "$(dirname "$0")"
[ -d tree ] || cp -al xp-original-tree tree

replace() {     # replace <dest> <src>: never write through a hard link
    rm -f "$1"
    cp "$2" "$1"
}

replace tree/I386/SYSTEM32/SMSS.EXE ../out/smss.exe
replace tree/I386/SYSTEM32/USETUP.EXE xp-original-tree/I386/SYSTEM32/SMSS.EXE
rm -rf tree/I386/WIN31
mkdir tree/I386/WIN31
for f in ../mini/*; do
    n=$(basename "$f" | tr a-z A-Z)
    [ -f "$f" ] || continue
    case "$n" in SETUP.EXE|W98SETUP.BIN|SUHELPER.BIN) continue ;; esac   # Win98's setup front end
    cp "$f" "tree/I386/WIN31/$n"
done
# our changes to it: SYSTEM.INI (shell=xpsetup.exe) and the front end itself
cp ../win31/SYSTEM.INI tree/I386/WIN31/SYSTEM.INI
cp ../out/fe/XPSETUP.EXE tree/I386/WIN31/XPSETUP.EXE

# Upgrades started from inside Windows: winnt32 copies the boot files DOSNET.INF lists to
# $WIN_NT$.~BT on the hard disk, the CD's USETUP.EXE as system32\smss.exe. List our host
# there instead, with USETUP under its own name and Win 3.1 beside it in system32 (the one
# folder winnt32 makes). The sources get names of their own: I386 has another USER.EXE.
rm -f tree/I386/NT31*.*
cp ../out/smss.exe tree/I386/NT31HOST.EXE
boot='d1,nt31host.exe,system32\\smss.exe\r\nd1,usetup.exe,system32\\usetup.exe'
for f in tree/I386/WIN31/*; do
    n=$(basename "$f" | tr A-Z a-z)
    cp "$f" "tree/I386/NT31_$(echo "$n" | tr a-z A-Z)"
    boot="$boot\\r\\nd1,nt31_$n,system32\\\\$n"
done
rm -f tree/I386/DOSNET.INF
# only the first such line: it is the one in [FloppyFiles.3]
sed -b "0,/^d1,usetup.exe,system32.smss.exe/s//$boot/" xp-original-tree/I386/DOSNET.INF > tree/I386/DOSNET.INF

# oscdimg fails on long paths, so go through a short drive letter
powershell -NoProfile -Command '
$here = (Get-Location).Path
$d = "W","V","U","T","S" | Where-Object { -not (Test-Path "$($_):\") } | Select-Object -First 1
subst "$($d):" $here
try {
  & "$($d):\oscdimg.exe" -lNT31XP -n -m -h "-b$($d):\XP-BOOT.IMG" "$($d):\tree" "$($d):\nt31-xp.iso" *> "$($d):\oscdimg.log"
  if ($LASTEXITCODE) { Write-Host "oscdimg failed, see xp\oscdimg.log"; exit 1 }
} finally { subst "$($d):" /D }
'
echo "Built xp/nt31-xp.iso"
