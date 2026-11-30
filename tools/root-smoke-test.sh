#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
#
# Root-only smoke test for an installed messanalyser: package install, service
# account, rc.d service under daemon(8), restart on crash, viewer socket
# permissions (full control / watch only / refused). Prints PASS/FAIL per step
# and exits with the number of failures.
#
#   usage: root-smoke-test.sh [-p package.pkg] [-v video] [-P prefix] [-k]
#     -p FILE   first install this package with pkg add (tests pre-install script)
#     -v FILE   video file used as the test camera (default: none; the camera
#               then stays offline, which is fine for these checks)
#     -P DIR    install prefix (default /usr/local)
#     -k        keep the smoke config/data and temporary users afterwards
#
# Run as root, e.g. from the source tree:
#   su -m root -c 'sh tools/root-smoke-test.sh -p messanalyser-0.4.0.pkg -v testdata/restaurant_cctv.mp4'
# It refuses to run while a messanalyser service is already running. The
# rc.conf variable messanalyser_config is set for the test and restored after.

PREFIX=/usr/local
PKGFILE=
VIDEO=
KEEP=no
while getopts p:v:P:k opt; do
	case $opt in
	p) PKGFILE=$OPTARG ;;
	v) VIDEO=$OPTARG ;;
	P) PREFIX=$OPTARG ;;
	k) KEEP=yes ;;
	*) sed -n '9,14p' "$0"; exit 64 ;;
	esac
done

SVC_USER=messanalyser
RW_GROUP=messanalyser
RO_GROUP=messanalyser-view
RUNDIR=/var/run/messanalyser
SOCK=$RUNDIR/view.sock
CHILD_PID=$RUNDIR/messanalyser.pid
SMOKE_DIR=/var/db/messanalyser/smoke-test
SMOKE_CONF=$SMOKE_DIR/smoke.conf
T_RW=ma_smoke_rw
T_RO=ma_smoke_ro
T_NO=ma_smoke_no
T_RWONLY=ma_smoke_rwonly
LOG=/var/log/messanalyser.log

pass=0
fail=0
started=no
sysrc_saved=
sysrc_had=no

ok()   { pass=$((pass + 1)); printf 'PASS  %s\n' "$*"; }
bad()  { fail=$((fail + 1)); printf 'FAIL  %s\n' "$*"; }
skip() { printf 'SKIP  %s\n' "$*"; }
info() { printf '      %s\n' "$*"; }
check() {  # check "description" command...
	_d=$1; shift
	if "$@" >/dev/null 2>&1; then ok "$_d"; else bad "$_d"; fi
}

cleanup() {
	if [ "$started" = yes ]; then
		service messanalyser onestop >/dev/null 2>&1
	fi
	if [ "$sysrc_had" = yes ]; then
		sysrc messanalyser_config="$sysrc_saved" >/dev/null
	else
		sysrc -x messanalyser_config >/dev/null 2>&1
	fi
	if [ "$KEEP" = no ]; then
		for u in $T_RW $T_RO $T_NO $T_RWONLY; do
			pw userdel "$u" >/dev/null 2>&1
		done
		rm -rf /var/db/messanalyser/smoke-test
	fi
}

if [ "$(id -u)" -ne 0 ]; then
	echo "root-smoke-test: must run as root" >&2
	exit 77
fi
if service messanalyser onestatus >/dev/null 2>&1; then
	echo "root-smoke-test: messanalyser is running; stop it first (service messanalyser stop)" >&2
	exit 75
fi
trap cleanup EXIT
trap 'exit 130' INT TERM

echo "== install"
if [ -n "$PKGFILE" ]; then
	if pkg add -f "$PKGFILE"; then ok "pkg add $PKGFILE"; else bad "pkg add $PKGFILE"; fi
else
	skip "pkg add (no -p)"
fi
for f in bin/messanalyser bin/messanalyser-view etc/rc.d/messanalyser \
    etc/messanalyser.conf.sample share/messanalyser/www/index.html; do
	check "installed: $PREFIX/$f" test -e "$PREFIX/$f"
done
if [ ! -x "$PREFIX/bin/messanalyser" ]; then
	echo "root-smoke-test: messanalyser is not installed; stopping" >&2
	exit 1
fi

echo "== service account"
check "group $RW_GROUP exists" pw groupshow $RW_GROUP
check "group $RO_GROUP exists" pw groupshow $RO_GROUP
check "user $SVC_USER exists" pw usershow $SVC_USER
check "user $SVC_USER cannot log in (nologin shell)" \
    sh -c "pw usershow $SVC_USER | cut -d: -f10 | grep -q nologin"
check "user $SVC_USER primary group is $RW_GROUP" \
    sh -c "[ \"\$(id -gn $SVC_USER)\" = $RW_GROUP ]"
check "user $SVC_USER is in $RO_GROUP (owns the socket file)" \
    sh -c "id -Gn $SVC_USER | tr ' ' '\n' | grep -qx $RO_GROUP"

echo "== smoke configuration"
install -d -o $SVC_USER -g $RW_GROUP -m 0750 /var/db/messanalyser "$SMOKE_DIR"
CAM_URL=/nonexistent/smoke-camera.mp4
if [ -n "$VIDEO" ]; then
	if install -o $SVC_USER -g $RW_GROUP -m 0640 "$VIDEO" "$SMOKE_DIR/camera.mp4"; then
		CAM_URL=$SMOKE_DIR/camera.mp4
		info "test camera: $VIDEO"
	else
		bad "copy test video $VIDEO"
	fi
else
	info "no -v video: the test camera stays offline"
fi
cat > "$SMOKE_CONF" <<EOF
general {
    data_dir = "$SMOKE_DIR";
    log_level = "info";
    log_stderr = false;      # as in production: syslog only
    models_dir = "$PREFIX/share/messanalyser/models";
}
ui { enabled = false; }
snapshots { enabled = false; }
viewer {
    socket = "$SOCK";
    group = "$RW_GROUP";
    readonly_group = "$RO_GROUP";
}
cameras {
    smoke {
        name = "Smoke test";
        url = "$CAM_URL";
        loop = true;
        realtime = true;
        detector = "classical";
        tracker = "centroid";
    }
}
EOF
chown $SVC_USER:$RW_GROUP "$SMOKE_CONF"
chmod 0640 "$SMOKE_CONF"

if sysrc -n messanalyser_config >/dev/null 2>&1; then
	sysrc_had=yes
	sysrc_saved=$(sysrc -n messanalyser_config)
fi
sysrc messanalyser_config="$SMOKE_CONF" >/dev/null

echo "== logging"
check "syslog.d rule installed" test -f "$PREFIX/etc/syslog.d/messanalyser.conf"
check "newsyslog rotation entry installed" test -f "$PREFIX/etc/newsyslog.conf.d/messanalyser.conf"
if [ ! -e $LOG ]; then
	info "creating $LOG and reloading syslogd (as pkg-message says)"
	install -m 0640 /dev/null $LOG
	service syslogd reload >/dev/null 2>&1
	sleep 1
fi
check "$LOG exists" test -f $LOG

# Operator who was only put in the control group: the service must name it.
pw useradd $T_RWONLY -g $RW_GROUP -d /nonexistent -s /bin/sh -c "messanalyser smoke rw only" 2>/dev/null

echo "== rc.d service"
check "service messanalyser configtest" service messanalyser configtest
log_start=$(wc -l < $LOG 2>/dev/null || echo 0)
newlog() { tail -n +"$((log_start + 1))" $LOG 2>/dev/null; }

if service messanalyser onestart; then
	started=yes
	ok "service messanalyser onestart"
else
	bad "service messanalyser onestart"
fi
i=0
while [ $i -lt 15 ] && [ ! -S "$SOCK" ]; do sleep 1; i=$((i + 1)); done
check "service messanalyser onestatus" service messanalyser onestatus
pid1=$(cat $CHILD_PID 2>/dev/null)
if [ -n "$pid1" ] && kill -0 "$pid1" 2>/dev/null; then
	ok "messanalyser running (pid $pid1)"
	check "runs as user $SVC_USER" sh -c "[ \"\$(ps -o user= -p $pid1 | tr -d ' ')\" = $SVC_USER ]"
	check "runs headless (-n)" sh -c "ps -o args= -p $pid1 | grep -q -- ' -n '"
	# Diagnostic for daemon's "Setting priority failed" warning.
	info "nice: service $(ps -o nice= -p "$pid1" | tr -d ' '), \
supervisor $(ps -o nice= -p "$(cat $RUNDIR/daemon.pid 2>/dev/null)" 2>/dev/null | tr -d ' '), \
this shell $(ps -o nice= -p $$ | tr -d ' ')"
else
	bad "messanalyser running (no live pid in $CHILD_PID)"
fi
check "$RUNDIR exists, mode 0755" sh -c "[ \"\$(stat -f %Lp $RUNDIR)\" = 755 ]"
check "/var/db/messanalyser mode 0750, owner $SVC_USER" \
    sh -c "[ \"\$(stat -f '%Lp %Su' /var/db/messanalyser)\" = '750 $SVC_USER' ]"
check "viewer socket $SOCK exists" test -S "$SOCK"
check "socket mode 0660" sh -c "[ \"\$(stat -f %Lp $SOCK)\" = 660 ]"
check "socket group $RO_GROUP" sh -c "[ \"\$(stat -f %Sg $SOCK)\" = $RO_GROUP ]"
# The socket appears just before the "started:" line is written; wait for it.
i=0
while [ $i -lt 10 ] && ! newlog | grep -q "messanalyser.*started:"; do sleep 1; i=$((i + 1)); done
check "startup logged to syslog ($LOG)" sh -c "tail -n +$((log_start + 1)) $LOG | grep -q 'messanalyser.*started:'"

echo "== viewer permissions"
pw useradd $T_RW -g $RW_GROUP -G $RO_GROUP -d /nonexistent -s /bin/sh -c "messanalyser smoke rw" 2>/dev/null
pw useradd $T_RO -G $RO_GROUP -d /nonexistent -s /bin/sh -c "messanalyser smoke ro" 2>/dev/null
pw useradd $T_NO -d /nonexistent -s /bin/sh -c "messanalyser smoke none" 2>/dev/null
view() {  # view USER: run the viewer offscreen for a few seconds; prints exit code
	# su -m keeps root's shell (csh on stock FreeBSD), so no VAR=value prefix:
	# run everything through /bin/sh and env(1). stderr goes to view-USER.err.
	su -m "$1" -c "/bin/sh -c 'cd /tmp && exec env HOME=/tmp SDL_VIDEO_DRIVER=offscreen \
	    SDL_RENDER_DRIVER=software $PREFIX/bin/messanalyser-view -s $SOCK --exit-after 3'" \
	    >/dev/null 2>"$SMOKE_DIR/view-$1.err"
	_rc=$?
	if [ $_rc -ne 0 ] && [ -s "$SMOKE_DIR/view-$1.err" ]; then
		sed 's/^/      viewer: /' "$SMOKE_DIR/view-$1.err" | tail -5 >&2
	fi
	echo $_rc
}
rc=$(view $T_RW)
sleep 1
check "group $RW_GROUP member connects (exit $rc)" [ "$rc" = 0 ]
check "  service grants full control" sh -c "tail -n +$((log_start + 1)) $LOG | grep -q 'viewer: $T_RW connected (full control)'"
rc=$(view $T_RO)
sleep 1
check "group $RO_GROUP member connects (exit $rc)" [ "$rc" = 0 ]
check "  service grants watch only" sh -c "tail -n +$((log_start + 1)) $LOG | grep -q 'viewer: $T_RO connected (watch only)'"
rc=$(view $T_RWONLY)
check "group $RW_GROUP member without $RO_GROUP is refused (exit $rc, expect 69)" [ "$rc" = 69 ]
check "  service log names $T_RWONLY as missing from $RO_GROUP" \
    sh -c "tail -n +$((log_start + 1)) $LOG | grep -q 'viewer: $T_RWONLY is in group $RW_GROUP but not $RO_GROUP'"
rc=$(view $T_NO)
check "user in neither group is refused (exit $rc, expect 69)" [ "$rc" = 69 ]

echo "== crash restart (daemon -r -R 5)"
if [ -n "$pid1" ] && kill -KILL "$pid1" 2>/dev/null; then
	info "killed pid $pid1; waiting for the restart"
	i=0
	pid2=
	while [ $i -lt 20 ]; do
		sleep 1
		i=$((i + 1))
		pid2=$(cat $CHILD_PID 2>/dev/null)
		if [ -n "$pid2" ] && [ "$pid2" != "$pid1" ] && kill -0 "$pid2" 2>/dev/null; then
			break
		fi
	done
	check "restarted with a new pid (${pid2:-none}) within ${i}s" \
	    sh -c "[ -n '$pid2' ] && [ '$pid2' != '$pid1' ] && kill -0 '$pid2'"
	i=0
	while [ $i -lt 15 ] && [ ! -S "$SOCK" ]; do sleep 1; i=$((i + 1)); done
	check "viewer socket back after restart" test -S "$SOCK"
else
	skip "crash restart (no running pid)"
fi

echo "== stop"
if [ "$started" = yes ]; then
	check "service messanalyser onestop" service messanalyser onestop
	started=no
	sleep 1
	check "no messanalyser process left" sh -c "! pgrep -U $SVC_USER -f bin/messanalyser"
fi

if [ $fail -gt 0 ]; then
	echo "== syslog since start (last 40 lines)"
	newlog | grep -i messanalyser | tail -40
fi
echo "== $pass passed, $fail failed"
[ "$KEEP" = yes ] && echo "kept: $SMOKE_DIR and users $T_RW $T_RO $T_NO $T_RWONLY"
exit $fail
