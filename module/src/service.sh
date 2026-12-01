#!/system/bin/sh

MODDIR="${0%/*}"
if [ -z "$MODDIR" ] || [ "$MODDIR" = "$0" ]; then
  MODDIR="/data/adb/modules/rezygisk"
fi

if [ -x "$MODDIR/bin/nozygisk-helper64" ]; then
  "$MODDIR/bin/nozygisk-helper64" sync
elif [ -x "$MODDIR/bin/nozygisk-helper32" ]; then
  "$MODDIR/bin/nozygisk-helper32" sync
fi
