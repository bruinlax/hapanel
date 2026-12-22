// Host tests for ha_mqtt.c: commands, names, topics, the discovery and state messages. Invented values only.
// Run with test/host/run_ha_mqtt.sh. With an argument DIR, it also writes the messages it builds to DIR (the Python
// package's tests check them against spec/ha-mqtt.json).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ha_mqtt.h"
#include "cJSON.h"

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_STR(a, b) do { checks++; if (strcmp((a), (b))) { failures++; printf("FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b)); } } while (0)

static bool parse(const char *name, const char *payload, panel_cmd_t *c)
{
    return panel_cmd_parse(name, payload, payload ? strlen(payload) : 0, c);
}

static void test_commands(void)
{
    panel_cmd_t c;
    CHECK(parse("brightness", "40", &c) && c.kind == PANEL_CMD_BRIGHTNESS && c.value == 40);
    CHECK(parse("brightness", " 40.0 ", &c) && c.value == 40);
    CHECK(parse("volume", "100", &c) && c.kind == PANEL_CMD_VOLUME && c.value == 100);
    CHECK(!parse("volume", "101", &c));
    CHECK(!parse("volume", "-1", &c));
    CHECK(!parse("volume", "loud", &c));
    CHECK(!parse("volume", "", &c));
    CHECK(parse("screen", "ON", &c) && c.kind == PANEL_CMD_SCREEN && c.value == 1);
    CHECK(parse("screen", "off", &c) && c.value == 0);
    CHECK(!parse("screen", "maybe", &c));
    CHECK(parse("view", "Living room", &c) && c.kind == PANEL_CMD_VIEW);
    CHECK_STR(c.text, "Living room");
    CHECK(!parse("view", "", &c));
    CHECK(!parse("view", "bad\nline", &c));
    CHECK(!parse("view", "0123456789012345678901234567890123456789X", &c));   // 41 > 40
    CHECK(parse("say", "  Dinner is ready  ", &c) && c.kind == PANEL_CMD_SAY);
    CHECK_STR(c.text, "Dinner is ready");
    CHECK(parse("play", "http://192.168.1.50:8123/local/chime.wav", &c) && c.kind == PANEL_CMD_PLAY);
    CHECK(parse("play", "https://example.com/a.wav", &c));
    CHECK(!parse("play", "ftp://example.com/a.wav", &c));
    CHECK(!parse("play", "http://", &c));
    CHECK(!parse("play", "http://example.com/a b.wav", &c));
    CHECK(parse("wake", "PRESS", &c) && c.kind == PANEL_CMD_WAKE);
    CHECK(parse("stop", "PRESS", &c) && c.kind == PANEL_CMD_STOP);
    CHECK(parse("snapshot", NULL, &c) && c.kind == PANEL_CMD_SNAPSHOT);
    CHECK(!parse("microphone", "ON", &c));
    CHECK(!parse("listen", "ON", &c));
    CHECK(!parse("", "x", &c));
    CHECK_STR(panel_cmd_name(PANEL_CMD_SAY), "say");
}

static void test_names(void)
{
    CHECK(ha_mqtt_valid_uri("mqtt://homeassistant.local"));
    CHECK(ha_mqtt_valid_uri("mqtt://192.168.1.50:1883"));
    CHECK(ha_mqtt_valid_uri("mqtts://broker.example.com:8883"));
    CHECK(!ha_mqtt_valid_uri("mqtt://user:secret@192.168.1.50"));
    CHECK(!ha_mqtt_valid_uri("mqtt://192.168.1.50/path"));
    CHECK(!ha_mqtt_valid_uri("mqtt://192.168.1.50:0"));
    CHECK(!ha_mqtt_valid_uri("mqtt://192.168.1.50:70000"));
    CHECK(!ha_mqtt_valid_uri("http://192.168.1.50"));
    CHECK(!ha_mqtt_valid_uri("mqtt://"));
    CHECK(!ha_mqtt_valid_uri(NULL));
    CHECK(ha_mqtt_valid_name("Kitchen panel"));
    CHECK(!ha_mqtt_valid_name(""));
    CHECK(!ha_mqtt_valid_name(" leading"));
    CHECK(!ha_mqtt_valid_name("tab\there"));
    CHECK(!ha_mqtt_valid_name("01234567890123456789012345678901234567890"));   // 41

    const unsigned char mac[6] = {0xa1, 0xb2, 0xc3, 0xd4, 0xe5, 0xf6};
    char id[HA_MQTT_ID_LEN], t[HA_MQTT_TOPIC_MAX], name[32];
    ha_mqtt_id_from_mac(mac, id);
    CHECK_STR(id, "a1b2c3d4e5f6");
    CHECK(ha_mqtt_topic(id, "state", t, sizeof(t)));
    CHECK_STR(t, "hapanel/a1b2c3d4e5f6/state");
    CHECK(!ha_mqtt_topic("A1B2C3D4E5F6", "state", t, sizeof(t)));
    CHECK(!ha_mqtt_topic("a1b2", "state", t, sizeof(t)));
    CHECK(!ha_mqtt_topic(id, "state", t, 10));
    CHECK(ha_mqtt_discovery_topic(id, t, sizeof(t)));
    CHECK_STR(t, "homeassistant/device/hapanel/a1b2c3d4e5f6/config");
    const char *ct = "hapanel/a1b2c3d4e5f6/cmd/view";
    CHECK(ha_mqtt_command_of(id, ct, strlen(ct), name, sizeof(name)));
    CHECK_STR(name, "view");
    const char *other = "hapanel/000000000000/cmd/view";
    CHECK(!ha_mqtt_command_of(id, other, strlen(other), name, sizeof(name)));
    const char *deep = "hapanel/a1b2c3d4e5f6/cmd/view/x";
    CHECK(!ha_mqtt_command_of(id, deep, strlen(deep), name, sizeof(name)));
    const char *bare = "hapanel/a1b2c3d4e5f6/cmd/";
    CHECK(!ha_mqtt_command_of(id, bare, strlen(bare), name, sizeof(name)));
}

static const cJSON *cmp(const cJSON *root, const char *key)
{
    return cJSON_GetObjectItem(cJSON_GetObjectItem(root, "cmps"), key);
}

static void write_file(const char *dir, const char *name, const char *text)
{
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (f) { fputs(text, f); fclose(f); }
}

static void test_discovery(const char *dump)
{
    const char *views[] = {"Home", "Cameras", "Living room"};
    ha_mqtt_device_t dev = {.id = "a1b2c3d4e5f6", .name = "Kitchen panel", .sw_version = "0.6.0",
                            .views = views, .n_views = 3, .camera = false};
    char *s = ha_mqtt_discovery(&dev);
    CHECK(s != NULL);
    if (!s) return;
    write_file(dump, "discovery-camera-off.json", s);
    cJSON *root = cJSON_Parse(s);
    CHECK(root != NULL);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "dev"), "name")), "Kitchen panel");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(root, "avty_t")), "hapanel/a1b2c3d4e5f6/status");
    const cJSON *view = cmp(root, "view");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(view, "p")), "select");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(view, "cmd_t")), "hapanel/a1b2c3d4e5f6/cmd/view");
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(view, "options")) == 3);
    const cJSON *screen = cmp(root, "screen");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(screen, "bri_cmd_t")), "hapanel/a1b2c3d4e5f6/cmd/brightness");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(screen, "stat_val_tpl")), "{{ value_json.screen }}");
    // camera off: the camera entities are sent as {"p": ...} only, which removes them
    CHECK(cJSON_GetArraySize((cJSON *)cmp(root, "camera")) == 1);
    CHECK(cJSON_GetArraySize((cJSON *)cmp(root, "snapshot")) == 1);
    CHECK(strstr(s, "/camera\"") == NULL);
    CHECK(strstr(s, "microphone") == NULL && strstr(s, "listen") == NULL);
    cJSON_Delete(root);
    free(s);

    dev.camera = true;
    s = ha_mqtt_discovery(&dev);
    write_file(dump, "discovery-camera-on.json", s);
    root = cJSON_Parse(s);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(cmp(root, "camera"), "t")), "hapanel/a1b2c3d4e5f6/camera");
    CHECK(cJSON_GetObjectItem(cmp(root, "snapshot"), "cmd_t") != NULL);
    cJSON_Delete(root);
    free(s);

    dev.no_availability = true;                        // through Home Assistant: no status topic
    s = ha_mqtt_discovery(&dev);
    write_file(dump, "discovery-via-ha.json", s);
    root = cJSON_Parse(s);
    CHECK(cJSON_GetObjectItem(root, "avty_t") == NULL);
    cJSON_Delete(root);
    free(s);
    dev.no_availability = false;

    dev.n_views = 0;                                   // no views yet: no View select
    s = ha_mqtt_discovery(&dev);
    root = cJSON_Parse(s);
    CHECK(cJSON_GetArraySize((cJSON *)cmp(root, "view")) == 1);
    cJSON_Delete(root);
    free(s);

    dev.name = "";
    CHECK(ha_mqtt_discovery(&dev) == NULL);
    dev.name = "Kitchen panel";
    dev.id = "nothex000000";
    CHECK(ha_mqtt_discovery(&dev) == NULL);

    panel_state_t st = {.view = "Cameras", .screen_on = true, .brightness = 140, .volume = 45, .camera_live = false};
    s = ha_mqtt_state(&st);
    write_file(dump, "state.json", s);
    CHECK_STR(s, "{\"view\":\"Cameras\",\"screen\":\"ON\",\"brightness\":100,\"volume\":45,\"camera\":\"OFF\"}");
    free(s);
}

int main(int argc, char **argv)
{
    test_commands();
    test_names();
    test_discovery(argc > 1 ? argv[1] : NULL);
    printf("ha_mqtt: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
