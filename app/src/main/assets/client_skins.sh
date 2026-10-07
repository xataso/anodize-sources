# RootEngine supplies INJECTOR, PAYLOAD, RESOLVER, SOURCE_CFG, STOP and stage_bundles().
P=$(pidof com.axlebolt.standoff2 | cut -d' ' -f1)
GAME_DIR=
if [ -n "$P" ]; then GAME_DIR=$("$RESOLVER" --game-dir "$P"); fi
OUT=$GAME_DIR/anodize_vm.txt
CFG=$GAME_DIR/anodize_skins.cfg
ASSETS=$GAME_DIR/anodize_skins
LOG=/sdcard/anodize_skins_log.txt
VERSION=clientskins3

publish_config() {
    cp "$SOURCE_CFG" "$CFG.tmp" && chmod 644 "$CFG.tmp" || return 6
    case "$LABEL" in u:object_r:*) chcon "$LABEL" "$CFG.tmp" || return 6 ;; esac
    mv "$CFG.tmp" "$CFG"
}
disable_config() {
    [ -n "$GAME_DIR" ] || return 0
    printf 'SKN1 0 0\n' > "$CFG.tmp" && chmod 644 "$CFG.tmp" && mv "$CFG.tmp" "$CFG"
}
run_skins() {
    [ -n "$P" ] || { echo 'skins: game is not running'; return 3; }
    echo "skins: clientskins3 starting, pid $P"
    [ -n "$GAME_DIR" ] || { echo 'skins: game data inaccessible, including /proc/PID/root'; return 6; }
    echo "skins: game directory $GAME_DIR"
    if grep -q "^pid $P$" "$OUT" 2>/dev/null; then
        grep -q "^anodize viewmodel visuals9 $VERSION$" "$OUT" || {
            echo 'skins: old payload; fully restart game'; return 5;
        }
    fi
    OWNER=$(stat -c '%u:%g' "$GAME_DIR") || return 6
    LABEL=$(ls -Zd "$GAME_DIR" | awk '{print $1}')
    mkdir -p "$ASSETS" || return 6
    O=$(ls /proc/"$P"/root/sdcard/Android/obb/com.axlebolt.standoff2/main.*.obb 2>/dev/null | head -1)
    [ -n "$O" ] || O=$(ls /sdcard/Android/obb/com.axlebolt.standoff2/main.*.obb 2>/dev/null | head -1)
    [ -n "$O" ] || { echo 'skins: OBB missing'; return 6; }
    stage_bundles || return $?
    [ ! -f "$STOP" ] || return 0
    chown -R "$OWNER" "$ASSETS" && chmod 755 "$ASSETS" || return 6
    # Preserve an existing report; a running payload may already be shared with FOV/chams.
    touch "$OUT" "$OUT.tmp" || return 6
    chown "$OWNER" "$OUT" "$OUT.tmp" || return 6
    chmod 660 "$OUT" "$OUT.tmp" || return 6
    [ -f "$GAME_DIR/anodize_vm.cfg" ] || printf '0 -1 0\n' > "$GAME_DIR/anodize_vm.cfg"
    chmod 644 "$GAME_DIR/anodize_vm.cfg" || return 6
    publish_config || return 6
    # Correct only our own files, including stale files from older builds.
    case "$LABEL" in
        u:object_r:*) chcon "$LABEL" "$OUT" "$OUT.tmp" "$CFG" "$GAME_DIR/anodize_vm.cfg" &&
                     chcon -R "$LABEL" "$ASSETS" || echo 'skins: file label setup failed' ;;
    esac
    "$INJECTOR" "$P" "$PAYLOAD" || return 4
    echo 'skins: waiting for Unity acknowledgement'
    MISSED=0
    STARTUP=0
    PREVIOUS=
    LAST_TICKS=
    while [ ! -f "$STOP" ] && kill -0 "$P" 2>/dev/null; do
        publish_config || return 6
        REPORT=$(cat "$OUT" 2>/dev/null)
        BEAT=$(printf '%s\n' "$REPORT" | sed -n 's/^beat //p')
        read UPTIME REST < /proc/uptime
        NOW=$((${UPTIME%%.*} * 1000))
        FRESH=0
        case "$BEAT" in
            ''|*[!0-9]*) ;;
            *) [ "$((NOW-BEAT))" -ge -1000 ] && [ "$((NOW-BEAT))" -le 8000 ] && FRESH=1 ;;
        esac
        if [ "$FRESH" = 1 ] && printf '%s\n' "$REPORT" | grep -q "^pid $P$"; then
            printf '%s\n' "$REPORT" | grep -q "^anodize viewmodel visuals9 $VERSION$" || {
                echo 'skins: old payload; fully restart game'; return 5;
            }
            MISSED=0
            STATUS=$(printf '%s\n' "$REPORT" | grep -E '^(skins:|stage:)')
            if [ "$STATUS" != "$PREVIOUS" ]; then printf '%s\n' "$STATUS"; PREVIOUS=$STATUS; fi
            TICKS=$(printf '%s\n' "$REPORT" | sed -n 's/^skins: .* ticks=\([0-9]*\) .*/\1/p')
            read MAGIC EXPIRES REVISION < "$SOURCE_CFG"
            if printf '%s\n' "$STATUS" | grep -q "lease=on revision=$REVISION api=ok hook=ok" &&
               [ -n "$TICKS" ] && [ "$TICKS" != 0 ] && [ "$TICKS" != "$LAST_TICKS" ]; then
                STARTUP=0
            else
                STARTUP=$((STARTUP+1))
            fi
            LAST_TICKS=$TICKS
            [ "$STARTUP" -lt 15 ] || { echo 'skins: no Unity progress; see last stage, resume match or restart game'; return 9; }
        else
            MISSED=$((MISSED+1))
            [ "$MISSED" -lt 10 ] || { echo 'skins: payload report missing or stalled; restart game'; return 7; }
        fi
        sleep 1
    done
    [ -f "$STOP" ] || { echo 'skins: game process exited'; return 3; }
}

set -o pipefail
run_skins 2>&1 | tee "$LOG"
RC=$?
disable_config
# Only this module's diagnostics; keep them out of the four-line status strip.
{
    echo "--- exit $RC ---"
    if [ -n "$GAME_DIR" ]; then
    cat "$OUT"
    ls -lZd "$GAME_DIR" "$OUT" "$OUT.tmp" "$CFG" "$ASSETS"
    REPORT_PID=$(sed -n 's/^pid //p' "$OUT")
    case "$REPORT_PID" in ''|*[!0-9]*) ;; *) logcat -d -t 100 --pid="$REPORT_PID" -s ANODIZE:I '*:S' ;; esac
    fi
} >> "$LOG" 2>&1
[ "$RC" -eq 0 ] || echo 'skins: log saved to /sdcard/anodize_skins_log.txt'
exit "$RC"
