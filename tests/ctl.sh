#!/bin/bash
# send commands to the running ctl host and wait until it asks for more input
C=/tmp/claude-1000/s/731285018418/scratchpad/ctl
n0=$(wc -l < $C/log)
printf '%s\n' "$@" > $C/in.tmp; cat $C/in.tmp >&7 2>/dev/null || cat $C/in.tmp > $C/in
