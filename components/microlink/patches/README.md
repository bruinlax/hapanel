# MicroLink 2.3.0 with four patches

Everything in this directory's parent is [MicroLink](https://github.com/CamM2325/microlink) 2.3.0 by Cameron Malone, as
published in Espressif's component registry (`camm2325/microlink`, file `camm2325__microlink-v2.3.0.zip`, SHA-256
`ef3d19f01fcf866f40038634afaac391b3a0564df2e3cc98b7a23189ba2adbba`), plus the patches here. MIT licence (`../LICENSE`);
its WireGuard part is BSD-3-Clause (`../components/wireguard_lwip/LICENSE`). The patches are under the same licences.
MicroLink is not made or supported by Tailscale.

`./check.sh file.zip` proves it: the published files plus these patches are exactly what is here. The line ends are the
original's (CRLF).

| Patch | Without it |
|---|---|
| `01-sockets-start-a-session` | A device cannot open the first connection to a peer with an ordinary socket, on any relay. With no session open MicroLink reports the tunnel's link as down, and lwIP then sends packets for 100.x addresses **unencrypted through Wi-Fi or Ethernet**. And if they did reach the tunnel, nothing started a handshake, neither at first nor after the peer had been away for minutes |
| `02-through-the-peers-relay` | A device cannot reach a peer whose home relay is another region, until that peer has contacted the device. Now a second relay connection, to the peer's region, is opened when there is something to send, and closed after a minute without use. One such region at a time |
| `03-announce-the-relay-in-use` | The device announces the relay region set at build time, even if the server does not have it, and then nobody finds it. Now it uses and announces that region if the server offers it, else the server's first |
| `04-waiting-packets-in-psram` | Packets that wait in MicroLink's queues (up to 64 received, 16 to send) are in internal RAM, which a stream of video through the tunnel uses up. Now in PSRAM; without PSRAM, or when it is full, as before |

None of them has been sent upstream. Drop a patch when a release of MicroLink contains it.
