#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# Off-device test of the udhcpc hook fathom-ntp: NTP tried again with longer
# and longer waits while Wi-Fi stays up (a try: ntpd asked three times, for
# 10, 10 and 30 s), one loop at a time, the player told when the clock is set. With stand-ins for ntpd, timeout, sleep and logger:
# no network, and no real waiting.
#   sh tests/test_fathom_ntp.sh        (in the build container too: docker/run.sh sh tests/test_fathom_ntp.sh)
set -u
. "$(dirname "$0")/lib.sh"
mkdir -p $T/run $T/st $T/bin
# (by its own name: the hook knows its loop by it)
H=$T/fathom-ntp
sed -e "s#^RUN=.*#RUN=$T/run#" -e "s#^CARRIER=.*#CARRIER=$T/carrier#" \
    $SRC/usr/share/udhcpc/default.script.d/fathom-ntp > $H
chmod +x $H
# ntpd: answers once st/answer_after askings have gone unanswered (none: never)
cat > $T/bin/ntpd <<X
#!/bin/sh
echo "\$*" >> $T/st/calls
n=\$(wc -l < $T/st/calls)
[ -f $T/st/answer_after ] && [ \$n -gt \$(cat $T/st/answer_after) ] && exit 0
exit 1
X
printf '#!/bin/sh\necho "$1" >> %s/st/given\nshift\nexec "$@"\n' $T > $T/bin/timeout
printf '#!/bin/sh\necho "$*" >> %s/st/log\n' $T > $T/bin/logger
# sleep: the wait asked for noted; st/hold makes it a real (long) one, to be woken
cat > $T/bin/sleep <<X
#!/bin/sh
echo "\$1" >> $T/st/sleeps
echo \$\$ > $T/st/sleep.pid
[ -f $T/st/hold ] && exec $SLEEP 30
exec $SLEEP 0.02
X
chmod +x $T/bin/*
export PATH=$T/bin:$PATH
LOCK=$T/run/fathom-ntp.lock

UNTIL_TRIES=200       # (until_: a few seconds at most)
fresh() { until_ '[ ! -d $LOCK ]'; rm -rf $T/st/* $T/run/*; }

# 1. An answer at once: the clock set, the player told, nothing waiting
echo 1 > $T/carrier; echo 0 > $T/st/answer_after
interface=wlan0 ntpsrv=10.0.0.1 $H bound
until_ '[ -f $T/run/fathom-clock ] && [ ! -d $LOCK ]'
check "answered: the player told" '[ -s $T/run/fathom-clock ]'
check "the network's own server asked" '[ "$(lines $T/st/calls)" = "-n -q -p 10.0.0.1" ]'
check "nothing waiting after" '[ ! -d $LOCK ] && [ ! -f $T/st/sleeps ] && [ ! -f $T/run/fathom-ntp-fails ]'

# 2. No server from DHCP: the pool
fresh; echo 1 > $T/carrier; echo 0 > $T/st/answer_after
interface=wlan0 ntpsrv= $H renew
until_ '[ -f $T/run/fathom-clock ]'
check "no server named: the pool" '[ "$(lines $T/st/calls)" = "-n -q -p 0.pool.ntp.org -p 1.pool.ntp.org" ]'

# 2b. The first asking unanswered (Bluetooth calling headphones as Wi-Fi joins), the
# second answered: the clock set in the same try, 10 s on, with no wait and nothing counted
fresh; echo 1 > $T/carrier; echo 1 > $T/st/answer_after
interface=wlan0 ntpsrv=10.0.0.1 $H bound
until_ '[ -f $T/run/fathom-clock ] && [ ! -d $LOCK ]'
check "asked again in the same try, 10 s each" '[ $(wc -l < $T/st/calls) -eq 2 ] && [ "$(lines $T/st/given)" = "10 10" ]'
check "... with no wait, and no try counted" '[ ! -f $T/st/sleeps ] && [ ! -f $T/run/fathom-ntp-fails ] && ! grep -q "no answer" $T/st/log'
check "... and the log says so" 'grep -q "clock set: .* (asked 2 times)" $T/st/log'

# 3. Five tries unanswered (three askings each), then an answer: 1, 5, 15, 30, 30 minutes between
fresh; echo 1 > $T/carrier; echo 15 > $T/st/answer_after
interface=wlan0 ntpsrv=10.0.0.1 $H bound
until_ '[ -f $T/run/fathom-clock ] && [ ! -d $LOCK ]'
check "waits of 1, 5, 15, 30, 30 minutes" '[ "$(lines $T/st/sleeps)" = "60 300 900 1800 1800" ]'
check "six tries, the last answered at its first asking" '[ $(wc -l < $T/st/calls) -eq 16 ] && [ -s $T/run/fathom-clock ]'
check "... which the log doesn't count" 'grep "clock set" $T/st/log | grep -qv "asked"'
check "unanswered tries counted for the player" 'grep -q "(5): again in 1800 s" $T/st/log'
check "the count gone once set" '[ ! -f $T/run/fathom-ntp-fails ]'

# 4. Never an answer, a long wait: a new address wakes the loop (one loop, one try at a time)
fresh; echo 1 > $T/carrier; touch $T/st/hold
interface=wlan0 ntpsrv=10.0.0.1 $H bound
until_ '[ -f $T/st/sleeps ]'
pid=$(cat $LOCK/pid)
check "a try: asked for 10, 10 and 30 s" '[ "$(lines $T/st/given)" = "10 10 30" ]'
check "waiting after one try of three askings, the count at 1" '[ $(wc -l < $T/st/calls) -eq 3 ] && [ "$(cat $T/run/fathom-ntp-fails)" = 1 ]'
interface=wlan0 ntpsrv=10.0.0.2 $H renew
until_ '[ $(wc -l < $T/st/sleeps) -eq 2 ]'
check "a new address: tried again at once, with its server" '[ "$(tail -n 1 $T/st/calls)" = "-n -q -p 10.0.0.2" ]'
check "the same loop, waiting longer" '[ "$(cat $LOCK/pid)" = "$pid" ] && [ "$(lines $T/st/sleeps)" = "60 300" ]'
check "the count at 2" '[ "$(cat $T/run/fathom-ntp-fails)" = 2 ]'
interface=wlan0 $H bound; until_ '[ $(wc -l < $T/st/sleeps) -eq 3 ]'
interface=wlan0 $H renew; until_ '[ $(wc -l < $T/st/sleeps) -eq 4 ]'
check "no second loop" '[ $(wc -l < $T/st/calls) -eq 12 ] && [ "$(cat $LOCK/pid)" = "$pid" ]'
check "... and the waits go on growing" '[ "$(lines $T/st/sleeps)" = "60 300 900 1800" ]'
spid=$(cat $T/st/sleep.pid)
# 5. The address lost: the loop ends, its wait with it, the count cleared
interface=wlan0 $H deconfig
until_ '[ ! -d $LOCK ] && ! kill -0 $pid 2>/dev/null && ! kill -0 $spid 2>/dev/null'
check "deconfig: the loop gone" '! kill -0 $pid 2>/dev/null && [ ! -d $LOCK ]'
check "... its wait too" '! kill -0 $spid 2>/dev/null'
check "... and the count" '[ ! -f $T/run/fathom-ntp-fails ]'
rm -f $T/st/hold

# 6. Wi-Fi gone while waiting: no more tries, the loop ends. The wait is held, and ended
# here once the carrier is down: one left to end by itself (0.02 s) could be over, and
# the next try made, before the carrier was written
fresh; echo 1 > $T/carrier; touch $T/st/hold
interface=wlan0 ntpsrv=10.0.0.1 $H bound
until_ '[ -s $T/st/sleep.pid ]'
pid=$(cat $LOCK/pid)
echo 0 > $T/carrier
kill $(cat $T/st/sleep.pid)
until_ '[ ! -d $LOCK ] && ! kill -0 $pid 2>/dev/null'
check "Wi-Fi gone: the loop ends" '[ ! -d $LOCK ] && [ $(wc -l < $T/st/calls) -eq 3 ]'

# 7. Not joined at all: no try. Such a loop leaves nothing to wait for, so it is given a
# pipe to hold open (descriptor 9, which the hook hands on to it): cat ends when it has
fresh; echo 0 > $T/carrier; echo 0 > $T/st/answer_after
interface=wlan0 $H bound 9>&1 | cat
check "no network joined: no try" '[ ! -f $T/st/calls ] && [ ! -d $LOCK ]'

# 8. Another interface (the USB link): nothing (waited for as in 7: a loop started all
# the same would get its answer, so that it ends and its try is seen)
fresh; echo 1 > $T/carrier; echo 0 > $T/st/answer_after
interface=usb0 $H bound 9>&1 | cat
check "usb0: nothing" '[ ! -f $T/st/calls ] && [ ! -d $LOCK ]'

# 9. A loop that died without tidying up doesn't stop the next (the new loop waited for:
# the file is there, empty, a moment before date has written the time in it)
fresh; echo 1 > $T/carrier; echo 0 > $T/st/answer_after
mkdir $LOCK; echo 999999 > $LOCK/pid
interface=wlan0 ntpsrv=10.0.0.1 $H bound
until_ '[ -f $T/run/fathom-clock ] && [ ! -d $LOCK ]'
check "a stale lock: tried anyway" '[ -s $T/run/fathom-clock ]'

# 10. A stale lock whose pid is some other program's by now: not signalled, a loop started.
# Its /proc made here (a copy of the hook that looks there), so this runs where there's no
# /proc too: the pid's command line as the kernel gives it, its arguments apart by NULs
fresh; echo 1 > $T/carrier; echo 0 > $T/st/answer_after
mkdir -p $T/fp $T/proc; sed "s#/proc/#$T/proc/#g" $H > $T/fp/fathom-ntp; chmod +x $T/fp/fathom-ntp
$SLEEP 300 & X=$!
mkdir -p $T/proc/$X; printf 'sleep\000300\000' > $T/proc/$X/cmdline
mkdir $LOCK; echo $X > $LOCK/pid
interface=wlan0 ntpsrv=10.0.0.1 $T/fp/fathom-ntp bound
until_ '[ -f $T/run/fathom-clock ] && [ ! -d $LOCK ]'
check "a lock whose pid is another program's: that one left alone, tried anyway" 'kill -0 $X 2>/dev/null && [ -s $T/run/fathom-clock ]'
mkdir $LOCK; echo $X > $LOCK/pid
interface=wlan0 $T/fp/fathom-ntp deconfig
check "...and deconfig leaves it alone too" 'kill -0 $X 2>/dev/null'
# (the loop's own command line, as the kernel gives it, is still taken for the loop)
rm -rf $LOCK; printf '/bin/sh\000/usr/share/udhcpc/default.script.d/fathom-ntp\000loop\000' > $T/proc/$X/cmdline
mkdir $LOCK; echo $X > $LOCK/pid
interface=wlan0 $T/fp/fathom-ntp deconfig
until_ '! kill -0 $X 2>/dev/null'
check "...but the loop's own pid is stopped by deconfig" '! kill -0 $X 2>/dev/null'
{ wait $X; } 2>/dev/null
rm -rf $LOCK

until_ '[ ! -d $LOCK ] && ! kill -0 $pid 2>/dev/null'
rm -rf $T
finish
