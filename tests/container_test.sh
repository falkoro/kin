#!/usr/bin/env bash
# Builds the server image and runs it the way compose.yaml does, on a
# throwaway data folder and port 7359: first start, a write, a restart, a new
# container on the same data, a backup, and a port on 127.0.0.1 only.
# Needs Docker with Compose and curl.
set -euo pipefail
cd "$(dirname "$0")/.."

data=$(mktemp -d)
export KIN_DATA=$data KIN_PORT=7359 KIN_UID=$(id -u) KIN_GID=$(id -g) KIN_TZ=Europe/Amsterdam
project=kin-container-test-$$
dc() { docker compose -p "$project" "$@"; }
cleanup() {
    dc down --remove-orphans >/dev/null 2>&1 || true
    rm -rf "$data"
}
trap cleanup EXIT
fail() {
    echo "container test: $*" >&2
    dc logs >&2 || true
    exit 1
}
api() {
    curl -sS --fail-with-body -H "Authorization: Bearer $token" -H "Content-Type: application/json" \
        --data "$2" "http://127.0.0.1:$KIN_PORT/api/$1"
}

started=$(date +%s)
dc build -q
echo "image: $(docker image inspect kin:local --format '{{.Size}}' | numfmt --to=iec) (built in $(( $(date +%s) - started )) s)"

dc up -d --wait || fail "the first start on an empty folder didn't turn healthy"
[ -d "$data/Kin/people" ] && [ -f "$data/Kin/kin.toml" ] || fail "the empty folder wasn't laid out"
dc logs kin | grep -q "No device tokens yet" || fail "the first start didn't say how to add a token"

token=$(dc exec -T kin kin token add test 2>/dev/null)
[[ $token == kin_* ]] || fail "no token from kin token add"
api new '{"name": "Sanne Bakker", "kind": "client", "yes": true}' >/dev/null || fail "new"
api record '{"who": "Sanne Bakker", "entry": {"type": "call", "text": "Checked the container."},
             "source": {"kind": "said", "quote": "called Sanne to check the container"}}' >/dev/null || fail "record"

dc restart kin >/dev/null && dc up -d --wait || fail "the restart didn't turn healthy"
api show '{"person": "Sanne Bakker"}' | grep -q "Checked the container." || fail "the entry is gone after a restart"
foreign=$(find "$data" ! -uid "$KIN_UID" | head -1)
[ -z "$foreign" ] || fail "$foreign isn't owned by uid $KIN_UID"

dc down >/dev/null && dc up -d --wait || fail "a new container on the same folder didn't turn healthy"
api show '{"person": "Sanne Bakker"}' | grep -q "Checked the container." || fail "the entry is gone in a new container"

dc exec -T kin kin backup >/dev/null || fail "kin backup"
today=$(TZ=$KIN_TZ date +%F)
[ -f "$data/backups/$today/people/sanne-bakker.md" ] || fail "no backups/$today"

ports=$(dc port kin 7350)
[ "$ports" = "127.0.0.1:$KIN_PORT" ] || fail "the port is published on $ports, not 127.0.0.1 only"

echo "container test: all good"
