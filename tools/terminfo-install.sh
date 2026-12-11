#!/bin/sh
# Install the most common terminfo entries into DEST (usr/share/terminfo layout, searched by ncurses, vim, less, nano,
# htop, tmux ...). Entries are copied from the build host's terminfo database; any that the host lacks are rebuilt with
# infocmp/tic when those exist. Usage: terminfo-install.sh DEST
set -u
dest=$1
NAMES="linux linux-16color linux-basic vt100 vt102 vt220 vt320 vt52 ansi xterm xterm-color xterm-16color xterm-256color
xterm-basic xterm-r6 xterm-mono xterm-new xterm+256color rxvt rxvt-256color rxvt-unicode rxvt-unicode-256color screen
screen-256color tmux tmux-256color putty putty-256color st st-256color alacritty foot konsole konsole-256color
gnome gnome-256color vte vte-256color cygwin dumb unknown wsvt25 sun"
DIRS="/etc/terminfo /usr/share/terminfo /lib/terminfo /usr/lib/terminfo /usr/share/misc/terminfo"
n=0; miss=""
for t in $NAMES; do
  c=$(printf %s "$t" | cut -c1); got=0
  for d in $DIRS; do
    for f in "$d/$c/$t" "$d/$(printf %02x "'$c")/$t"; do
      if [ -f "$f" ]; then
        mkdir -p "$dest/$c" && cp -L "$f" "$dest/$c/$t" && got=1 && break 2
      fi
    done
  done
  if [ $got = 0 ] && command -v infocmp >/dev/null 2>&1 && command -v tic >/dev/null 2>&1; then
    if infocmp -x "$t" >/tmp/ti.$$ 2>/dev/null && mkdir -p "$dest" && tic -x -o "$dest" /tmp/ti.$$ 2>/dev/null; then got=1; fi
    rm -f /tmp/ti.$$
  fi
  if [ $got = 1 ]; then n=$((n+1)); else miss="$miss $t"; fi
done
# the Linux console entry is mandatory: without it TERM=linux programs (clear, less, vim ...) have no capabilities
if [ ! -f "$dest/l/linux" ]; then echo "terminfo-install: no 'linux' terminfo entry found on the build host (install ncurses-base / ncurses-term)" >&2; exit 1; fi
echo "terminfo: installed $n entries"
