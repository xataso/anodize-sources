#!/system/bin/sh
# camloop.sh — keep scanning for the camera VP until an alive frame with >=3 players lands.
# arg1 = klass hex (pin) or "auto"; arg2 = posoff hex (64). Stops on first good frame.
K=${1:-auto}; P=${2:-64}
i=0
while [ $i -lt 40 ]; do
  i=$((i+1))
  out=$(/data/local/tmp/camscan "$K" "$P" 2>&1)
  pc=$(echo "$out" | sed -n 's/^players=\([0-9]*\).*/\1/p')
  echo "try $i: players=${pc:-0}"
  if [ "${pc:-0}" -ge 3 ]; then
    echo "=====GOOD FRAME====="
    echo "$out"
    exit 0
  fi
  sleep 1
done
echo "no alive 3+ player frame in $i tries"
