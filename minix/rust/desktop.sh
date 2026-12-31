#!/bin/sh
# The desktop: the display server and the shell, until the user leaves for
# the console (start menu, or Ctrl-Alt-Backspace).  What they and the
# programs started from there complain of is in the log.
log=/var/log/desktop.log
# How large everything was chosen to be; the shell writes it.
size=$HOME/.desktop-scale
if [ -z "$MEECHO_SCALE" ] && [ -r "$size" ]; then
	read -r MEECHO_SCALE <"$size"
	export MEECHO_SCALE
fi
printf '\033[H\033[J'
/usr/bin/displayd --desktop "$@" 2>$log
printf '\033[H\033[J'
cat $log
