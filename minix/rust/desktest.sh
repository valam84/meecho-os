#!/bin/sh
# Twenty seconds of the display server with two windows that move, and what
# the frames cost after it: one word to type at a machine that is tried out.
cd /tmp || exit 1
printf '\033[H\033[J'
displayd -v -t 20 2>desktest.d &
sleep 2
windemo -a -t 15 >desktest.w
wait
printf '\033[H\033[J'
cat desktest.w desktest.d
echo "desktest: the end"
