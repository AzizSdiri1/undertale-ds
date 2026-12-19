#!/bin/bash
# usage: c.sh "f 30 0" "f 10 512" ...   -> runs them, then takes a screenshot to ctl/s.png and prints new log lines
C=/tmp/claude-1000/s/731285018418/scratchpad/ctl
n0=$(wc -l < $C/log)
k=$(date +%s%N)
printf "%s\n" "$@" | grep -v "^shot\|^room\|^dump" >> $C/hist.txt
{ printf '%s\n' "$@"; echo "room"; echo "shot $C/s$k.ppm"; } > $C/in
for i in $(seq 1 600); do grep -q "shot $C/s$k.ppm" $C/log && break; sleep 0.1; done
python3 -c "from PIL import Image; Image.open('$C/s$k.ppm').resize((640,480),Image.NEAREST).save('$C/s.png')" 2>/dev/null
rm -f $C/s$k.ppm
tail -n +$((n0+1)) $C/log | grep -v "read of unset\|shot " | tail -15
