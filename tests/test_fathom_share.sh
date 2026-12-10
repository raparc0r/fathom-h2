#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# Off-device test of fathom-share (the network drive): "on" leaves one mdnsd
# and "off" none, also when an mdnsd is slow to go (ignores TERM), when
# lighttpd went first, and when an mdnsd from before is still about (two were
# found on the H2). lighttpd as www-data, shut in the share's own folder: the
# music and upload folders mounted into it at "on" and let go of at "off"
# (also after a lighttpd that died), what it reads there root's and its
# group's, its configuration naming the user, the folder and paths in it.
# Against a root made here, with stand-ins for lighttpd, mdnsd, pidof, mount,
# umount, chown and start-stop-daemon.
#   sh tests/test_fathom_share.sh    (under dash too, when there is one)
set -u
. "$(dirname "$0")/lib.sh"
S=$R/mnt/sd/fathom/share
RUN=$R/var/run/fathom-share
# (/var/run a link to /run, as on the H2: the kernel names a mount by its real path)
mkdir -p $T/bin $T/st $S/usr/sbin $S/usr/lib/lighttpd $R/mnt/sd/Music $R/mnt/sd/fathom/keys $R/run/fathom-share $R/var $R/proc
ln -s ../run $R/var/run
: > $R/proc/mounts
echo crt > $R/mnt/sd/fathom/keys/drive.crt
echo key > $R/mnt/sd/fathom/keys/drive.key
rooted $SRC/usr/sbin/fathom-share $T/fathom-share -e "s#$R/dev/random#/dev/random#g"   # (the real one, as /dev/null)

# lighttpd: daemonises as the real one does, its pid in the file its
# configuration names
cat > $S/usr/sbin/lighttpd <<X
#!/bin/sh
pf=\$(sed -n 's/^server.pid-file = "\\(.*\\)"/\\1/p' "\$2")
$SLEEP 300 > /dev/null 2>&1 &
echo \$! > "\$pf"
echo \$! >> $T/st/lighttpds
mkdir -p $R/proc/\$!; echo lighttpd > $R/proc/\$!/comm   # (its name, as /proc gives it)
X
# mdnsd: runs until stopped; with st/stubborn it ignores TERM (only KILL ends
# it). st/up.PID says it's up (its trap set): fathom-share starts it in the
# background, and under load it may not be running yet when "on" returns.
# It goes on as a sleep under its own name (mdnsd.bin), the ignored TERM
# kept: not a loop of short sleeps, each forked first as a copy of the
# script, which pidof counted as a second mdnsd until it became the sleep
cat > $S/usr/sbin/mdnsd <<X
#!/bin/sh
[ -f $T/st/stubborn ] && trap '' TERM
: > $T/st/up.\$\$
exec $S/usr/sbin/mdnsd.bin 300
X
ln -s $SLEEP $S/usr/sbin/mdnsd.bin
# pidof: the stand-ins of this test only, by their path (the script, or the
# sleep it became)
cat > $T/bin/pidof <<X
#!/bin/sh
p=\$(pgrep -f "^(/bin/sh )?$S/usr/sbin/\$1(\\.bin)?( |\\\$)" | tr '\n' ' ')
[ -n "\$p" ] || exit 1
echo \$p
X
# mount --bind FROM TO: a line in (rooted) /proc/mounts; umount takes it out
# (a mount that isn't there: an error, as the real one); chown: noted
cat > $T/bin/mount <<X
#!/bin/sh
[ "\$1" = --bind ] || exit 1
echo "\$2 \$(cd "\$(dirname "\$3")" && pwd -P)/\$(basename "\$3") none rw,bind 0 0" >> $R/proc/mounts
X
cat > $T/bin/umount <<X
#!/bin/sh
[ "\$1" = -l ] && shift
m=\$(cd "\$(dirname "\$1")" && pwd -P)/\$(basename "\$1")
grep -q " \$m " $R/proc/mounts || exit 1
grep -v " \$m " $R/proc/mounts > $T/st/m; cat $T/st/m > $R/proc/mounts
echo "\$1" >> $T/st/umounts
X
cat > $T/bin/chown <<X
#!/bin/sh
echo "\$*" >> $T/st/chown
X
# start-stop-daemon -S -c USER -x PROGRAM -- ARGS: the user noted, then it
# becomes the program (as BusyBox's does without -b: the same pid)
cat > $T/bin/start-stop-daemon <<X
#!/bin/sh
u=; x=
while [ \$# -gt 0 ]; do
    case "\$1" in -S) ;; -c) u=\$2; shift ;; -x) x=\$2; shift ;; --) shift; break ;; *) exit 2 ;; esac
    shift
done
echo "\$u" >> $T/st/ssd
exec "\$x" "\$@"
X
chmod +x $S/usr/sbin/lighttpd $S/usr/sbin/mdnsd $T/bin/pidof $T/bin/mount $T/bin/umount $T/bin/chown $T/bin/start-stop-daemon
PATH=$T/bin:$PATH

share() { echo secret | sh $T/fathom-share "$1" $R/mnt/sd/Music 2>> $T/st/err; }   # (the folder named: "${2:-/mnt/sd/Music}" is not rooted)
# "on", then waits for the mdnsd it started to be up (the one in mdnsd.pid:
# nice, then the script, keep the pid fathom-share was given)
on() { share on > $T/st/out; until_ '[ -f "$T/st/up.$(cat $RUN/mdnsd.pid 2>/dev/null)" ]'; }
mdnsds() { set -- $(pidof mdnsd); echo $#; }
lighttpd_alive() { [ -f $RUN/lighttpd.pid ] && kill -0 "$(cat $RUN/lighttpd.pid)" 2>/dev/null; }

REAL=$(cd $RUN && pwd -P)
bound() { grep -q " $REAL/$1 " $R/proc/mounts; }
conf() { grep -qxF "$1" $RUN/lighttpd.conf; }
UPM=$R/mnt/sd/Music/.fathom-uploads
mkdir -p $UPM && : > $UPM/up-x1y2z3 && : > $R/mnt/sd/Music/song.flac   # (an upload a power cut left)
on
check "on: on" '[ "$(cat $T/st/out)" = on ]'
check "on: lighttpd and one mdnsd" 'lighttpd_alive && [ $(mdnsds) = 1 ]'
check "on: the music folder mounted in lighttpd's, and the upload folder" \
    'grep -qx "$R/mnt/sd/Music $REAL/music none rw,bind 0 0" $R/proc/mounts && grep -qx "$R/mnt/sd/fathom/share/upload $REAL/upload none rw,bind 0 0" $R/proc/mounts'
check "on: /dev/null in it too (for a server that goes into the background)" 'grep -qx "/dev/null $REAL/dev/null none rw,bind 0 0" $R/proc/mounts'
check "on: and /dev/random (mbedTLS reads it for every handshake)" 'grep -qx "/dev/random $REAL/dev/random none rw,bind 0 0" $R/proc/mounts'
check "on: lighttpd as www-data, shut in its folder" \
    'conf "server.username = \"www-data\"" && conf "server.groupname = \"www-data\"" && conf "server.chroot = \"$RUN\""'
check "on: the paths it reads in there" \
    'conf "server.document-root = \"/music\"" && conf "ssl.pemfile = \"$R/mnt/sd/fathom/keys/drive.crt\"" && conf "ssl.privkey = \"$R/mnt/sd/fathom/keys/drive.key\"" &&
     conf "server.upload-dirs = (\"/upload\")" && conf "auth.backend.plain.userfile = \"/users\"" &&
     conf "webdav.sqlite-db-name = \"/db/webdav.db\"" && conf "accesslog.filename = \"/access.log\"" && conf "server.errorlog = \"/error.log\""'
check "on: the pid file outside it (written as root, before)" 'conf "server.pid-file = \"$RUN/lighttpd.pid\""'
check "on: the password in, root's and its group's; the key not copied (read from the card, as root)" \
    '[ "$(cat $RUN/users)" = fathom:secret ] && grep -qx "root:www-data $RUN/users" $T/st/chown && [ ! -e $RUN/drive.key ]'
check "on: mdnsd as nobody, its service file readable by it" \
    '[ "$(tail -1 $T/st/ssd)" = nobody:nobody ] && [ "$(ls -l $RUN/mdns.d/webdav.service | cut -c1-10)" = -rw-r--r-- ]'
check "on: the logs and the database's folder its own" 'grep -qx "www-data:www-data $RUN/access.log $RUN/error.log $RUN/db" $T/st/chown'
check "on: the uploads folder in the music folder, emptied" '[ -d $UPM ] && [ -z "$(ls -A $UPM)" ]'
: > $UPM/up-cut123
check "off: off" '[ "$(share off)" = off ]'
check "off: the uploads folder gone, the music beside it kept" '[ ! -e $UPM ] && [ -f $R/mnt/sd/Music/song.flac ]'
# something someone put in the folder (a computer shows it) isn't deleted, at on or off
mkdir -p $UPM/Album && : > $UPM/Album/01.flac && : > $UPM/notes.txt && : > $UPM/up-a1b2c3
on
check "on: only lighttpd's files emptied from it" '[ -f $UPM/Album/01.flac ] && [ -f $UPM/notes.txt ] && [ ! -e $UPM/up-a1b2c3 ]'
: > $UPM/up-cut456
check "off: off" '[ "$(share off)" = off ]'
check "off: lighttpd's file gone, what was put there kept" '[ ! -e $UPM/up-cut456 ] && [ -f $UPM/Album/01.flac ] && [ -f $UPM/notes.txt ]'
rm -r "${UPM:?}"
# a power cut while an upload was renamed into place (marked up-XXXXXX.mv: FAT may
# have it and the song on the same clusters): left alone, at on and at off; a
# mark whose file is gone is deleted; an unmarked one beside it still is
mkdir -p $UPM && : > $UPM/up-mid111 && : > $UPM/up-mid111.mv && : > $UPM/up-old222.mv && : > $UPM/up-cut333
on
check "on: the one caught mid-move kept, with its mark; a stray mark and a cut one gone" \
    '[ -f $UPM/up-mid111 ] && [ -f $UPM/up-mid111.mv ] && [ ! -e $UPM/up-old222.mv ] && [ ! -e $UPM/up-cut333 ]'
check "off: off" '[ "$(share off)" = off ]'
check "off: the one caught mid-move still kept, so the folder too" '[ -f $UPM/up-mid111 ] && [ -f $UPM/up-mid111.mv ]'
check "on and off: each said so in the log" '[ "$(grep -c "left up-mid111: it was being moved" $T/st/err)" = 2 ]'
: > $T/st/err                                    # (said on purpose: not for the last check)
rm -r "${UPM:?}"
check "off: no mdnsd, no lighttpd" '[ $(mdnsds) = 0 ] && ! lighttpd_alive'
check "off: all four let go of, the password gone" '! bound music && ! bound upload && ! bound dev/null && ! bound dev/random && [ ! -e $RUN/users ]'
check "off: the music folder itself untouched" '[ -d $R/mnt/sd/Music ]'

# lighttpd died with the folders mounted: "on" lets go of them first (not
# mounted twice), and "off" lets go of them without a lighttpd
on
kill "$(cat $RUN/lighttpd.pid)"
until_ '! lighttpd_alive'
: > $T/st/umounts
on
check "lighttpd died, on again: the old mounts let go of, mounted once" \
    '[ "$(lines $T/st/umounts)" = "$RUN/music $RUN/upload $RUN/dev/null $RUN/dev/random" ] && [ $(grep -c " $REAL/music " $R/proc/mounts) = 1 ]'
kill "$(cat $RUN/lighttpd.pid)"
until_ '! lighttpd_alive'
share off > /dev/null
check "lighttpd died, off: let go of all the same" '! bound music && ! bound upload && ! bound dev/null && ! bound dev/random'

# lighttpd died other than by "off" (its pid file left: it can't remove it from
# its folder), and its number is another process's now: not taken for it, and
# "off" leaves that process alone
$SLEEP 300 > /dev/null 2>&1 &
other=$!
mkdir -p $R/proc/$other; echo sleep > $R/proc/$other/comm
echo $other > $RUN/lighttpd.pid
check "a pid file left, its number another process's: off" '[ "$(share status)" = off ]'
share off > /dev/null
check "...and off doesn't kill that process" 'kill -0 $other 2>/dev/null'
kill $other 2>/dev/null

touch $T/st/stubborn
on
check "an mdnsd that ignores TERM: started" '[ $(mdnsds) = 1 ]'
share off > /dev/null
check "an mdnsd that ignores TERM: gone after off" '[ $(mdnsds) = 0 ]'
rm $T/st/stubborn

on
kill "$(cat $RUN/lighttpd.pid)"
until_ '! lighttpd_alive'
on
check "lighttpd gone, on again: still one mdnsd" '[ $(mdnsds) = 1 ]'

# one from before whose pid file is gone (as after the H2's two)
rm -f $RUN/mdnsd.pid
kill "$(cat $RUN/lighttpd.pid)"
until_ '! lighttpd_alive'
on
check "an mdnsd with no pid file, on again: one mdnsd" '[ $(mdnsds) = 1 ]'
share off > /dev/null
check "and off: none" '[ $(mdnsds) = 0 ]'

# The card nearly full (device/share.c, share_room.h): started with what takes
# room refused, by mod_webdav's read-only switch for those methods alone
readonly_for() { grep -qx "\$HTTP\[\"request-method\"\] == \"$1\" { webdav.is-readonly = \"enable\" }" $RUN/lighttpd.conf; }
check "on: uploads taken" '! grep -q "is-readonly = \"enable\"" $RUN/lighttpd.conf'
share off > /dev/null
echo secret | sh $T/fathom-share on $R/mnt/sd/Music full > $T/st/out 2>> $T/st/err
until_ '[ -f "$T/st/up.$(cat $RUN/mdnsd.pid 2>/dev/null)" ]'
check "on, full: on" '[ "$(cat $T/st/out)" = on ] && lighttpd_alive'
check "on, full: uploads, copies and new folders refused" 'readonly_for PUT && readonly_for COPY && readonly_for MKCOL'
check "on, full: nothing else (reading, renaming, deleting)" '[ $(grep -c "is-readonly = \"enable\"" $RUN/lighttpd.conf) = 3 ] && grep -q "^webdav.is-readonly = \"disable\"" $RUN/lighttpd.conf'
share off > /dev/null
on
check "on again with room: uploads taken" '! grep -q "is-readonly = \"enable\"" $RUN/lighttpd.conf'
share off > /dev/null

check "off when off: off" '[ "$(share off)" = off ]'
check "nothing said on stderr" '[ ! -s $T/st/err ]'

p=$(pidof mdnsd) && kill -9 $p
kill $(cat $T/st/lighttpds) 2>/dev/null
rm -rf "${T:?}"
finish
