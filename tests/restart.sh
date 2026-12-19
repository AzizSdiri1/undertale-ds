#!/bin/bash
# restart the ctl host and replay the command history (cmds.txt + hist.txt)
C=/tmp/claude-1000/s/731285018418/scratchpad/ctl
pkill -f "build/ut_host out/ut -ctl"; pkill -f "sleep infinity"
rm -f $C/in; mkfifo $C/in; rm -rf /home/reinhard/undertale-ds/out/save
cd /home/reinhard/undertale-ds
(sleep infinity > $C/in &); (./build/ut_host out/ut -ctl < $C/in > $C/log 2>&1 &)
sleep 0.5
cat $C/cmds.txt $C/hist.txt 2>/dev/null | grep -v "^shot\|^room\|^dump\|^prof" > $C/in
