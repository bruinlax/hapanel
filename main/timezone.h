// The time zones to choose from, with their daylight-saving rules (POSIX TZ strings). Pure C, host-tested.
#pragma once
#include <stddef.h>

typedef struct { const char *iana, *label, *posix; } timezone_t;   // iana: the names it stands for, separated by spaces
extern const timezone_t TIMEZONES[];
extern const int TIMEZONE_COUNT;
int timezone_find(const char *iana);   // the row a name such as "America/Los_Angeles" belongs to; -1: not in the list
