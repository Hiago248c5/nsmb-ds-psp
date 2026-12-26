#!/bin/sh
# Open levels one by one from a saved map state: sh tests/levels.sh rom.nds state "names" "keys" last_frame
# Each level leaves its log and pictures in build/lv/<name>. One line per level on the screen.
export ROM="$1"; T="$PWD"; export STATE_LOAD="$(cygpath -m "$PWD")/$2" 
for n in $3; do
    d=build/lv/$n; mkdir -p $d/build; rm -f $d/build/*
    rm -f $d/patch.txt
    echo 3250 > $d/skip.txt
    (cd $d; LEVEL=$n timeout 100 "$T/build/levels.exe" "$1" $5 "$4" > log.txt 2>&1; echo "exit $?" >> log.txt; rm -f build/sound.wav)
    echo "$n $(tail -1 $d/log.txt) $(grep -c DIFFERENT $d/log.txt)diff $(grep -ohE 'STOP.*|FEATURE.*|un(mapped|known)[^(]*|SEED.*|bad .*' $d/log.txt | sed 's/ \[[0-9]*\]//' | sort -u | head -8 | tr '\n' ';')"
done
