#!/bin/bash
# usage: renorm.sh TAG: normalise the kept objects again (after a change of norm.py)
S=/tmp/claude-1000/s/410965160970/scratchpad/emitter
ls $S/$1/*.o | xargs -P3 -I{} bash -c 'objdump -d --no-show-raw-insn -C {} | python3 '$S'/norm.py > {}.tmp && mv {}.tmp $(echo {} | sed s/.o$/.asm/)'
