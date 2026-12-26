#!/bin/sh
# Open every one-player minigame by touch, poke at it and leave log and pictures in build/mg/<name>: sh tests/minigames.sh rom.nds [names]
export ROM="$1"; T="$PWD"
one() {  # name, tab y, icon x, icon y
    d=build/mg/$1; mkdir -p $d/build; echo 1090 > $d/skip.txt
    k="400:T150,131 412:- 700:T123,144 712:- 870:T46,$2 882:- 950:T$3,$4 962:- 1100:P 1200:P 1210:T128,150 1222:- 1300:P 1310:T128,96 1316:T128,80 1322:T140,60 1328:T160,40 1334:- 1420:P 1430:T60,120 1436:T80,110 1442:T110,90 1448:- 1520:P 1530:T200,60 1542:- 1560:T40,60 1572:- 1650:P 1890:P"
    (cd $d; timeout 100 "$T/build/levels.exe" "$ROM" 1900 "$k" > log.txt 2>&1; echo "exit $?" >> log.txt)
    echo "$1 $(tail -1 $d/log.txt) $(grep -c DIFFERENT $d/log.txt)diff $(grep -ohE 'STOP.*|FEATURE.*|un(mapped|known)[^(]*|SEED.*|overflow.*' $d/log.txt | sort -u | head -6 | tr '\n' ';')"
}
list="act1,26,112,72 act2,26,167,72 act3,26,223,72 act4,26,112,128 act5,26,167,128 puz1,74,112,72 puz2,74,167,72 puz3,74,223,72 puz4,74,112,128 puz5,74,167,128 tab1,122,112,95 tab2,122,167,95 tab3,122,223,95 var1,170,112,72 var2,170,167,72 var3,170,223,72 var4,170,112,128 var5,170,167,128"
batch() { for g in $list; do i=$((i+1)); [ $((i % 2)) = $1 ] || continue; case " $names " in "  "|*" ${g%%,*} "*) one $(echo $g | tr , ' ');; esac; done; }
names="$2"; batch 0 & batch 1 & wait
