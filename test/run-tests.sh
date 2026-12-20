#!/usr/bin/env bash
# See LICENSE for license details.
#
# kwm test-suite.  Runs the whole WM headlessly under Xvfb:
#   - build, version, config parser (incl. the reference config format)
#   - asm-vs-C fuzz test (x86_64 only)
#   - live tiling geometry, focus-follows-mouse, config hot-reload,
#     single-instance enforcement, RSS budget, clean shutdown
#
# Usage: bash test/run-tests.sh   (or: make test)
set -u
cd "$(dirname "$0")/.." || exit 1

PASS=0; FAIL=0; SKIP=0
ok()   { PASS=$((PASS+1)); echo "  ok   - $1"; }
bad()  { FAIL=$((FAIL+1)); echo "  FAIL - $1"; }
skip() { SKIP=$((SKIP+1)); echo "  skip - $1"; }

CC_BIN="${CC:-}"
if [ -z "$CC_BIN" ]; then
	command -v cc  >/dev/null 2>&1 && CC_BIN=cc
	[ -z "$CC_BIN" ] && command -v gcc >/dev/null 2>&1 && CC_BIN=gcc
fi
[ -n "$CC_BIN" ] || { echo "no C compiler found"; exit 1; }

echo "== build =="
make clean >/dev/null 2>&1
if make all >/tmp/kwm-build.log 2>&1; then
	ok "builds cleanly"
else
	bad "build"
	cat /tmp/kwm-build.log
fi
if [ -x ./kwm ]; then :; else echo "no binary produced, aborting"; exit 1; fi

echo "== basics =="
./kwm -v >/dev/null 2>&1 && ok "version flag" || bad "version flag"
./kwm --help >/dev/null 2>&1 && ok "help flag" || bad "help flag"

echo "== config parser =="
./kwm --check-config config            >/dev/null 2>&1 && ok "sample config"        || bad "sample config"
./kwm --check-config test/config-test  >/dev/null 2>&1 && ok "test config"           || bad "test config"
if [ -f test/reference-config ]; then
	./kwm --check-config test/reference-config >/dev/null 2>&1 \
		&& ok "reference config (format compatibility)" \
		|| bad "reference config (format compatibility)"
fi
DUMP=$(./kwm --dump-config -c config 2>/dev/null)
echo "$DUMP" | grep -q "^gaps=5$"              && ok "dump: gaps"        || bad "dump: gaps"
echo "$DUMP" | grep -q "^col_focused=000000$"  && ok "dump: colour"      || bad "dump: colour"
echo "$DUMP" | grep -q "cmd=st"                && ok "dump: spawn bind"  || bad "dump: spawn bind"
echo "$DUMP" | grep -q "func="                 && ok "dump: func binds"  || bad "dump: func binds"
echo "$DUMP" | grep -q "tagmove"               && ok "dump: workspaces"  || bad "dump: workspaces"
printf 'gaps : abc\n' > /tmp/kwm-bad1
./kwm --check-config -c /tmp/kwm-bad1 >/dev/null 2>&1 && bad "rejects bad number" || ok "rejects bad number"
printf 'call : mod + x : definitely_not_a_function\n' > /tmp/kwm-bad2
./kwm --check-config -c /tmp/kwm-bad2 >/dev/null 2>&1 && bad "rejects bad function" || ok "rejects bad function"
printf 'gaps : 7 # trailing comment\nfocused_border_colour : #123456\n' > /tmp/kwm-ok1
./kwm --check-config -c /tmp/kwm-ok1 >/dev/null 2>&1 && ok "comments + colours" || bad "comments + colours"
rm -f /tmp/kwm-bad1 /tmp/kwm-bad2 /tmp/kwm-ok1

echo "== asm unit test =="
if [ -f src/x86_64.o ]; then
	if "$CC_BIN" -O2 -o /tmp/kwm-test-asm test/test-asm.c src/x86_64.o 2>/dev/null; then
		/tmp/kwm-test-asm >/dev/null 2>&1 && ok "asm == C (300k fuzz cases)" || bad "asm == C"
	else
		skip "asm test (compile failed)"
	fi
	rm -f /tmp/kwm-test-asm
else
	skip "asm test (not built for this arch)"
fi

if ! command -v Xvfb >/dev/null 2>&1; then
	echo "Xvfb not installed — skipping integration tests"
	echo "RESULT: PASS=$PASS FAIL=$FAIL SKIP=$SKIP"
	[ "$FAIL" -eq 0 ]
	exit $?
fi

echo "== integration (Xvfb) =="
D=:97
rm -f /tmp/.X97-lock /tmp/.X11-unix/X97 2>/dev/null
Xvfb "$D" -screen 0 1280x800x24 >/tmp/kwm-xvfb.log 2>&1 &
XVFB=$!
sleep 1.5
export DISPLAY="$D"

"$CC_BIN" -O2 -o /tmp/kwm-test-client test/test-client.c -lX11 2>/dev/null \
	|| { bad "test-client build"; echo "RESULT: PASS=$PASS FAIL=$FAIL SKIP=$SKIP"; exit 1; }

./kwm -c test/config-test >/tmp/kwm.log 2>&1 &
KWM=$!
sleep 0.7
if kill -0 $KWM 2>/dev/null; then ok "kwm starts and stays up"; else bad "kwm starts"; cat /tmp/kwm.log; fi

if ./kwm -c test/config-test >/dev/null 2>&1; then
	bad "second instance refused"
else
	ok "second instance refused"
fi

# --- tiling: 4 windows must end up disjoint, on-screen, master wider ---
/tmp/kwm-test-client -n 4 -t 3 -c kwmtest > /tmp/kwm-geo1.txt 2>&1
sleep 0.3
kill -0 $KWM 2>/dev/null && ok "survives 4 mapped windows" || bad "survives 4 mapped windows"

awk '
	$1 == "GEO" { x[$2]=$3; y[$2]=$4; w[$2]=$5; h[$2]=$6; seen[$2]=1 }
	END {
		n = 0; bad = 0
		for (i in seen) {
			n++
			if (w[i] < 100 || h[i] < 60)        { print "too small: " i; bad=1 }
			if (x[i] < 0 || y[i] < 0 ||
			    x[i]+w[i] > 1280 || y[i]+h[i] > 800) { print "off-screen: " i; bad=1 }
			for (j in seen) {
				if (j <= i) continue
				ox = (x[i] < x[j] ? x[j] : x[i])
				oy = (y[i] < y[j] ? y[j] : y[i])
				ow = (x[i]+w[i] < x[j]+w[j] ? x[i]+w[i] : x[j]+w[j]) - ox
				oh = (y[i]+h[i] < y[j]+h[j] ? y[i]+h[i] : y[j]+h[j]) - oy
				if (ow > 0 && oh > 0) { print "overlap: " i "/" j; bad=1 }
			}
		}
		if (n != 4) { print "expected 4 windows, saw " n; bad=1 }
		exit bad
	}
' /tmp/kwm-geo1.txt && ok "tiling geometry (disjoint, on-screen)" || bad "tiling geometry"

W1=$(awk '$1=="GEO" && $2==0 {w=$5} END {print w+0}' /tmp/kwm-geo1.txt)
W2=$(awk '$1=="GEO" && $2==1 {w=$5} END {print w+0}' /tmp/kwm-geo1.txt)
[ "$W1" -gt "$W2" ] && ok "master wider than stack ($W1 > $W2)" || bad "master wider than stack ($W1 <= $W2)"

# --- should_float rule: window keeps its requested geometry ---
/tmp/kwm-test-client -n 1 -t 2 -c floatme > /tmp/kwm-float.txt 2>&1
awk '$1=="GEO" {x=$3; y=$4; w=$5; h=$6}
     END { exit !(x==50 && y==50 && w==300 && h==200) }' /tmp/kwm-float.txt \
	&& ok "should_float rule honoured" || bad "should_float rule honoured"

# --- focus follows mouse ---
/tmp/kwm-test-client -n 4 -t 30 -k -c kwmtest > /tmp/kwm-ffm.txt 2>&1 &
FFM=$!
sleep 1.5
CENTER=$(awk '$1=="GEO" && $2==2 {x=$3; y=$4; w=$5; h=$6}
              END { if (x!="") printf "%d %d", int(x+w/2), int(y+h/2) }' /tmp/kwm-ffm.txt)
if [ -n "$CENTER" ]; then
	# shellcheck disable=SC2086
	/tmp/kwm-test-client --warp $CENTER
	sleep 0.5
	ACT=$(/tmp/kwm-test-client --active)
	W2ID=$(awk '$1=="WIN" && $2==2 {print $3}' /tmp/kwm-ffm.txt)
	if [ "$ACT" = "$W2ID" ]; then
		ok "focus follows mouse"
	else
		bad "focus follows mouse (active=$ACT want=$W2ID)"
	fi
else
	bad "focus follows mouse (no geometry found)"
fi
kill $FFM 2>/dev/null
wait $FFM 2>/dev/null

# --- config hot-reload via inotify (save the file → geometry changes) ---
sed -i 's/^gaps .*/gaps : 25/; s/^master_width .*/master_width : 40/' test/config-test
sleep 1.2
grep -q "reloaded" /tmp/kwm.log && ok "inotify auto-reload" || bad "inotify auto-reload"
/tmp/kwm-test-client -n 4 -t 3 -c kwmtest > /tmp/kwm-geo2.txt 2>&1
N1=$(awk '$1=="GEO" && $2==0 {w=$5} END {print w+0}' /tmp/kwm-geo1.txt)
N2=$(awk '$1=="GEO" && $2==0 {w=$5} END {print w+0}' /tmp/kwm-geo2.txt)
DIFF=$((N1 > N2 ? N1 - N2 : N2 - N1))
[ "$DIFF" -ge 15 ] && ok "reload applies new tiling (master $N1 -> $N2)" \
	|| bad "reload applies new tiling (master $N1 -> $N2)"

# --- SIGHUP reload ---
kill -HUP $KWM
sleep 0.4
kill -0 $KWM 2>/dev/null && ok "SIGHUP reload survives" || bad "SIGHUP reload survives"

# --- keybinds via xdotool (XTEST generates real key events) ---
if command -v xdotool >/dev/null 2>&1; then
	/tmp/kwm-test-client -n 2 -t 20 -k -c kwmtest > /tmp/kwm-keys.txt 2>&1 &
	KEYS=$!
	sleep 1.2
	# workspace view: super+2 → workspace 2 (EWMH desktop index 1)
	xdotool key super+2
	sleep 0.3
	DESK=$(/tmp/kwm-test-client --desktop)
	[ "$DESK" = "1" ] && ok "keybind: workspace view" \
		|| bad "keybind: workspace view (desktop=$DESK)"
	xdotool key super+1
	sleep 0.3
	# monocle: super+m → the tiled window expands to full width
	WB=$(awk '$1=="GEO" && $2==0 {w=$5} END {print w+0}' /tmp/kwm-keys.txt)
	xdotool key super+m
	sleep 0.4
	WA=$(awk '$1=="GEO" && $2==0 {w=$5} END {print w+0}' /tmp/kwm-keys.txt)
	[ "$WA" -gt "$((WB + 100))" ] && ok "keybind: monocle ($WB -> $WA)" \
		|| bad "keybind: monocle ($WB -> $WA)"
	xdotool key super+m
	sleep 0.3
	# close_window: super+shift+q closes the focused window
	C0=$(/tmp/kwm-test-client --clients | awk '$1=="COUNT"{print $2}')
	xdotool key super+shift+q
	sleep 0.5
	C1=$(/tmp/kwm-test-client --clients | awk '$1=="COUNT"{print $2}')
	[ "$C1" -lt "$C0" ] && ok "keybind: close_window ($C0 -> $C1)" \
		|| bad "keybind: close_window ($C0 -> $C1)"
	kill $KEYS 2>/dev/null
	wait $KEYS 2>/dev/null
else
	skip "keybind tests (xdotool not installed)"
fi

# --- RAM budget ---
if [ -r /proc/$KWM/status ]; then
	RSS=$(awk '/VmRSS/{print $2}' /proc/$KWM/status)
	echo "       (kwm RSS: ${RSS} KB)"
	[ "$RSS" -lt 8192 ] && ok "RSS under 8 MB" || bad "RSS under 8 MB (${RSS} KB)"
else
	skip "RSS check"
fi

# --- clean shutdown ---
kill -TERM $KWM
wait $KWM 2>/dev/null
RC=$?
[ "$RC" -eq 0 ] && ok "clean exit on SIGTERM (rc=0)" || bad "clean exit on SIGTERM (rc=$RC)"

kill $XVFB 2>/dev/null
wait $XVFB 2>/dev/null

echo
echo "RESULT: PASS=$PASS FAIL=$FAIL SKIP=$SKIP"
[ "$FAIL" -eq 0 ]