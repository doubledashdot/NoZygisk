#!/system/bin/sh

MODDIR="${0%/*}"
if [ -z "$MODDIR" ] || [ "$MODDIR" = "$0" ]; then
  MODDIR="/data/adb/modules/rezygisk"
fi

mkdir -p /data/adb/rezygisk
mkdir -p /data/adb/ksu
touch /data/adb/ksu/noz

if [ -f "$MODDIR/module.prop.bak" ]; then
  cp -f "$MODDIR/module.prop.bak" "$MODDIR/module.prop"
else
  cp -f "$MODDIR/module.prop" "$MODDIR/module.prop.bak"
fi

if [ -x "$MODDIR/bin/nozygisk-helper64" ]; then
  "$MODDIR/bin/nozygisk-helper64" init
elif [ -x "$MODDIR/bin/nozygisk-helper32" ]; then
  "$MODDIR/bin/nozygisk-helper32" init
fi
