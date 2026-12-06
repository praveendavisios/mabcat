#!/bin/sh
# Host tests (no board needed). Usage: ./run.sh [path/to/aivideo]
set -e
cd "$(dirname "$0")"
out=${TMPDIR:-/tmp}/mabcat_test_mc_proto
cc -std=c11 -Wall -Wextra -Werror -I../../main ../../main/mc_proto.c test_mc_proto.c -o "$out"
"$out"
aec=${TMPDIR:-/tmp}/mabcat_test_mc_aec
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I../../main ../../main/mc_aec.c test_mc_aec.c -lm -o "$aec"
"$aec"
if [ -n "$1" ]; then  # quoted: the aivideo folder may have a space in its name ("ai video")
  python3 check_server_compat.py "$out" "$1/mabixai/backend/api/protocol.py"
else
  python3 check_server_compat.py "$out"
fi
