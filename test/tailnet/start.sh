#!/usr/bin/env bash
# Start a throwaway tailnet for the emulator's tailnet scenario: a Headscale control server (with its own DERP relay
# and STUN) and one ordinary Tailscale client ("peer"), on the test Home Assistant's Docker network (hapanel-test,
# from test/ha/start.sh). Everything is in memory; the TLS certificate comes from a private CA made here.
#
#   test/tailnet/start.sh DIR        start; writes DIR/authkey (a reusable 4-hour test key) and DIR/control (the
#                                    server's address); prints both container names
#   test/tailnet/start.sh stop DIR   remove both containers and DIR
#
# It never talks to a real tailnet: the peer joins only this Headscale, and nothing leaves the Docker network except
# the image pulls.
set -euo pipefail
hs_image="headscale/headscale:0.28.0"
ts_image="tailscale/tailscale:stable"
if [[ "${1:-}" == stop ]]; then
  docker rm -f hapanel-headscale hapanel-tspeer >/dev/null 2>&1 || true
  [[ -n "${2:-}" ]] && rm -rf "$2"
  exit 0
fi
dir="$(mkdir -p "${1:?usage: test/tailnet/start.sh DIR}" && cd "$1" && pwd)"
subnet="$(docker network inspect hapanel-test -f '{{(index .IPAM.Config 0).Subnet}}')" \
  || { echo "start test/ha/start.sh first (it makes the hapanel-test network)" >&2; exit 1; }
prefix="${subnet%.*}"; [[ "$subnet" == */24 ]] || { echo "expected a /24 test network, got $subnet" >&2; exit 1; }
server="$prefix.20"; peer="$prefix.21"
# Optional labels for the containers, for hosts that track who started what: HAPANEL_DOCKER_LABELS="a=1 b=2".
labels=()
for l in ${HAPANEL_DOCKER_LABELS:-}; do labels+=(--label "$l"); done

# A private CA and a certificate for the server's address (the panel's test image does not check certificates; the
# peer does, against this CA).
mkdir -p "$dir/certs" "$dir/config"
cd "$dir/certs"
openssl ecparam -name prime256v1 -genkey -noout -out ca.key
openssl req -x509 -new -key ca.key -days 2 -subj "/CN=hapanel test CA" -out ca.crt
openssl ecparam -name prime256v1 -genkey -noout -out server.key
openssl req -new -key server.key -subj "/CN=$server" -out server.csr
printf 'subjectAltName=IP:%s\nextendedKeyUsage=serverAuth\n' "$server" > ext
openssl x509 -req -in server.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days 2 -extfile ext -out server.crt 2>/dev/null
chmod 644 ./*

cat > "$dir/config/config.yaml" <<EOF
server_url: https://$server
disable_check_updates: true
listen_addr: 0.0.0.0:443
metrics_listen_addr: 127.0.0.1:9090
grpc_listen_addr: 127.0.0.1:50443
grpc_allow_insecure: false
tls_cert_path: /certs/server.crt
tls_key_path: /certs/server.key
noise:
  private_key_path: /var/lib/headscale/noise_private.key
prefixes:
  v4: 100.64.0.0/10
  v6: fd7a:115c:a1e0::/48
  allocation: sequential
derp:
  server:
    enabled: true
    region_id: 999
    region_code: test
    region_name: Test relay
    stun_listen_addr: 0.0.0.0:3478
    private_key_path: /var/lib/headscale/derp_server_private.key
    automatically_add_embedded_derp_region: true
    ipv4: $server
  urls: []
  paths: []
  auto_update_enabled: false
database:
  type: sqlite
  sqlite:
    path: /var/lib/headscale/db.sqlite
dns:
  magic_dns: false
  base_domain: test.invalid
  override_local_dns: false
log:
  level: info
unix_socket: /var/run/headscale/headscale.sock
unix_socket_permission: "0770"
EOF

docker run -d --rm --name hapanel-headscale --network hapanel-test --ip "$server" "${labels[@]}" \
  --tmpfs /var/lib/headscale --tmpfs /var/run/headscale \
  -v "$dir/config:/etc/headscale:ro" -v "$dir/certs:/certs:ro" "$hs_image" serve >/dev/null
for _ in $(seq 30); do docker exec hapanel-headscale headscale users list >/dev/null 2>&1 && break; sleep 1; done
docker exec hapanel-headscale headscale users create test >/dev/null
uid="$(docker exec hapanel-headscale headscale users list -o json | python3 -c 'import json,sys; print(json.load(sys.stdin)[0]["id"])')"
( umask 077; docker exec hapanel-headscale headscale preauthkeys create --user "$uid" --reusable --expiration 4h \
    | tail -1 > "$dir/authkey" )
echo "https://$server" > "$dir/control"

docker run -d --rm --name hapanel-tspeer --network hapanel-test --ip "$peer" "${labels[@]}" \
  --cap-add NET_ADMIN --device /dev/net/tun -v "$dir/certs/ca.crt:/ca.crt:ro" \
  -e TS_HOSTNAME=peer -e "TS_EXTRA_ARGS=--login-server=https://$server" -e TS_STATE_DIR=/var/lib/tailscale \
  -e SSL_CERT_FILE=/ca.crt -e TS_USERSPACE=false -e "TS_AUTHKEY=$(cat "$dir/authkey")" "$ts_image" >/dev/null
for _ in $(seq 60); do docker exec hapanel-tspeer tailscale ip -4 >/dev/null 2>&1 && break; sleep 1; done
echo "control https://$server; peer $(docker exec hapanel-tspeer tailscale ip -4)"
