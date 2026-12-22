#include "timezone.h"
#include <string.h>

const timezone_t TIMEZONES[] = {
    {"UTC Etc/UTC GMT Etc/GMT", "UTC", "UTC0"},
    {"Pacific/Honolulu", "Hawaii", "HST10"},
    {"America/Anchorage", "Alaska", "AKST9AKDT,M3.2.0,M11.1.0"},
    {"America/Los_Angeles US/Pacific America/Vancouver America/Tijuana", "Pacific (US)", "PST8PDT,M3.2.0,M11.1.0"},
    {"America/Phoenix", "Arizona", "MST7"},
    {"America/Denver US/Mountain America/Boise America/Edmonton", "Mountain (US)", "MST7MDT,M3.2.0,M11.1.0"},
    {"America/Chicago US/Central America/Winnipeg", "Central (US)", "CST6CDT,M3.2.0,M11.1.0"},
    {"America/Mexico_City", "Mexico City", "CST6"},
    {"America/New_York US/Eastern America/Detroit America/Toronto America/Indiana/Indianapolis", "Eastern (US)", "EST5EDT,M3.2.0,M11.1.0"},
    {"America/Halifax", "Atlantic (Canada)", "AST4ADT,M3.2.0,M11.1.0"},
    {"America/Sao_Paulo America/Argentina/Buenos_Aires", "Sao Paulo, Buenos Aires", "<-03>3"},
    {"Europe/London Europe/Belfast", "London", "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Europe/Dublin Europe/Lisbon", "Dublin, Lisbon", "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Europe/Berlin Europe/Paris Europe/Madrid Europe/Rome Europe/Amsterdam Europe/Brussels Europe/Vienna Europe/Zurich "
     "Europe/Stockholm Europe/Oslo Europe/Copenhagen Europe/Prague Europe/Warsaw Europe/Budapest", "Berlin, Paris, Madrid", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Athens Europe/Helsinki Europe/Kyiv Europe/Kiev Europe/Bucharest Europe/Sofia", "Athens, Helsinki", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Africa/Johannesburg", "Johannesburg", "SAST-2"},
    {"Europe/Istanbul", "Istanbul", "<+03>-3"},
    {"Asia/Dubai", "Dubai", "<+04>-4"},
    {"Asia/Kolkata Asia/Calcutta", "India", "IST-5:30"},
    {"Asia/Bangkok Asia/Jakarta Asia/Ho_Chi_Minh Asia/Saigon", "Bangkok, Jakarta", "<+07>-7"},
    {"Asia/Singapore Asia/Shanghai Asia/Hong_Kong Asia/Taipei Asia/Manila Asia/Kuala_Lumpur", "Singapore, Shanghai", "<+08>-8"},
    {"Australia/Perth", "Perth", "AWST-8"},
    {"Asia/Tokyo Asia/Seoul", "Tokyo, Seoul", "JST-9"},
    {"Australia/Adelaide", "Adelaide", "ACST-9:30ACDT,M10.1.0,M4.1.0/3"},
    {"Australia/Brisbane", "Brisbane", "AEST-10"},
    {"Australia/Sydney Australia/Melbourne Australia/Hobart Australia/Canberra", "Sydney, Melbourne", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Pacific/Auckland", "Auckland", "NZST-12NZDT,M9.5.0,M4.1.0/3"},
};
const int TIMEZONE_COUNT = sizeof(TIMEZONES) / sizeof(TIMEZONES[0]);

int timezone_find(const char *iana) {
    size_t n = iana ? strlen(iana) : 0;
    if (!n || strchr(iana, ' ')) return -1;
    for (int i = 0; i < TIMEZONE_COUNT; i++)
        for (const char *p = TIMEZONES[i].iana; p && *p; p = strchr(p, ' ') ? strchr(p, ' ') + 1 : NULL)
            if (!strncmp(p, iana, n) && (p[n] == ' ' || !p[n])) return i;
    return -1;
}
