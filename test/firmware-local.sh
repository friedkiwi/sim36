#!/bin/sh
# The IPL ROS files from a local copy of the bitsavers media, with
# downloads off.
#
# SIM36_FIRMWARE_MEDIA  a folder holding any of the bitsavers files under
#                       their own names: 8264791.bin, 92X7338.bin,
#                       S36-5.25.zip (subfolders are searched).  Unset or
#                       empty: the gate is skipped (77).  The files are IBM
#                       code and never part of the repository.
#
# For each file found, `firmware extract` puts the intact ROS file into a
# fresh current folder (from S36-5.25.zip: PCCODE1.IMD -> FAT12 ->
# S36ROS.CSP), `firmware status` must report the bitsavers SHA-256, and
# `firmware load` must give the model's word count.  Before that, a
# `firmware load` from the command file, with nothing there, must fail
# naming the file without asking anything or writing anything.
set -u
SIM36=${SIM36:-build/linux/sim36}
MEDIA=${SIM36_FIRMWARE_MEDIA:-}
if [ -z "$MEDIA" ] || [ ! -d "$MEDIA" ]; then
    echo "SKIP: set SIM36_FIRMWARE_MEDIA to a folder holding 8264791.bin, 92X7338.bin or S36-5.25.zip"
    exit 77
fi
if [ ! -x "$SIM36" ]; then
    echo "SKIP: no sim36 executable at $SIM36 (set SIM36)"
    exit 77
fi
case $SIM36 in /*) ;; *) SIM36=$(pwd)/$SIM36 ;; esac
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/here" "$TMP/cache"
printf 'set terminal multiplex off\nset autoinstall cache "%s"\n' "$TMP/cache" > "$TMP/start.sim"

find_media() { find -L "$MEDIA" -maxdepth 4 -type f -name "$1" | head -n 1; }

# Nothing there, no terminal: an error naming the file, and nothing written.
printf 'firmware load 5364\n' > "$TMP/missing.sim"
if (cd "$TMP/here" && "$SIM36" -c "$TMP/start.sim" -s "$TMP/missing.sim" < /dev/null > "$TMP/missing.out" 2>&1); then
    echo "FAIL: firmware load 5364 succeeded with no S36ROS.CSP"; cat "$TMP/missing.out"; exit 1
fi
grep -q "S36ROS.CSP" "$TMP/missing.out" || { echo "FAIL: the error does not name S36ROS.CSP"; cat "$TMP/missing.out"; exit 1; }
if [ -n "$(ls -A "$TMP/here")" ] || [ -d "$TMP/cache/downloads" ]; then
    echo "FAIL: a refused firmware load wrote files"; ls -la "$TMP/here" "$TMP/cache"; exit 1
fi

checked=0
for spec in "5362 8264791.bin 8264791.bin 4096" "5363 92X7338.bin 92X7338.bin 4096" \
            "5364 S36-5.25.zip S36ROS.CSP 5120"; do
    set -- $spec
    model=$1 source=$2 file=$3 words=$4
    path=$(find_media "$source")
    [ -n "$path" ] || { echo "skip $model: no $source under $MEDIA"; continue; }
    printf 'firmware extract %s "%s"\nfirmware status %s\nfirmware load %s\n' "$model" "$path" "$model" "$model" \
        > "$TMP/$model.sim"
    if ! (cd "$TMP/here" && "$SIM36" -c "$TMP/start.sim" -s "$TMP/$model.sim" < /dev/null > "$TMP/$model.out" 2>&1); then
        echo "FAIL: $model"; cat "$TMP/$model.out"; exit 1
    fi
    grep -q "^$model .*SHA-256 matches the bitsavers copy" "$TMP/$model.out" ||
        { echo "FAIL: $model: $file is not the bitsavers copy"; cat "$TMP/$model.out"; exit 1; }
    grep -q "^firmware $model: $words words" "$TMP/$model.out" ||
        { echo "FAIL: $model: not $words words"; cat "$TMP/$model.out"; exit 1; }
    [ -f "$TMP/here/$file" ] || { echo "FAIL: $model: no intact $file in the folder"; exit 1; }
    echo "ok $model: $file from $source, $words words"
    checked=$((checked + 1))
done
if [ "$checked" -eq 0 ]; then
    echo "SKIP: none of the files is under $MEDIA"
    exit 77
fi
echo "firmware-local: $checked model(s) checked"
