#!/bin/bash
# take.sh KIT RUN_FOLDER CHARACTER OUT START SECONDS [more] -- one off-air take from a recording, with the viewer in KIT.
# The replay's own settings (WB_REPLAY_SHARED_DATA, WB_VIEWER_TEMPLATE, WB_REPLAY_FFMPEG_ROOT, WB_XVFB) come from outside.
set -u
: "${WB_PARTY_LINE:?the Party Line checkout}" "${WB_VIEWER_TEMPLATE:?the prepared client copy}"
export WB_REPLAY_KIT=$1; RUN=$2; NAME=$3; OUT=$4; START=$5; SECS=$6; shift 6
mkdir -p "$OUT"
nice -n 19 python3 -B "$WB_PARTY_LINE/dev/replay/replay_take.py" "$RUN" "$NAME" "$OUT" --start "$START" --seconds "$SECS" "$@" 2>&1 | tee "$OUT/replay.log"
