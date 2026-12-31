#!/bin/sh
# The desktop: the display server and the shell, until the user leaves for
# the console (start menu, or Ctrl-Alt-Backspace).  What they and the
# programs started from there complain of is in the log.
log=/var/log/desktop.log
printf '\033[H\033[J'
displayd "$@" 2>$log &
server=$!
shell 2>>$log
wait $server
printf '\033[H\033[J'
cat $log
