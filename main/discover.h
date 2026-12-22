// Finding Home Assistant on the local network (mDNS service _home-assistant._tcp), to offer on the phone page.
#pragma once

void discover_start(void);
// Addresses found so far ("http://192.168.1.10:8123"), most recent query; returns the count.
int discover_list(char out[][64], int max);
