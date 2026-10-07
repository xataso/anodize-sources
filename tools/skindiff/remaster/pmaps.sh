pid=0
for d in /proc/[0-9]*; do
  c=$(tr '\0' ' ' < "$d/cmdline" 2>/dev/null)
  case "$c" in "com.axlebolt.standoff2 "*|"com.axlebolt.standoff2") pid=${d#/proc/}; break;; esac
done
echo "pid=$pid"
grep libunity.so /proc/$pid/maps | head -30
