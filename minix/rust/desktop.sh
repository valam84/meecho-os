#!/bin/sh
# The desktop: the display server and the shell, until the user leaves for
# the console (start menu, or Ctrl-Alt-Backspace).  What they and the
# programs started from there complain of is in the log.
log=/var/log/desktop.log
printf '\033[H\033[J'
/usr/bin/displayd --desktop "$@" 2>$log
printf '\033[H\033[J'
cat $log
