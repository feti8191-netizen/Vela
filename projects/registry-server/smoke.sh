#!/bin/sh
# Standalone HTTP smoke test for the reference registry server.
#
#     sh projects/registry-server/smoke.sh [port]
#
# Starts main.vel on loopback with a throwaway data dir and a
# publish token, then proves over real HTTP (curl):
#   reads are open, publishing without/with a wrong token is
#   401, a correct publish is 201, the artifact fetches back
#   byte-exact, republishing identical bytes is idempotent
#   (200), republishing different bytes under the same
#   name+version is 409 forever, and /audit reports clean.
# Exits 0 only if every check passes. Needs ./vela built,
# curl, and sha256sum. The deeper proof (the real `vela pkg`
# client against this server, tamper detection) lives in
# audit-tests/scenarios_registry_docs_coverage.vel.
set -eu

cd "$(dirname "$0")/../.."
PORT="${1:-18734}"
BASE="http://127.0.0.1:$PORT"
TOKEN="smoke-token-$$"
DATA="$(mktemp -d)"
BODY="$DATA/artifact.bin"
printf 'smoke artifact bytes\000\001\002' > "$BODY"
DIGEST="sha256:$(sha256sum "$BODY" | cut -d' ' -f1)"

VELA_REGISTRY_TOKEN="$TOKEN" ./vela projects/registry-server/main.vel \
    "$PORT" "$DATA/registry" > "$DATA/server.log" 2>&1 &
SERVER_PID=$!
cleanup() {
    kill "$SERVER_PID" 2>/dev/null || true
    wait "$SERVER_PID" 2>/dev/null || true
    rm -rf "$DATA"
}
trap cleanup EXIT INT TERM

# Wait for the server to answer (max ~10s).
i=0
until curl -fsS "$BASE/" > "$DATA/root.json" 2>/dev/null; do
    i=$((i + 1))
    if [ "$i" -ge 50 ]; then
        echo "FAIL: server did not come up on $BASE"
        cat "$DATA/server.log"
        exit 1
    fi
    sleep 0.2
done
grep -q '"vela-registry"' "$DATA/root.json" || {
    echo "FAIL: GET / is not the registry service description"
    cat "$DATA/root.json"
    exit 1
}

code() { curl -s -o "$DATA/resp" -w '%{http_code}' "$@"; }
expect() {
    if [ "$1" != "$2" ]; then
        echo "FAIL: $3 — want HTTP $1, got $2"
        cat "$DATA/resp" 2>/dev/null || true
        exit 1
    fi
    echo "ok: $3 ($2)"
}

# Publishing without a token, and with a wrong one: 401.
expect 401 "$(code -X PUT --data-binary @"$BODY" \
    -H "X-Vela-Sha256: $DIGEST" \
    "$BASE/artifacts/smoke-1.0.0.zip")" "publish without token refused"
expect 401 "$(code -X PUT --data-binary @"$BODY" \
    -H "Authorization: Bearer wrong" \
    -H "X-Vela-Sha256: $DIGEST" \
    "$BASE/artifacts/smoke-1.0.0.zip")" "publish with wrong token refused"

# Correct publish: artifact first, then its index line.
expect 201 "$(code -X PUT --data-binary @"$BODY" \
    -H "Authorization: Bearer $TOKEN" \
    -H "X-Vela-Sha256: $DIGEST" \
    "$BASE/artifacts/smoke-1.0.0.zip")" "publish artifact"
expect 201 "$(code -X POST \
    -H "Authorization: Bearer $TOKEN" \
    --data-binary "smoke 1.0.0 artifacts/smoke-1.0.0.zip - $DIGEST" \
    "$BASE/publish")" "publish index line"

# Reads are open and byte-exact.
curl -fsS "$BASE/artifacts/smoke-1.0.0.zip" -o "$DATA/fetched.bin"
cmp "$BODY" "$DATA/fetched.bin" || {
    echo "FAIL: fetched artifact differs from published bytes"
    exit 1
}
echo "ok: fetch byte-exact"
curl -fsS "$BASE/index.txt" | grep -q "^smoke 1.0.0 " || {
    echo "FAIL: index.txt does not list smoke 1.0.0"
    exit 1
}
echo "ok: index lists the package"
curl -fsS "$BASE/packages/smoke" | grep -q '"1.0.0"' || {
    echo "FAIL: /packages/smoke does not list 1.0.0"
    exit 1
}
echo "ok: /packages/smoke lists the version"

# Identical republish is idempotent; different bytes are 409.
expect 200 "$(code -X PUT --data-binary @"$BODY" \
    -H "Authorization: Bearer $TOKEN" \
    -H "X-Vela-Sha256: $DIGEST" \
    "$BASE/artifacts/smoke-1.0.0.zip")" "identical republish idempotent"
printf 'tampered' > "$DATA/tampered.bin"
TAMPERED="sha256:$(sha256sum "$DATA/tampered.bin" | cut -d' ' -f1)"
expect 409 "$(code -X PUT --data-binary @"$DATA/tampered.bin" \
    -H "Authorization: Bearer $TOKEN" \
    -H "X-Vela-Sha256: $TAMPERED" \
    "$BASE/artifacts/smoke-1.0.0.zip")" "conflicting republish refused"

# Audit re-hashes everything and reports clean.
expect 200 "$(code "$BASE/audit")" "audit clean"
grep -q '"ok":true' "$DATA/resp" || grep -q '"ok": true' "$DATA/resp" || {
    echo "FAIL: /audit did not report ok"
    cat "$DATA/resp"
    exit 1
}
echo "ok: audit reports ok"

echo "registry-server smoke: all checks passed"
