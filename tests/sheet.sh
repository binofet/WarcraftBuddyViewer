#!/bin/bash
# sheet.sh OUT.png VIDEO... -- one row a video: pictures at 5, 15, 25, 35 s.
ffmpeg() { nice -n 19 "${FFMPEG:-ffmpeg}" "$@"; }
out=$1; shift; t=$(mktemp -d); n=0
for v in "$@"; do for s in 5 15 25 35; do ffmpeg -v error -nostdin -ss $s -i "$v" -frames:v 1 -vf scale=800:-1 $t/$(printf %03d $n).png; n=$((n+1)); done; done
ffmpeg -v error -nostdin -y -i $t/%03d.png -vf tile=2x$((n/2)) "$out"; rm -r "$t"
