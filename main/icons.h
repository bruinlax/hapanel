// Material Design Icons (Pictogrammers, Apache 2.0) as UTF-8 strings for the fonts in fonts/ (tools/make_fonts.sh).
// mdi_36 has all of these; mdi_96 has microphone, microphone-off, account-voice, dots-horizontal, volume-high,
// alert-circle-outline, cloud-off-outline, view-dashboard, home-assistant, cog and image.
#pragma once
#include "lvgl.h"

LV_FONT_DECLARE(mdi_36);
LV_FONT_DECLARE(mdi_96);

#define MDI_MICROPHONE       "\xF3\xB0\x8D\xAC"
#define MDI_MICROPHONE_OFF   "\xF3\xB0\x8D\xAD"
#define MDI_HOME_ASSISTANT   "\xF3\xB0\x9F\x90"
#define MDI_WIFI_1           "\xF3\xB0\xA4\x9F"
#define MDI_WIFI_2           "\xF3\xB0\xA4\xA2"
#define MDI_WIFI_3           "\xF3\xB0\xA4\xA5"
#define MDI_WIFI_4           "\xF3\xB0\xA4\xA8"
#define MDI_WIFI_NONE        "\xF3\xB0\xA4\xAF"
#define MDI_WIFI_OFF         "\xF3\xB0\x96\xAA"
#define MDI_ETHERNET         "\xF3\xB0\x88\x80"
#define MDI_ALERT            "\xF3\xB0\x97\x96"
#define MDI_CHECK            "\xF3\xB0\x97\xA1"
#define MDI_ACCESS_POINT     "\xF3\xB0\x80\x83"
#define MDI_VOLUME           "\xF3\xB0\x95\xBE"
#define MDI_ACCOUNT_VOICE    "\xF3\xB0\x97\x8B"
#define MDI_DOTS             "\xF3\xB0\x87\x98"
#define MDI_CLOUD_OFF        "\xF3\xB0\x85\xA4"
#define MDI_COG              "\xF3\xB0\x92\x93"
#define MDI_BACK             "\xF3\xB0\x81\x8D"
#define MDI_REFRESH          "\xF3\xB0\x91\x90"
#define MDI_LOCK             "\xF3\xB0\x8C\xBE"
#define MDI_EYE              "\xF3\xB0\x88\x88"
#define MDI_EYE_OFF          "\xF3\xB0\x88\x89"
#define MDI_CHEVRON          "\xF3\xB0\x85\x82"
#define MDI_VPN              "\xF3\xB0\x96\x82"
#define MDI_CLOCK            "\xF3\xB0\x85\x90"   // clock-outline
#define MDI_SLEEP            "\xF3\xB0\x92\xB2"   // sleep
#define MDI_INFO             "\xF3\xB0\x8B\xBD"
#define MDI_DELETE           "\xF3\xB0\xA7\xA7"
#define MDI_FULLSCREEN_EXIT  "\xF3\xB0\x8A\x94"
#define MDI_CLOSE            "\xF3\xB0\x85\x96"
#define MDI_ROBOT            "\xF3\xB0\x9A\xA9"
#define MDI_HOME             "\xF3\xB0\x8B\x9C"
#define MDI_DASHBOARD        "\xF3\xB0\x95\xAE"   // view-dashboard
#define MDI_LINK             "\xF3\xB0\x8C\xB7"
#define MDI_LINK_OFF         "\xF3\xB0\x8C\xB8"
#define MDI_IMAGE                "\xF3\xB0\x8B\xA9"
#define MDI_PLAY                 "\xF3\xB0\x90\x8A"
#define MDI_PAUSE                "\xF3\xB0\x8F\xA4"
#define MDI_PREVIOUS             "\xF3\xB0\x92\xAE"   // skip-previous
#define MDI_NEXT                 "\xF3\xB0\x92\xAD"   // skip-next
#define MDI_GRID                 "\xF3\xB0\x95\xB0"   // view-grid
#define MDI_SHUFFLE              "\xF3\xB0\x92\x9D"
#define MDI_CARD                 "\xF3\xB0\x9F\x9C"   // micro-sd
#define MDI_PLUS                 "\xF3\xB0\x90\x95"
#define MDI_BRIGHTNESS           "\xF3\xB0\x83\xA0"   // brightness-7: a sun
#define MDI_CELLPHONE            "\xF3\xB0\x84\x9C"
