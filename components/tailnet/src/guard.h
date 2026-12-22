// While the tailnet is on but there is no tunnel yet, packets for 100.64.0.0/10 must not leave through Wi-Fi or Ethernet
// unencrypted. An interface that drops them takes that range, behind the tunnel when there is one.
#pragma once
#include <stdbool.h>

void tailnet_guard(bool on);   // not from lwIP's own task; calling it twice does no harm
