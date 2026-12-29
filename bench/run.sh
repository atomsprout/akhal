#!/bin/sh
# Compares servers that are already built, one CPU for the server and the rest for wrk.
#   bench/run.sh ROUNDS SECONDS name=/path/to/server ...
# Rounds are interleaved, so a slow spell on the machine hits every server.
set -eu
rounds=$1 secs=$2
shift 2
here=$(dirname "$0")
cpus=$(nproc)
[ "$cpus" -ge 3 ] || { echo "needs 3 CPUs or more" >&2; exit 1; }
port=18080
for round in $(seq "$rounds"); do
    for s in "$@"; do
        name=${s%%=*}
        PORT=$port WORKERS=1 GOMAXPROCS=1 taskset -c 0 "${s#*=}" >/dev/null 2>&1 &
        pid=$!
        sleep 0.5
        for t in "get /baseline11?a=13&b=42" "mix /baseline11?a=13&b=42" "json /json/20"; do
            kind=${t%% *}
            script=
            [ "$kind" = mix ] && script="-s $here/mix.lua"
            # shellcheck disable=SC2086
            out=$(taskset -c 1-$((cpus - 1)) wrk -t$((cpus - 1)) -c256 -d"$secs" --latency $script "http://127.0.0.1:$port${t#* }")
            echo "$out" | awk -v n="$name" -v k="$kind" '
                /Requests\/sec/ { r = $2 } /99%/ { p = $2 } /Non-2xx/ { bad = " ERRORS " $NF } /Socket errors/ { bad = bad " " $0 }
                END { printf "%-10s %-5s %10.0f req/s  p99 %s%s\n", n, k, r, p, bad }'
        done
        kill "$pid"
        wait "$pid" 2>/dev/null || true
    done
done
