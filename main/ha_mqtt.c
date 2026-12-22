// The panel's Home Assistant MQTT surface without the network: topics, discovery, state and command parsing.
// See ha_mqtt.h. Pure C over cJSON (host tests in test/host/test_ha_mqtt.c).
#include "ha_mqtt.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

// ---------------------------------------------------------------- commands
const char *panel_cmd_name(panel_cmd_kind_t kind)
{
    return kind >= 0 && kind < PANEL_CMD_COUNT ? HA_MQTT_COMMANDS[kind].name : "?";
}

static bool printable(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) return false;   // UTF-8 bytes (>= 0x80) are fine
    }
    return true;
}

// "45", " 45 ", "45.0" (Home Assistant's number entity may send a float). False for anything else.
static bool parse_int(const char *p, size_t len, int *out)
{
    char buf[16];
    while (len && isspace((unsigned char)*p)) { p++; len--; }
    while (len && isspace((unsigned char)p[len - 1])) len--;
    if (!len || len >= sizeof(buf)) return false;
    memcpy(buf, p, len);
    buf[len] = 0;
    char *end;
    double v = strtod(buf, &end);
    if (end == buf || *end) return false;
    if (v < -1e6 || v > 1e6) return false;
    *out = (int)(v < 0 ? v - 0.5 : v + 0.5);
    return true;
}

bool panel_cmd_parse(const char *name, const char *payload, size_t len, panel_cmd_t *out)
{
    if (!name || !out || (!payload && len)) return false;
    int k;
    for (k = 0; k < PANEL_CMD_COUNT; k++)
        if (!strcmp(name, HA_MQTT_COMMANDS[k].name)) break;
    if (k == PANEL_CMD_COUNT) return false;
    const ha_mqtt_cmd_spec_t *spec = &HA_MQTT_COMMANDS[k];
    memset(out, 0, sizeof(*out));
    out->kind = (panel_cmd_kind_t)k;
    switch (spec->payload) {
    case HA_PAYLOAD_NONE:
        return true;                                   // a button's "PRESS", or nothing
    case HA_PAYLOAD_ON_OFF:
        if (len == 2 && !strncasecmp(payload, "ON", 2)) { out->value = 1; return true; }
        if (len == 3 && !strncasecmp(payload, "OFF", 3)) { out->value = 0; return true; }
        return false;
    case HA_PAYLOAD_INT:
        if (!parse_int(payload, len, &out->value)) return false;
        return out->value >= spec->min && out->value <= spec->max;
    case HA_PAYLOAD_TEXT:
    case HA_PAYLOAD_URL: {
        while (len && isspace((unsigned char)*payload)) { payload++; len--; }
        while (len && isspace((unsigned char)payload[len - 1])) len--;
        size_t max = spec->max > 0 ? (size_t)spec->max : sizeof(out->text) - 1;
        if (max > sizeof(out->text) - 1) max = sizeof(out->text) - 1;
        if (!len || len > max || !printable(payload, len)) return false;
        if (spec->payload == HA_PAYLOAD_URL) {
            bool http = len > 7 && !strncmp(payload, "http://", 7), https = len > 8 && !strncmp(payload, "https://", 8);
            if (!http && !https) return false;
            for (size_t i = 0; i < len; i++)
                if (payload[i] == ' ') return false;
        }
        memcpy(out->text, payload, len);
        out->text[len] = 0;
        return true;
    }
    }
    return false;
}

// ---------------------------------------------------------------- names and topics
bool ha_mqtt_valid_name(const char *name)
{
    if (!name) return false;
    size_t len = strlen(name);
    return len >= 1 && len <= 40 && printable(name, len) && !isspace((unsigned char)name[0]);
}

bool ha_mqtt_valid_uri(const char *uri)
{
    if (!uri) return false;
    const char *p;
    if (!strncmp(uri, "mqtt://", 7)) p = uri + 7;
    else if (!strncmp(uri, "mqtts://", 8)) p = uri + 8;
    else return false;
    const char *host = p;
    while (*p && (isalnum((unsigned char)*p) || *p == '.' || *p == '-')) p++;
    if (p == host || p - host > 253) return false;
    if (*p == ':') {
        p++;
        const char *port = p;
        long v = 0;
        while (isdigit((unsigned char)*p) && p - port < 6) v = v * 10 + (*p++ - '0');
        if (p == port || v < 1 || v > 65535) return false;
    }
    return *p == 0;                                    // nothing else: no user:password@, no path
}

void ha_mqtt_id_from_mac(const unsigned char mac[6], char out[HA_MQTT_ID_LEN])
{
    snprintf(out, HA_MQTT_ID_LEN, "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static bool valid_id(const char *id)
{
    if (!id || strlen(id) != HA_MQTT_ID_LEN - 1) return false;
    for (const char *p = id; *p; p++)
        if (!isdigit((unsigned char)*p) && !(*p >= 'a' && *p <= 'f')) return false;
    return true;
}

bool ha_mqtt_topic(const char *id, const char *leaf, char *out, size_t size)
{
    if (!valid_id(id) || !leaf) return false;
    int n = snprintf(out, size, HA_MQTT_TOPIC_ROOT "/%s/%s", id, leaf);
    return n > 0 && (size_t)n < size;
}

bool ha_mqtt_discovery_topic(const char *id, char *out, size_t size)
{
    if (!valid_id(id)) return false;
    int n = snprintf(out, size, HA_MQTT_DISCOVERY_PREFIX "/device/" HA_MQTT_TOPIC_ROOT "/%s/config", id);
    return n > 0 && (size_t)n < size;
}

bool ha_mqtt_command_of(const char *id, const char *topic, size_t topic_len, char *name, size_t size)
{
    char prefix[HA_MQTT_TOPIC_MAX];
    if (!topic || !ha_mqtt_topic(id, "cmd/", prefix, sizeof(prefix))) return false;
    size_t pl = strlen(prefix);
    if (topic_len <= pl || strncmp(topic, prefix, pl)) return false;
    size_t n = topic_len - pl;
    if (n >= size || memchr(topic + pl, '/', n)) return false;
    memcpy(name, topic + pl, n);
    name[n] = 0;
    return true;
}

// ---------------------------------------------------------------- discovery and state
static void add_topic(cJSON *o, const char *key, const char *id, const char *leaf)
{
    char t[HA_MQTT_TOPIC_MAX];
    if (ha_mqtt_topic(id, leaf, t, sizeof(t))) cJSON_AddStringToObject(o, key, t);
}

static void add_command_topic(cJSON *o, const char *key, const char *id, const char *command)
{
    char leaf[64];
    snprintf(leaf, sizeof(leaf), "cmd/%s", command);
    add_topic(o, key, id, leaf);
}

static void add_value_template(cJSON *o, const char *key, const char *field)
{
    char tpl[96];
    snprintf(tpl, sizeof(tpl), "{{ value_json.%s }}", field);
    cJSON_AddStringToObject(o, key, tpl);
}

static cJSON *component(const ha_mqtt_entity_spec_t *e, const ha_mqtt_device_t *dev)
{
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "p", e->platform);
    bool removed = (e->only_with_camera && !dev->camera) || (e->options_views && dev->n_views <= 0);
    if (removed) return c;                             // {"p": ...} alone: Home Assistant removes the entity
    char uid[64];
    snprintf(uid, sizeof(uid), HA_MQTT_TOPIC_ROOT "_%s_%s", dev->id, e->key);
    cJSON_AddStringToObject(c, "name", e->name);
    cJSON_AddStringToObject(c, "uniq_id", uid);
    if (e->icon) cJSON_AddStringToObject(c, "ic", e->icon);
    if (e->command) add_command_topic(c, "cmd_t", dev->id, e->command);
    bool light = !strcmp(e->platform, "light");
    if (e->state_field) {
        add_topic(c, "stat_t", dev->id, "state");
        add_value_template(c, light ? "stat_val_tpl" : "val_tpl", e->state_field);
    }
    if (light) {
        cJSON_AddStringToObject(c, "pl_on", "ON");
        cJSON_AddStringToObject(c, "pl_off", "OFF");
    }
    if (e->brightness_command) {
        add_command_topic(c, "bri_cmd_t", dev->id, e->brightness_command);
        add_topic(c, "bri_stat_t", dev->id, "state");
        add_value_template(c, "bri_val_tpl", e->brightness_field);
        cJSON_AddNumberToObject(c, "bri_scl", 100);
    }
    if (e->has_range) {
        cJSON_AddNumberToObject(c, "min", e->min);
        cJSON_AddNumberToObject(c, "max", e->max);
        cJSON_AddStringToObject(c, "mode", "slider");
    }
    if (e->unit) cJSON_AddStringToObject(c, "unit_of_meas", e->unit);
    if (!strcmp(e->platform, "button")) cJSON_AddStringToObject(c, "pl_prs", "PRESS");
    if (e->image) add_topic(c, "t", dev->id, e->image);
    if (e->options_views) {
        cJSON *opts = cJSON_AddArrayToObject(c, "options");
        for (int i = 0; i < dev->n_views; i++)
            if (dev->views[i] && dev->views[i][0]) cJSON_AddItemToArray(opts, cJSON_CreateString(dev->views[i]));
    }
    return c;
}

char *ha_mqtt_discovery(const ha_mqtt_device_t *dev)
{
    if (!dev || !valid_id(dev->id) || !ha_mqtt_valid_name(dev->name)) return NULL;
    cJSON *root = cJSON_CreateObject();
    char ident[32];
    snprintf(ident, sizeof(ident), HA_MQTT_TOPIC_ROOT "_%s", dev->id);
    cJSON *d = cJSON_AddObjectToObject(root, "dev");
    cJSON *ids = cJSON_AddArrayToObject(d, "ids");
    cJSON_AddItemToArray(ids, cJSON_CreateString(ident));
    cJSON_AddStringToObject(d, "name", dev->name);
    cJSON_AddStringToObject(d, "mf", "hapanel");
    cJSON_AddStringToObject(d, "mdl", "hapanel");
    if (dev->sw_version) cJSON_AddStringToObject(d, "sw", dev->sw_version);
    cJSON *o = cJSON_AddObjectToObject(root, "o");
    cJSON_AddStringToObject(o, "name", "hapanel");
    if (dev->sw_version) cJSON_AddStringToObject(o, "sw", dev->sw_version);
    if (!dev->no_availability) add_topic(root, "avty_t", dev->id, "status");
    cJSON *cmps = cJSON_AddObjectToObject(root, "cmps");
    for (int i = 0; i < HA_MQTT_ENTITY_COUNT; i++)
        cJSON_AddItemToObject(cmps, HA_MQTT_ENTITIES[i].key, component(&HA_MQTT_ENTITIES[i], dev));
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

char *ha_mqtt_state(const panel_state_t *st)
{
    if (!st) return NULL;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "view", st->view ? st->view : "");
    cJSON_AddStringToObject(root, "screen", st->screen_on ? "ON" : "OFF");
    cJSON_AddNumberToObject(root, "brightness", st->brightness < 0 ? 0 : st->brightness > 100 ? 100 : st->brightness);
    cJSON_AddNumberToObject(root, "volume", st->volume < 0 ? 0 : st->volume > 100 ? 100 : st->volume);
    cJSON_AddStringToObject(root, "camera", st->camera_live ? "ON" : "OFF");
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}
