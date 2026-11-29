#!/usr/bin/env bash
# Restarts the RP XOSC, then prints whether XIN sees a clock (STATUS.STABLE + COUNT countdown).
cd "$(dirname "$0")/.."
python tools/term.py --secs 1.2 W "40048000\r" "00D1EAA0\r" >/dev/null
python tools/term.py --secs 1.2 W "40048000\r" "00FABAA0\r" >/dev/null
sleep 0.5
python tools/term.py --secs 1.2 W "40048010\r" "00002000\r" >/dev/null
python tools/term.py --secs 1.5 m "40048004\r" | grep -A1 Enter | tail -1 | awk '{print "XIN:", ($4=="00000000" ? "CLOCK PRESENT" : "no clock"), " STATUS=" $1, " COUNT=" $4}'
