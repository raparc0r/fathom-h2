#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# Off-device test of the start-up scripts around the player, against a root
# made here, with stand-ins for the player, fathom-ssh, fathom-usbdisk, ip,
# udhcpd, pidof and sleep:
#   S40usbnet   a USB network that isn't there doesn't hold the start-up up
#   S90fathom   the player started first and SSH set up beside it; SSH all
#               the same with no player (and the card-out screen), or with
#               autostart off; at stop, the
#               player's exit looked for 10 times a second, and how long it
#               took said (on the card when it was long, or it was killed);
#               its loop only waits for the player (the logs are the
#               player's to cut while it runs), and cuts them at each exit;
#               an update's new player that can't start (fathom/player-new)
#               replaced by the one before, unless it has begun bringing the
#               library up to date; a player killed (the kernel out of
#               memory) has its log kept on the card at once, once
#   sh tests/test_startup.sh           (under dash too, when there is one)
set -u
. "$(dirname "$0")/lib.sh"
mkdir -p $T/bin $T/st $R/usr/lib/fathom $R/usr/sbin
ROOTED="$ROOTED|etc"
rooted $SRC/etc/init.d/S40usbnet $T/S40usbnet
rooted $SRC/etc/init.d/S90fathom $T/S90fathom
rooted $SRC/usr/lib/fathom/card.sh $R/usr/lib/fathom/card.sh

# sleep: counted by how long was asked for; short ones pass at once (really
# 0.05 s each while st/hold is there), long ones (the half minute after a
# player that can't start) stay until they're killed. st/at.S.N (a script) runs after the
# Nth sleep of S seconds. While st/clock is there, the clock (/proc/uptime)
# moves on by what was asked, and each really takes 0.02 s.
cat > $T/bin/sleep <<X
#!/bin/sh
echo "\$1" >> $T/st/sleeps.\$1
case "\$1" in [0-9][0-9]*)
    if [ -f $T/st/minute ]; then rm -f $T/st/minute; exit 0; fi      # (one that passes at once)
    echo \$\$ >> $T/st/long.pids
    exec $SLEEP 30 ;;
esac
n=\$(wc -l < $T/st/sleeps.\$1); n=\$((n + 0))
[ -f $T/st/at.\$1.\$n ] && . $T/st/at.\$1.\$n
if [ -f $T/st/clock ]; then
    awk -v d="\$1" '{ printf "%.2f %s\\n", \$1 + d, \$2 }' $R/proc/uptime > $T/st/uptime && cat $T/st/uptime > $R/proc/uptime
    exec $SLEEP 0.02
fi
[ -f $T/st/hold ] && exec $SLEEP 0.05
exit 0
X
printf '#!/bin/sh\necho "ip $*" >> %s/st/net\n[ -e %s/sys/class/net/usb0 ]\n' $T $R > $T/bin/ip
printf '#!/bin/sh\necho "udhcpd $*" >> %s/st/net\n' $T > $T/bin/udhcpd
# pidof: the stand-in player's, while it runs
cat > $T/bin/pidof <<X
#!/bin/sh
p=\$(cat $T/st/player.pid 2>/dev/null) && kill -0 "\$p" 2>/dev/null && echo "\$p"
X
# start-stop-daemon: noted; what it starts with a pid file (-p FILE: fathom-cardout) stands
# for it, a process whose pid goes in FILE (all of them in st/bg.pids, killed by fresh)
cat > $T/bin/start-stop-daemon <<X
#!/bin/sh
echo "\$*" >> $T/st/daemons
pf=; prev=
for a in "\$@"; do [ "\$prev" = -p ] && pf=\$a; prev=\$a; done
if [ -n "\$pf" ]; then
    $SLEEP 60 < /dev/null > /dev/null 2>&1 &
    echo \$! > "\$pf"; echo \$! >> $T/st/bg.pids
fi
X
printf '#!/bin/sh\necho poweroff >> %s/st/poweroff\n' $T > $T/bin/poweroff
printf '#!/bin/sh\necho sync >> %s/st/syncs\n' $T > $T/bin/sync
chmod +x $T/bin/*
export PATH=$T/bin:$PATH
# fathom-ssh: what it was asked noted, and when it was done; it takes its time while st/ssh.hold is there
cat > $R/usr/sbin/fathom-ssh <<X
#!/bin/sh
echo "\$1" >> $T/st/ssh
while [ -f $T/st/ssh.hold ]; do $SLEEP 0.02; done
echo "ssh: \$1 done" >&2
echo done >> $T/st/ssh
X
printf '#!/bin/sh\necho usbdisk >> %s/st/usbdisk\n' $T > $R/usr/sbin/fathom-usbdisk
chmod +x $R/usr/sbin/*
# The player: runs until st/player.exit says with what it exits, or it's
# told to stop ("player deaf": it doesn't listen to that)
PLAYER=$R/mnt/sd/fathom/bin/fathom-player
player() {
    mkdir -p $R/mnt/sd/fathom/bin
    if [ "${1:-}" = deaf ]; then term="trap '' TERM"; else term="trap 'exit 0' TERM"; fi
    cat > $PLAYER <<X
#!/bin/sh
echo \$\$ > $T/st/player.pid
echo run >> $T/st/player.runs
$term
while [ ! -f $T/st/player.exit ]; do $SLEEP 0.02; done
rc=\$(cat $T/st/player.exit); rm -f $T/st/player.exit
exit \$rc
X
    chmod +x $PLAYER
}

PIDF=$R/var/run/fathom.pid
LOG=$R/tmp/fathom-player.log
STOPLOG=$R/mnt/sd/fathom/player-stop.log
fresh() {
    [ -f $PIDF ] && $SH $T/S90fathom stop > /dev/null 2>&1
    [ -f $T/st/bg.pids ] && kill $(cat $T/st/bg.pids) 2>/dev/null
    rm -rf $R/sys $R/tmp $R/var $R/mnt $R/proc $T/st
    mkdir -p $T/st $R/sys/class/net $R/tmp $R/var/run $R/mnt/sd/fathom $R/proc
    echo "100.00 90.00" > $R/proc/uptime
    echo "$R/dev/mmcblk0p1 $R/mnt/sd vfat rw 0 0" > $R/proc/mounts
}
started() { $SH $T/S90fathom start > $T/st/out 2>&1; until_ '[ -f $T/st/player.pid ]'; p=$(cat $T/st/player.pid); }

for SH in sh dash; do
command -v $SH > /dev/null 2>&1 || continue
echo "-- $SH"

# --- S40usbnet ---
# 1. usb0 there (S30usbgadget made the gadget): set up before the next script, as before
fresh; mkdir $R/sys/class/net/usb0
$SH $T/S40usbnet start
check "usb0 there: set up at once, in order" \
    '[ "$(lines $T/st/net)" = "ip link set usb0 up ip addr add 10.42.0.1/24 dev usb0 udhcpd '$R'/etc/udhcpd.conf" ] && [ -f $R/tmp/udhcpd.leases ]'
check "...without a wait" '[ $(count $T/st/sleeps.0.2) -eq 0 ]'

# 2. usb0 late: the start-up goes on; it's set up when it comes
fresh; touch $T/st/hold; echo "mkdir $R/sys/class/net/usb0" > $T/st/at.0.2.3
$SH $T/S40usbnet start
check "usb0 not there: the start-up isn't held up" '[ ! -f $T/st/net ]'
rm $T/st/hold
until_ '[ $(count $T/st/net) -eq 3 ]'
check "...and it's set up once it comes" '[ $(count $T/st/net) -eq 3 ] && [ $(count $T/st/sleeps.0.2) -eq 3 ]'

# 3. usb0 never: given 10 s, then tried all the same, as before
fresh
$SH $T/S40usbnet start
until_ '[ $(count $T/st/net) -eq 3 ]'
check "usb0 never there: 10 s, then tried as before" '[ $(count $T/st/sleeps.0.2) -eq 50 ] && [ $(count $T/st/net) -eq 3 ]'

# --- S90fathom start ---
# 4. The player there: started without waiting for SSH's setting-up, which runs beside it
fresh; player; touch $T/st/ssh.hold
$SH $T/S90fathom start > $T/st/out 2>&1
until_ '[ -f $T/st/player.runs ] && [ -f $T/st/ssh ]'
check "the player started while fathom-ssh is still at it" '[ $(count $T/st/player.runs) -eq 1 ] && [ "$(lines $T/st/ssh)" = boot ]'
check "its loop's pid kept" 'kill -0 $(cat $PIDF)'
rm $T/st/ssh.hold
until_ '[ $(count $T/st/ssh) -eq 2 ]'
check "fathom-ssh done beside it, what it said in the player's log" '[ "$(lines $T/st/ssh)" = "boot done" ] && grep -q "ssh: boot done" $LOG'
# 5. Started again while it runs (a card put in during the start): nothing more
$SH $T/S90fathom start > $T/st/out 2>&1
$SLEEP 0.1
check "started twice: one player, one call to fathom-ssh" '[ $(count $T/st/player.runs) -eq 1 ] && [ $(count $T/st/ssh) -eq 2 ]'
p=$(cat $T/st/player.pid)
$SH $T/S90fathom stop
check "stop: the player and its loop gone" '! kill -0 $p 2>/dev/null && [ ! -f $PIDF ]'
check "...how long it took said in its log, not on the card" 'grep -q "^fathom-player stopped in 0\.[0-9][0-9] s$" $LOG && [ ! -e $STOPLOG ]'

# 6. No player on the card: SSH all the same, before the script ends
fresh
$SH $T/S90fathom start > $T/st/out 2>&1
check "no player: fathom-ssh run all the same" '[ "$(lines $T/st/ssh)" = "boot done" ] && grep -q "not found" $T/st/out'
check "...and no loop" '[ ! -f $PIDF ] && [ ! -f $T/st/player.runs ]'
check "...and the card-out screen asked for (not the logo for ever), the card marked unusable" \
    'grep -q "fathom-cardout" $T/st/daemons 2>/dev/null && [ -e $R/var/run/fathom-card-out ]'

# 7. Autostart off (development): SSH, no player
fresh; player; touch $R/mnt/sd/fathom/no-autostart
$SH $T/S90fathom start > $T/st/out 2>&1
$SLEEP 0.1
check "autostart off: fathom-ssh run, the player not" '[ "$(lines $T/st/ssh)" = "boot done" ] && grep -q "autostart disabled" $T/st/out && [ ! -f $T/st/player.runs ] && [ ! -f $PIDF ]'
check "...and no card-out screen: the console is what was asked for" '[ ! -f $T/st/daemons ] && [ ! -e $R/var/run/fathom-card-out ]'

# --- S90fathom stop ---
# 8. A player slow to stop (over a second): waited for, and said on the card too
fresh; player deaf; touch $T/st/clock; echo "echo 0 > $T/st/player.exit" > $T/st/at.0.1.12
started
$SH $T/S90fathom stop
check "a slow stop: waited for, looked at every 0.1 s" '! kill -0 $p 2>/dev/null && [ $(count $T/st/sleeps.0.1) -ge 12 ] && [ $(count $T/st/sleeps.0.1) -lt 50 ]'
check "...and said in the log and on the card" 'grep -q "^fathom-player stopped in [1-4]\.[0-9][0-9] s$" $LOG && grep -q " fathom-player stopped in [1-4]\.[0-9][0-9] s$" $STOPLOG'

# 9. A player that doesn't stop: killed after 5 s, and said on the card (whose note stays short)
fresh; player deaf; touch $T/st/clock
started
head -c 9000 /dev/zero | tr '\0' 'x' > $STOPLOG; echo >> $STOPLOG
$SH $T/S90fathom stop
until_ '! kill -0 $p 2>/dev/null'
check "a player that won't stop: killed after 5 s" '! kill -0 $p 2>/dev/null && [ $(count $T/st/sleeps.0.1) -eq 50 ]'
check "...and said in the log" 'grep -q "^fathom-player hadn.t stopped after 5\.00 s: killed$" $LOG'
check "...and on the card, with the day and the hour" 'tail -n 1 $STOPLOG | grep -q "^20[0-9][0-9]-[0-9][0-9]-[0-9][0-9] [0-9:]* fathom-player hadn.t stopped after 5\.00 s: killed$"'
check "the card's note kept short" '[ $(wc -c < $STOPLOG) -le 4096 ] && [ ! -e $STOPLOG.cut ]'

# 10. The card gone (taken out: that's why it stops): nothing written where it was
fresh; player deaf; touch $T/st/clock
started
: > $R/proc/mounts
$SH $T/S90fathom stop
check "killed with the card out: said in the log only" 'grep -q "killed" $LOG && [ ! -e $STOPLOG ]'

# 11. No player running: nothing to do
fresh
$SH $T/S90fathom stop; rc=$?
check "stop with no player: nothing done" '[ $rc -eq 0 ] && [ ! -e $LOG ]'

# --- S90fathom's loop ---
runs() { count $T/st/player.runs; }
exits() { echo "$1" > $T/st/player.exit; until_ "[ \$(runs) -eq $2 ]"; }
# 12. The player gone after a long run (a crash, Reset all settings): started again at once.
# (Its exit is seen at once: the loop only waits for it.)
fresh; player; started
echo "150.00 90.00" > $R/proc/uptime
exits 0 2
check "after a long run: started again, with no wait" '[ $(runs) -eq 2 ] && [ $(count $T/st/sleeps.2) -eq 0 ] && grep -q "^fathom-player exited (0), restarting$" $LOG'
# 13. ...after a short one (it can't start): 2 s first, as before
exits 1 3
check "after a short run: 2 s first" '[ $(runs) -eq 3 ] && [ $(count $T/st/sleeps.2) -eq 1 ] && grep -q "^fathom-player exited (1), restarting$" $LOG'
# 14. USB drive mode asked for (42): the card lent, then the player again, with no wait
exits 42 4
check "exit 42: fathom-usbdisk run, then the player, with no wait" '[ $(runs) -eq 4 ] && [ $(count $T/st/usbdisk) -eq 1 ] && [ $(count $T/st/sleeps.2) -eq 1 ] && ! grep -q "exited (42)" $LOG'
# 15. One shell beside the player, no more: no loop of its own looking at the logs, no sleep
check "the restart loop's one child is the player: no loop or sleep beside it" \
    '[ "$(ps -A -o ppid= -o pid= | awk -v l=$(cat $PIDF) '"'"'$1 == l { print $2 }'"'"')" = "$(cat $T/st/player.pid)" ] && [ ! -f $T/st/long.pids ] && [ ! -e $R/var/run/fathom-trim.pid ]'
$SH $T/S90fathom stop
check "stop: the loop gone, nothing left in /var/run" '[ -z "$(ls $R/var/run)" ]'

# 16. At the player's exit: a log over its cap keeps its last half (the player's: 128 KB, 64 kept;
# the others: 32 KB, 16 kept)
fresh; player
head -c 40000 /dev/zero | tr '\0' 'x' > $R/tmp/other.log
head -c 30000 /dev/zero | tr '\0' 'x' > $R/tmp/small.log
started
head -c 140000 /dev/zero | tr '\0' 'y' >> $LOG
echo "150.00 90.00" > $R/proc/uptime
exits 0 2
until_ '[ $(wc -c < $R/tmp/other.log) -eq 16384 ]'
check "a log over 32 KB cut to its last 16 KB when the player exits" '[ $(wc -c < $R/tmp/other.log) -eq 16384 ] && [ ! -e $R/tmp/other.log.cut ]'
check "...one under it left alone" '[ $(wc -c < $R/tmp/small.log) -eq 30000 ]'
check "...and the player's own to its last 64 KB" '[ $(wc -c < $LOG) -le 65536 ] && [ $(wc -c < $LOG) -gt 60000 ] && [ ! -e $LOG.cut ]'

# 17. A player that can't start (gone within 20 s, five times running): its log kept on the card, then tried every half minute
fresh; player; started
for n in 2 3 4 5; do exits 1 $n; done
echo 1 > $T/st/player.exit
until_ '[ -f $T/st/sleeps.28 ]'
check "five quick exits: the log kept on the card, and a longer wait" 'grep -q "exited (1)" $R/mnt/sd/fathom/player-crash.log && [ $(count $T/st/sleeps.28) -eq 1 ] && [ $(count $T/st/sleeps.2) -eq 4 ] && [ $(runs) -eq 5 ]'
CO=$R/var/run/fathom-cardout.pid
check "...the card-out screen meanwhile (Power held switches off there), the card not marked out" \
    'grep -q "fathom-cardout" $T/st/daemons && kill -0 "$(cat $CO)" 2>/dev/null && [ ! -e $R/var/run/fathom-card-out ]'
co=$(cat $CO 2>/dev/null)
$SH $T/S90fathom stop
check "stop during the wait: the card-out screen gone with the loop" '! kill -0 "$co" 2>/dev/null && [ ! -e $CO ] && [ -z "$(ls $R/var/run)" ]'

# 18. The wait over: the card-out screen gone before the next try (the player needs the screen)
fresh; player; started
for n in 2 3 4 5; do exits 1 $n; done
touch $T/st/minute
exits 1 6
check "after the wait: the card-out screen gone, then the next try" \
    '[ $(runs) -eq 6 ] && [ $(count $T/st/daemons) -eq 1 ] && ! kill -0 "$(head -n 1 $T/st/bg.pids)" 2>/dev/null && [ ! -e $CO ]'
check "...and nothing switched off on USB power" '[ ! -f $T/st/poweroff ]'

# 19. On battery, 10 minutes of tries (20 waits): switched off, as the card-out screen does by itself
fresh; player; mkdir -p $R/sys/class/power_supply/battery; echo 0 > $R/sys/class/power_supply/battery/online
started
for n in $(seq 2 25); do [ $n -ge 6 ] && touch $T/st/minute; exits 1 $n; done
touch $T/st/minute
echo 1 > $T/st/player.exit
until_ '[ -f $T/st/poweroff ]'
check "on battery, 10 minutes of tries: switched off" '[ -f $T/st/poweroff ] && [ $(runs) -eq 25 ] && [ ! -e $CO ]'

# 19b. Killed (137: the kernel out of memory), after a long run each time: the log kept on the card
# at once, and only the first time (a player killed again and again writes it once); an exit
# of its own keeps nothing
CRASH=$R/mnt/sd/fathom/player-crash.log
fresh; player; started
echo "150.00 90.00" > $R/proc/uptime
exits 1 2
check "an exit of its own: nothing kept on the card" '[ ! -e $CRASH ]'
echo "300.00 90.00" > $R/proc/uptime
kill -9 "$(cat $T/st/player.pid)"
until_ '[ $(runs) -eq 3 ]'
check "killed: the log kept on the card at once" '[ $(runs) -eq 3 ] && grep -q "exited (137)" $CRASH && [ -f $T/st/syncs ]'
echo seen > $CRASH
echo "450.00 90.00" > $R/proc/uptime
kill -9 "$(cat $T/st/player.pid)"
until_ '[ $(runs) -eq 4 ]'
check "...killed again: kept the first time only" '[ $(runs) -eq 4 ] && [ "$(cat $CRASH)" = seen ] && [ $(grep -c "exited (137)" $LOG) -eq 2 ]'
check "...and started again with no wait (long runs)" '[ $(count $T/st/sleeps.2) -eq 0 ]'
$SH $T/S90fathom stop
# 19c. Killed with the log not written to the card (here a folder in its place; on the H2 the
# card not mounted yet): nothing kept, and the next kill keeps it (it was taken as kept, and no
# later kill in that run wrote one)
fresh; player; started
mkdir $CRASH
echo "300.00 90.00" > $R/proc/uptime
kill -9 "$(cat $T/st/player.pid)"
until_ '[ $(runs) -eq 2 ]'
check "killed, the log not written: nothing kept" '[ $(runs) -eq 2 ] && [ -d $CRASH ]'
rmdir $CRASH
echo "450.00 90.00" > $R/proc/uptime
kill -9 "$(cat $T/st/player.pid)"
until_ '[ $(runs) -eq 3 ]'
check "...killed again, the folder back: the log kept" '[ $(runs) -eq 3 ] && grep -q "exited (137)" $CRASH'
$SH $T/S90fathom stop

# --- an update's new player that can't start (fathom/player-new) ---
# The one before: the same stand-in, saying "old" where the new one says "run"
# (not executable: the card's mount says that; S90fathom makes it so anyway)
MARK=$R/mnt/sd/fathom/player-new
FELL=$R/mnt/sd/fathom/player-fell-back
previous() { sed 's/echo run >>/echo old >>/' $PLAYER > $PLAYER.prev; }
last_run() { tail -n 1 $T/st/player.runs; }
# 20. Gone quickly three times with the mark there: the one before put back, and it starts
fresh; player; previous; printf 'fathom-h2-0.26.0\n' > $MARK
started
exits 1 2; exits 1 3
check "two quick exits of a new player: still the new one" '[ -f $PLAYER.prev ] && [ -f $MARK ] && [ "$(last_run)" = run ]'
exits 1 4
check "the third: the one before put back, and started" '[ "$(last_run)" = old ] && grep -q "echo old" $PLAYER && [ -x $PLAYER ] && [ ! -e $PLAYER.prev ]'
check "...the mark left for it to say so, the release's name in it" '[ ! -e $MARK ] && [ "$(cat $FELL)" = fathom-h2-0.26.0 ]'
check "...said in the log, and the new one's log kept on the card" \
    'grep -q "^fathom: the new player can.t start: the one before put back$" $LOG && grep -q "exited (1)" $R/mnt/sd/fathom/player-crash.log && grep -q "put back" $R/mnt/sd/fathom/player-crash.log'
exits 1 5; exits 1 6
check "...its own quick exits counted afresh (no half-minute wait after two)" '[ ! -f $T/st/sleeps.28 ] && [ $(count $T/st/sleeps.2) -eq 5 ]'
$SH $T/S90fathom stop
# 21. The new player has begun bringing the library up to date: never the one before (it can't read it)
fresh; player; previous; printf 'fathom-h2-0.26.0\nlibrary\n' > $MARK
started
for n in 2 3 4 5; do exits 1 $n; done
check "a new player that upgraded the library: kept, however often it exits" \
    '[ "$(last_run)" = run ] && [ -f $PLAYER.prev ] && [ -f $MARK ] && [ ! -e $FELL ] && ! grep -q "echo old" $PLAYER'
check "...said once in the log" '[ $(grep -c "begun bringing the library up to date" $LOG) -eq 1 ]'
$SH $T/S90fathom stop
# 22. No mark (the new player reached its main loop once): a player that can't start is left as it is
fresh; player; previous
started
for n in 2 3 4 5; do exits 1 $n; done
check "no mark: the one before never put back" '[ "$(last_run)" = run ] && [ -f $PLAYER.prev ] && [ ! -e $FELL ]'
$SH $T/S90fathom stop
# 23. The mark, but no player kept (an install by hand): nothing to put back, the tries go on
fresh; player; printf 'x\n' > $MARK
started
for n in 2 3 4 5; do exits 1 $n; done
check "the mark with no player kept: the tries go on as before" '[ "$(last_run)" = run ] && [ -f $MARK ] && [ ! -e $FELL ] && [ $(runs) -eq 5 ]'
$SH $T/S90fathom stop
# 24. Long runs between: not quick three times running, nothing put back
fresh; player; previous; printf 'fathom-h2-0.26.0\n' > $MARK
started
exits 1 2; exits 1 3
echo "150.00 90.00" > $R/proc/uptime
exits 1 4
echo "300.00 90.00" > $R/proc/uptime
exits 1 5
check "a long run between quick exits: the new player kept" '[ "$(last_run)" = run ] && [ -f $PLAYER.prev ] && [ -f $MARK ]'
$SH $T/S90fathom stop

fresh
done
rm -rf $T
finish
