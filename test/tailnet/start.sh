#!/usr/bin/env bash
# Start a throwaway tailnet for the emulator's tailnet scenario: a Headscale control server (with its own DERP relay
# and STUN) and one ordinary Tailscale client ("peer"), on the test Home Assistant's Docker network (hapanel-test,
# from test/ha/start.sh). Everything is in memory; the TLS certificate comes from a private CA made here.
#
#   test/tailnet/start.sh DIR        start; writes DIR/authkey (a reusable 4-hour test key) and DIR/control (the
#                                    server's address); prints both container names
#   PEERS=45 test/tailnet/start.sh DIR   also 44 more ordinary clients, in one container (hapanel-tsmany), all
#                                    online and registered before "peer"; DIR/peers lists the addresses in order
#   SECOND=1 ...                     also a second, separate Headscale (hapanel-headscale2; DIR/control2, authkey2),
#                                    to prove leaving one tailnet and joining another
#   test/tailnet/start.sh stop DIR   remove the containers and DIR
#
# The only relay is region 999, Headscale's usual number. The panel's built-in region (CONFIG_ML_DERP_REGION) is not there,
# on purpose: it must then use and announce the one there is.
#
# It never talks to a real tailnet: the peer joins only this Headscale, and nothing leaves the Docker network except
# the image pulls.
set -euo pipefail
hs_image="headscale/headscale:${HEADSCALE:-0.29.8}"   # HEADSCALE=0.28.0 for hapanel before 0.14.12: 0.29.8 refuses it as too old
ts_image="tailscale/tailscale:stable"
if [[ "${1:-}" == stop ]]; then
  docker rm -f hapanel-headscale hapanel-headscale2 hapanel-tspeer hapanel-tsmany >/dev/null 2>&1 || true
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
[[ "$hs_image" == *:0.25.* ]] && uid=test   # that release wants the name
( umask 077; docker exec hapanel-headscale headscale preauthkeys create --user "$uid" --reusable --expiration 4h \
    | tail -1 > "$dir/authkey" )
echo "https://$server" > "$dir/control"

: > "$dir/peers"
if (( ${PEERS:-1} > 1 )); then
  # Clients without a tun device: each has its own state, socket and (through its built-in SOCKS proxy) a way out.
  docker run -d --rm --name hapanel-tsmany --network hapanel-test "${labels[@]}" -v "$dir/certs/ca.crt:/ca.crt:ro" \
    -v "$dir/authkey:/authkey:ro" --user root -e SSL_CERT_FILE=/ca.crt --entrypoint sleep "$ts_image" infinity >/dev/null
  for i in $(seq $((PEERS - 1))); do
    docker exec -d hapanel-tsmany sh -c "mkdir -p /s/$i && exec tailscaled --tun=userspace-networking --port=0 \
      --statedir=/s/$i --socket=/s/$i/sock --socks5-server=127.0.0.1:$((20000 + i)) >/s/$i/log 2>&1"
    docker exec hapanel-tsmany sh -c "for n in \$(seq 50); do [ -S /s/$i/sock ] && break; sleep 0.2; done
      tailscale --socket=/s/$i/sock up --login-server=https://$server --hostname=peer$i --auth-key=file:/authkey --timeout=60s &&
      tailscale --socket=/s/$i/sock ip -4" >> "$dir/peers"
  done
fi

# Registered last, so that it is also the last one in the list the server sends.
docker run -d --rm --name hapanel-tspeer --network hapanel-test --ip "$peer" "${labels[@]}" \
  --cap-add NET_ADMIN --device /dev/net/tun -v "$dir/certs/ca.crt:/ca.crt:ro" \
  -e TS_HOSTNAME=peer -e "TS_EXTRA_ARGS=--login-server=https://$server" -e TS_STATE_DIR=/var/lib/tailscale \
  -e SSL_CERT_FILE=/ca.crt -e TS_USERSPACE=false -e "TS_AUTHKEY=$(cat "$dir/authkey")" "$ts_image" >/dev/null
for _ in $(seq 60); do docker exec hapanel-tspeer tailscale ip -4 >/dev/null 2>&1 && break; sleep 1; done
echo "control https://$server; peer $(docker exec hapanel-tspeer tailscale ip -4)"
docker exec hapanel-tspeer tailscale ip -4 >> "$dir/peers"
echo "$(wc -l < "$dir/peers") peers registered"

if [[ -n "${SECOND:-}" ]]; then
  server2="$prefix.22"
  mkdir -p "$dir/config2" "$dir/certs2"; cd "$dir/certs2"; cp ../certs/ca.crt .
  openssl ecparam -name prime256v1 -genkey -noout -out server.key
  openssl req -new -key server.key -subj "/CN=$server2" -out server.csr
  printf 'subjectAltName=IP:%s\nextendedKeyUsage=serverAuth\n' "$server2" > ext
  openssl x509 -req -in server.csr -CA ../certs/ca.crt -CAkey ../certs/ca.key -CAcreateserial -days 2 -extfile ext -out server.crt 2>/dev/null
  chmod 644 ./*
  sed -e "s/$server/$server2/g" -e 's#100.64.0.0/10#100.100.0.0/16#' "$dir/config/config.yaml" > "$dir/config2/config.yaml"
  docker run -d --rm --name hapanel-headscale2 --network hapanel-test --ip "$server2" "${labels[@]}" \
    --tmpfs /var/lib/headscale --tmpfs /var/run/headscale \
    -v "$dir/config2:/etc/headscale:ro" -v "$dir/certs2:/certs:ro" "$hs_image" serve >/dev/null
  for _ in $(seq 30); do docker exec hapanel-headscale2 headscale users list >/dev/null 2>&1 && break; sleep 1; done
  docker exec hapanel-headscale2 headscale users create test2 >/dev/null
  uid="$(docker exec hapanel-headscale2 headscale users list -o json | python3 -c 'import json,sys; print(json.load(sys.stdin)[0]["id"])')"
  ( umask 077; docker exec hapanel-headscale2 headscale preauthkeys create --user "$uid" --reusable --expiration 4h \
      | tail -1 > "$dir/authkey2" )
  echo "https://$server2" > "$dir/control2"
  echo "second control server https://$server2"
fi
