#include "esp_attr.h"
#include "web.h"
#include "agent.h"
#include "agent_keys.h"
#include "assist.h"
#include "clock.h"
#include "ha_auth.h"
#include "discover.h"
#include "dash.h"
#include "tailnet.h"
#include "openai.h"
#include "camera_view.h"
#include "camera_src.h"
#include "mqtt_link.h"
#include "ha_ws.h"
#include "net.h"
#include "oauth.h"
#include "photo_store.h"
#include "status.h"
#include "web_auth.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "psa/crypto.h"

static const char *HEAD =
    "<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>hapanel</title><style>body{font-family:system-ui,sans-serif;max-width:34rem;margin:1.5rem auto;"
    "padding:0 1rem;color:#1c1c1c}h1{font-size:1.4rem}label{display:block;margin:.8rem 0 .3rem}input,select{width:100%;"
    "box-sizing:border-box;padding:.6rem;font-size:1rem}button{margin-top:1rem;padding:.7rem 1.2rem;font-size:1rem;"
    "background:#03a9f4;color:#fff;border:0;border-radius:.4rem}.box{border:1px solid #ddd;border-radius:.5rem;"
    "padding:1rem;margin:1rem 0}summary{cursor:pointer;margin:.8rem 0;color:#03a9f4}textarea{width:100%;box-sizing:border-box;font:1rem monospace;padding:.6rem}.chip{display:inline-block;width:auto;margin:.2rem .4rem .2rem 0;padding:.4rem .8rem;background:#2a333d}.btn{display:block;text-align:center;padding:.8rem;background:#2a333d;color:#fff;border-radius:8px;text-decoration:none}.muted{color:#666;font-size:.9rem}.bad{color:#b00020}.ok{border-color:#2e7d32;background:#e8f5e9;color:#1b5e20}.err{border-color:#b00020;background:#fdecea;color:#b00020}.link{background:none;color:#03a9f4;padding:0;margin:0}.row{display:flex;flex-wrap:wrap;align-items:center;gap:.4rem;border-bottom:1px solid #ddd;padding:.5rem 0}.row>span{flex:1;min-width:12rem}a.chip{color:#fff;text-decoration:none;border-radius:8px}</style>";
static uint32_t now_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }

// Work that waits on Home Assistant (checking a pasted token, finishing a browser sign-in) runs in a short-lived task
// of its own: the web server has one task, and a slow or unreachable Home Assistant must not stall every page. The
// page reloads itself until the outcome is there.
typedef enum { JOB_TOKEN, JOB_SIGNIN } job_kind_t;
static struct {
    volatile bool running, done;
    job_kind_t kind;
    bool ok;
    const char *why;
    char url[160], secret[1024], state[64];
} job;

static void job_task(void *arg) {
    (void)arg;
    const char *why = "Something went wrong. Try again.";
    bool ok = job.kind == JOB_TOKEN ? ha_auth_set_token(job.url, job.secret, &why)
                                    : ha_auth_finish(job.secret, job.state, &why);
    memset(job.secret, 0, sizeof(job.secret));
    if (ok && job.kind == JOB_SIGNIN) ha_ws_reconnect();
    job.ok = ok;
    job.why = why;
    job.done = true;
    job.running = false;
    vTaskDelete(NULL);
}

// Takes url and secret (copied, then wiped by the caller). False when another one is still running.
static bool start_job(job_kind_t kind, const char *url, const char *secret, const char *state) {
    if (job.running) return false;
    job.kind = kind;
    job.done = false;
    snprintf(job.url, sizeof(job.url), "%s", url ? url : "");
    snprintf(job.secret, sizeof(job.secret), "%s", secret);
    snprintf(job.state, sizeof(job.state), "%s", state ? state : "");
    job.running = true;
    if (xTaskCreate(job_task, "webjob", 8192, NULL, 4, NULL) != pdPASS) {
        memset(job.secret, 0, sizeof(job.secret));
        job.running = false;
        return false;
    }
    return true;
}

// Escape text for HTML.
static void esc(httpd_req_t *req, const char *s) {
    char buf[64]; size_t n = 0;
    for (; *s; s++) {
        const char *r = NULL;
        switch (*s) { case '<': r = "&lt;"; break; case '>': r = "&gt;"; break; case '&': r = "&amp;"; break;
                      case '"': r = "&quot;"; break; case '\'': r = "&#39;"; break; }
        size_t need = r ? strlen(r) : 1;
        if (n + need >= sizeof(buf)) { httpd_resp_send_chunk(req, buf, n); n = 0; }
        if (r) { memcpy(buf + n, r, need); n += need; } else buf[n++] = *s;
    }
    if (n) httpd_resp_send_chunk(req, buf, n);
}
// An empty chunk would end the response early (it is the end-of-body marker), so empty strings are skipped.
static void raw(httpd_req_t *req, const char *s, size_t n) { if (n) httpd_resp_send_chunk(req, s, n); }
// On a signed-in page every form gets the session's form token right after its <form ...> tag (each tag is whole
// inside one string here), so no POST can come from a form another site made.
static bool with_csrf;
static void out(httpd_req_t *req, const char *s) {
    const char *f;
    while (with_csrf && (f = strstr(s, "<form")) && strchr(f, '>')) {
        const char *end = strchr(f, '>') + 1;
        raw(req, s, end - s);
        char hidden[80], token[33];
        web_auth_csrf(token);
        snprintf(hidden, sizeof(hidden), "<input type=hidden name=csrf value=%s>", token);
        raw(req, hidden, strlen(hidden));
        s = end;
    }
    raw(req, s, strlen(s));
}
static void begin_to(httpd_req_t *req, bool signed_in, int refresh_s, const char *refresh_url) {
    with_csrf = signed_in;
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    // same-origin, not no-referrer: with no-referrer browsers send "Origin: null" on the page's own forms, and every
    // POST would be refused as coming from another page. Other sites still get no Referer from this page.
    httpd_resp_set_hdr(req, "Referrer-Policy", "same-origin");
    out(req, HEAD);
    if (refresh_s) {
        char m[80];
        snprintf(m, sizeof(m), "<meta http-equiv=refresh content='%d;url=%s'>", refresh_s, refresh_url);
        out(req, m);
    }
    out(req, "</head><body><h1>hapanel</h1>");
}
static void begin(httpd_req_t *req, bool signed_in, int refresh_s) { begin_to(req, signed_in, refresh_s, "/"); }
static esp_err_t finish(httpd_req_t *req) { out(req, "</body></html>"); return httpd_resp_send_chunk(req, NULL, 0); }

// The device URL as the browser reached it ("http://" + Host header). Only plain host[:port] is accepted.
static bool device_base(httpd_req_t *req, char *outb, size_t size) {
    char host[80];
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK || !host[0]) return false;
    for (char *p = host; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-' && *p != ':' && *p != '[' && *p != ']') return false;
    return (size_t)snprintf(outb, size, "http://%s", host) < size;
}

static const char *ha_words(ha_state_t s) {
    switch (s) {
    case HA_CONNECTED: return "Connected";
    case HA_CONNECTING: return "Connecting";
    case HA_SIGNING_IN: return "Waiting for sign-in";
    case HA_AUTH_FAILED: return "Sign-in refused: sign in again";
    case HA_UNREACHABLE: return "Cannot reach Home Assistant";
    default: return "Not signed in";
    }
}

// "Home Assistant devices (MQTT)": off, through Home Assistant (recommended), or an own broker. The password is never
// shown: only whether one is stored.
static void mqtt_box(httpd_req_t *req, const char *open_attr) {
    char uri[128], user[64], name[48];
    mqtt_link_settings(uri, sizeof(uri), user, sizeof(user), name, sizeof(name));
    bool via = mqtt_link_via_home_assistant(), own = !via && uri[0];
    out(req, "<div class=box><b>The panel as a device in Home Assistant</b><p>");
    out(req, via ? "Through Home Assistant: " : own ? "Own MQTT broker: " : "Off. ");
    if (via || own) esc(req, mqtt_link_status());
    out(req, "</p><p class=muted>Lets automations show a view, wake the screen, set the volume or speak. Needs "
             "Home Assistant's MQTT integration.</p>");
    out(req, "<form method=post action=/mqtt><input type=hidden name=mode value=ha><label>Device name</label>"
             "<input name=name maxlength=40 value='");
    esc(req, name[0] ? name : "Panel");
    out(req, "'><button>");
    out(req, via ? "Save" : "Turn on through Home Assistant (recommended)");
    out(req, "</button><p class=muted>Uses this panel's Home Assistant sign-in, which must be an administrator's.</p></form>");
    out(req, "<details"); out(req, own ? open_attr : ""); out(req, "><summary>Use my own MQTT broker</summary>"
             "<form method=post action=/mqtt><input type=hidden name=mode value=broker><label>Broker address</label>"
             "<input name=uri autocapitalize=off placeholder='mqtt://192.168.1.10:1883' value='");
    esc(req, own ? uri : "");
    out(req, "'><label>User name</label><input name=user autocapitalize=off value='");
    esc(req, user);
    out(req, "'><label>Password</label><input name=pass type=password autocomplete=off placeholder='");
    out(req, mqtt_link_has_password() ? "a password is stored (empty keeps it)" : "");
    out(req, "'><label>Device name</label><input name=name maxlength=40 value='");
    esc(req, name[0] ? name : "Panel");
    out(req, "'><button>Save broker</button></form></details>");
    if (via || own) out(req, "<form method=post action=/mqtt><input type=hidden name=mode value=off><button class=chip>Turn off</button></form>");
    out(req, "</div>");
}

// "Remote access (Tailscale)": off until the owner joins with an auth key they made. The key is never shown again.
static void tailnet_box(httpd_req_t *req) {
    out(req, "<div class=box><b>Remote access (Tailscale)</b><p>");
    char tip[16];
    tailnet_ip(tip, sizeof(tip));
    const char *ts = tailnet_state();
    if (!tailnet_on()) out(req, "Off.");
    else {
        out(req, !strcmp(ts, "connected") ? "Connected to " : !strcmp(ts, "key-refused") ? "The key was refused by " :
                 !strcmp(ts, "error") ? "Cannot reach (still trying) " : "Joining ");
        esc(req, tailnet_control());
        if (tip[0]) { out(req, " as "); esc(req, tip); }
        out(req, ".");
    }
    out(req, "</p>");
    if (tailnet_on())
        out(req, "<form method=post action=/tailnet><input type=hidden name=do value=off><button class=chip>Turn off"
                 "</button></form><form method=post action=/tailnet><input type=hidden name=do value=forget>"
                 "<button class=chip>Forget this panel's tailnet identity</button></form>");
    else
        out(req, "<details><summary>Join a tailnet</summary><form method=post action=/tailnet>"
                 "<input type=hidden name=do value=join>"
                 "<p class=muted>In your Tailscale admin console (or with headscale preauthkeys create), make a "
                 "pre-approved auth key, ideally tagged so the panel does not expire. The key is used once and "
                 "then deleted from the panel.</p>"
                 "<label>Headscale address (leave empty for Tailscale)</label><input name=control "
                 "autocapitalize=off autocorrect=off placeholder='https://headscale.example.com'>"
                 "<label>Auth key</label><input name=key type=password required autocomplete=off>"
                 "<button>Join</button></form><p class=muted>Then use Home Assistant's 100.x address; names "
                 "(MagicDNS) do not work on the panel.</p></details>");
    out(req, "</div>");
}

// After a new token or "Test again" the page does not wait in the handler (the web server has one task): it
// reloads every second until the connection attempt has an outcome, at most 15 s.
static struct { bool on, saved; unsigned from; uint32_t until; } check;
static char result[300];
static bool check_result(void) {
    status_t s; status_get(&s);
    const char *tail = check.saved ? " Token saved." : "";
    if (s.ha == HA_CONNECTED && s.ha_user[0])
        snprintf(result, sizeof(result), "Connected to Home Assistant at %s as %s.%s", s.ha_url, s.ha_user, tail);
    else if (s.ha == HA_CONNECTED) snprintf(result, sizeof(result), "Connected to Home Assistant at %s.%s", s.ha_url, tail);
    else if (s.ha == HA_AUTH_FAILED)
        snprintf(result, sizeof(result), "Home Assistant at %s refused the token. Make a new one and paste it below.", s.ha_url);
    else if (s.ha == HA_UNREACHABLE)
        snprintf(result, sizeof(result), "The panel cannot reach Home Assistant at %s. Check the address and that Home "
                 "Assistant is running.", s.ha_url);
    else snprintf(result, sizeof(result), "%sThe panel is still connecting to %s. Tap Test again in a moment.",
                  check.saved ? "Token saved. " : "", s.ha_url);
    return s.ha == HA_CONNECTED;
}

static void start_check(bool saved) {
    check.from = ha_ws_attempts();
    check.saved = saved;
    check.until = now_s() + 15;
    check.on = true;
    ha_ws_reconnect();
}

static esp_err_t see_other(httpd_req_t *req, const char *where) {
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", where);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, NULL, 0);
}

// Which of Home Assistant's dashboards the panel shows (the list comes with the dashboard, once connected).
static void board_box(httpd_req_t *req) {
    static EXT_RAM_BSS_ATTR dash_board_t b[DASH_MAX_BOARDS];   // one request at a time
    int n = dash_boards(b, DASH_MAX_BOARDS);
    if (!n) return;
    char chosen[48];
    dash_chosen(chosen, sizeof(chosen));
    out(req, "<form class=box method=post action=/dashboard><b>Dashboard on the panel</b><select name=board>");
    for (int i = 0; i < n; i++) {
        out(req, "<option value='"); esc(req, b[i].url_path); out(req, "'");
        if (!strcmp(b[i].url_path, chosen)) out(req, " selected");
        out(req, ">"); esc(req, b[i].title); out(req, "</option>");
    }
    out(req, "</select><button>Show this dashboard</button></form>");
}

// Where live video comes from, when not from the camera's own entity (camera_src.h).
static void live_box(httpd_req_t *req) {
    static EXT_RAM_BSS_ATTR char map[CAMERA_MAP_MAX];
    camera_map(map, sizeof(map));
    out(req, "<form class=box method=post action=/live><details><summary>Live video sources</summary><p class=muted>Optional, one a line: "
             "camera.drive=camera.drive_hd, or camera.drive=http://address:1984/api/stream.mjpeg?src=drive (MJPEG).</p>"
             "<textarea name=map rows=3>");
    esc(req, map);
    out(req, "</textarea><button>Save</button></details></form>");
}

// ---------------------------------------------------------------- assistants: docs/AGENT.md
extern const uint8_t mcp_zip[] asm("_binary_hapanel_mcp_zip_start");
extern const uint8_t mcp_zip_end[] asm("_binary_hapanel_mcp_zip_end");

static const char *mcp_sha(void) {
    static char hex[65];
    if (hex[0]) return hex;
    uint8_t h[32];
    size_t n = 0;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_compute(PSA_ALG_SHA_256, mcp_zip, mcp_zip_end - mcp_zip, h, sizeof(h), &n) != PSA_SUCCESS) return NULL;
    for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", h[i]);
    return hex;
}

// The configuration for an MCP client, for a panel at `host`. It needs only uv on the computer: a few lines of Python fetch
// the MCP server from this panel once, and run it only when its SHA-256 is the one written here. No double quotes or
// backslashes in those lines: they stand inside a JSON string. Malloced; NULL without memory.
static char *mcp_json(const char *host, const char *key) {
    const char *sha = mcp_sha();
    const size_t size = 2048;
    char *t = sha ? malloc(size) : NULL;
    if (!t) return NULL;
    int n = snprintf(t, size,
        "{\n  \"mcpServers\": {\n    \"hapanel\": {\n      \"command\": \"uv\",\n"
        "      \"args\": [\"run\", \"--no-project\", \"--python\", \"3.12\", \"--with\", \"mcp>=1.10,<2\", \"--with\", \"cryptography>=43\", \"--with\", \"pillow>=11\", \"--with\", \"pillow-heif>=0.21\", "
        "\"python\", \"-c\", \"import hashlib,os,sys,urllib.request as r;"
        "p=os.path.expanduser('~/.cache/hapanel/mcp-%.16s.zip');e=os.path.exists(p);"
        "d=open(p,'rb').read() if e else r.urlopen('http://%s/hapanel_mcp.zip',timeout=20).read();"
        "hashlib.sha256(d).hexdigest()=='%s' or sys.exit('hapanel: the panel has new firmware since this configuration was made: get a new one at http://%s/connect');"
        "os.makedirs(os.path.dirname(p),exist_ok=True);e or open(p,'wb').write(d);"
        "sys.path.insert(0,p);from hapanel_mcp.server import main;main()\"],\n"
        "      \"env\": {\"HAPANEL_HOST\": \"%s\", \"HAPANEL_KEY\": \"%s\", \"HAPANEL_WHISPER\": \"auto\"}\n"
        "    }\n  }\n}\n", sha, host, sha, host, host, key);
    if (n <= 0 || n >= (int)size) { free(t); return NULL; }
    return t;
}

// The address in the configuration: the one this browser used (host_ok has checked it is the panel's), without a port.
static void own_host(httpd_req_t *req, char *host, size_t size) {
    if (httpd_req_get_hdr_value_str(req, "Host", host, size) != ESP_OK) host[0] = 0;
    char *colon = strchr(host, ':');
    if (colon) *colon = 0;
}

static void config_box(httpd_req_t *req, const char *host, const char *key, const char *id) {
    char *t = mcp_json(host, key);
    if (!t) { out(req, "<p class=bad>The panel is short of memory. Reload the page.</p>"); return; }
    out(req, "<textarea readonly rows=9 id="); out(req, id); out(req, ">");
    esc(req, t);
    memset(t, 0, strlen(t));
    free(t);
    out(req, "</textarea><button type=button onclick=\"copy('"); out(req, id); out(req, "',this)\">Copy</button>");
}

static const char *query_show(httpd_req_t *req);

static esp_err_t connect_page(httpd_req_t *req, const char *message, bool bad, const char *show) {
    char host[80], tip[16];
    own_host(req, host, sizeof(host));
    tailnet_ip(tip, sizeof(tip));
    status_t s; status_get(&s);
    begin(req, true, 0);
    out(req, "<h2>Dashboard</h2>");
    if (message) { out(req, bad ? "<div class='box err' id=result>" : "<div class='box ok' id=result>"); esc(req, message); out(req, "</div>"); }
    out(req, "<form class=box method=post action=/message><b>Send a message to the panel</b>"
             "<label>Title (optional)</label><input name=title maxlength=80>"
             "<label>Message</label><textarea name=text rows=3 maxlength=600 required></textarea>");
    if (s.ha == HA_CONNECTED || s.openai) out(req, "<label><input type=checkbox name=say value=1 style='width:auto'> Say it aloud too</label>");
    out(req, "<button>Show it</button></form>");
    // The assistants: one key each. `show`: the one whose configuration to show (just made, or asked for).
    static agent_key_t keys[AGENT_KEYS_MAX];
    int n = agent_keys_list(keys);
    agent_key_t shown = {0};
    if (show) for (int i = 0; i < n; i++) if (!strcmp(keys[i].id, show)) shown = keys[i];
    if (shown.id[0]) {
        out(req, "<div class=box id=config><b>");
        esc(req, shown.name);
        out(req, ": its configuration</b><p class=muted>1. The computer it runs on needs "
                 "<a target=_blank rel=noopener href='https://docs.astral.sh/uv/'>uv</a>.<br>"
                 "2. Add this to its MCP configuration: <code>.mcp.json</code> in your project for Claude Code; Settings, Developer, "
                 "Edit Config for Claude Desktop; <code>mcp.json</code> in most others. If the file already has mcpServers, add only the "
                 "hapanel part.<br>3. Restart it. The Dashboard on the panel then shows it.</p>");
        config_box(req, host, shown.key, "cfg");
        out(req, "<a class=btn style='margin-top:1rem' href='/connect/mcp.json?id="); out(req, shown.id);
        out(req, "'>Save as a file</a><p class=muted>It contains this assistant's own key: keep it out of shared repositories and "
                 "messages. The key can show, speak and ask to listen, and read the panel's status. It cannot change settings.</p>");
        if (tip[0] && strcmp(tip, host)) {
            out(req, "<details><summary>From anywhere on your tailnet</summary><p class=muted>For a computer that "
                     "reaches the panel through Tailscale, at "); esc(req, tip); out(req, ".</p>");
            config_box(req, tip, shown.key, "cfgts");
            out(req, "</details>");
        }
        out(req, "</div>");
    }
    out(req, "<div class=box><b>Assistants</b><p>Any assistant that takes MCP servers can show messages here, speak, and ask to "
             "listen. It hears nothing until someone presses Allow on the panel, each time. Each one has its own key.</p>");
    for (int i = 0; i < n; i++) {
        int seen = agent_key_last_seen_s(keys[i].id);
        char when[48];
        if (seen < 0) snprintf(when, sizeof(when), "not used since the panel started");
        else if (seen < 120) snprintf(when, sizeof(when), "in use");
        else if (seen < 7200) snprintf(when, sizeof(when), "used %d minutes ago", seen / 60);
        else snprintf(when, sizeof(when), "used %d hours ago", seen / 3600);
        out(req, "<form method=post action=/connect/remove class=row><span><b>"); esc(req, keys[i].name);
        out(req, "</b> <span class=muted>"); out(req, when); out(req, "</span></span><input type=hidden name=id value=");
        out(req, keys[i].id); out(req, "><a class=chip href='/connect?show="); out(req, keys[i].id);
        out(req, "#config'>Configuration</a><button class=chip>Remove</button></form>");
    }
    if (!n) out(req, "<p class=muted>None yet.</p>");
    if (n < AGENT_KEYS_MAX)
        out(req, "<form method=post action=/connect/new><label>Name (as the panel should show it)</label>"
                 "<input name=name maxlength=32 required placeholder='e.g. Claude on my laptop'><button>Add an assistant</button></form>");
    else out(req, "<p class=muted>That is the most the panel keeps: remove one first.</p>");
    out(req, "<p class=muted>On the computer itself: open http://"); esc(req, host); out(req, "/connect there, with a new code from the panel.</p></div>");
    memset(keys, 0, sizeof(keys));
    memset(&shown, 0, sizeof(shown));
    if (n) out(req, "<form class=box method=post action=/agentkey><b>Remove all</b><p class=muted>Every configuration made before "
                    "stops working.</p><button class=chip>Remove every assistant</button></form>");
    out(req, "<a class=btn href=/>Panel settings</a>"
             // The clipboard API needs https; selecting the box and copying works on this plain page too.
             "<script>function copy(id,b){var t=document.getElementById(id);t.focus();t.select();t.setSelectionRange(0,99999);"
             "b.textContent=document.execCommand('copy')?'Copied':'Select the text and copy it'}</script>");
    return finish(req);
}

static esp_err_t page(httpd_req_t *req, const char *message, bool bad) {
    status_t s; status_get(&s);
    bool checking = false;
    if (job.kind == JOB_TOKEN && job.done && !message) {   // the token check finished: connect with it, or say why not
        job.done = false;
        if (job.ok) start_check(true);
        else { message = job.why; bad = true; }
    }
    if (job.kind == JOB_TOKEN && job.running) checking = true;
    else if (check.on && !message) {
        if (ha_ws_attempts() != check.from || (int32_t)(now_s() - check.until) >= 0) {
            check.on = false;
            bad = !check_result();
            message = result;
        } else checking = true;
    }
    begin(req, true, checking ? 1 : 0);
    if (checking) out(req, "<div class=box id=result>Checking the connection to Home Assistant&hellip;</div>");
    if (message) { out(req, bad ? "<div class='box err' id=result>" : "<div class='box ok' id=result>"); esc(req, message); out(req, "</div>"); }
    out(req, "<div class=box><b>Wi-Fi:</b> ");
    if (s.net == NET_CONNECTED) { esc(req, s.ssid); out(req, " ("); esc(req, s.ip); out(req, ")"); }
    else if (s.eth_up) { out(req, "Ethernet "); esc(req, s.ip); }
    else if (s.ssid[0]) { out(req, "joining "); esc(req, s.ssid); }
    else out(req, "not set up");
    out(req, "<br><b>Home Assistant:</b> ");
    esc(req, ha_words(s.ha));
    if (s.ha_url[0]) { out(req, " &middot; "); esc(req, s.ha_url); }
    if (s.ha == HA_CONNECTED && s.ha_user[0]) { out(req, " &middot; as "); esc(req, s.ha_user); }
    if (!strncmp(s.ha_url, "http://", 7))
        out(req, "<p class=bad id=plain>This address is plain http: the panel's token crosses your network "
                 "unencrypted. If your Home Assistant has an https address, use that.</p>");
    if (s.ha_url[0]) out(req, "<form method=post action=/hatest><button class=chip>Test again</button></form>");
    out(req, "</div>");
    if (s.net == NET_CONNECTED || s.eth_up)
        out(req, "<div class=box><b>Dashboard</b><p>Send a message to the panel, or connect an assistant such as Claude, which can then show "
                 "messages, speak and ask to listen here.</p><a class=btn href=/connect>Open</a></div>");
    out(req, "<div class=box><b>Photos</b><p>Send photos from this phone for the slideshow and the screen saver.</p><a class=btn href=/photos>Open</a></div>");
    if (s.net != NET_CONNECTED && !s.eth_up) {
        out(req, "<form class=box method=post action=/wifi><b>Connect to Wi-Fi</b>"
                 "<label>Network name</label><input name=ssid maxlength=32 required autocapitalize=off>"
                 "<label>Password</label><input name=password type=password maxlength=64 autocomplete=off>"
                 "<button>Connect</button></form>");
    } else {
        // One form, two ways in: a token (the simplest, works with any sign-in set-up) or signing in in the browser.
        char found[4][64];
        int nfound = discover_list(found, 4);
        // Never filled in from the network on its own: anyone on the network can answer a discovery query, so what
        // was found is offered as buttons the owner checks and taps.
        const char *addr = s.ha_url;
        // Once connected, the form folds away behind "Change" so the page leads with the connected state.
        // An error message leaves the folded forms open, so the fix is right there.
        const char *open_attr = message && bad ? " open" : "";
        if (s.ha == HA_CONNECTED) {
            out(req, "<details class=box id=change"); out(req, open_attr);
            out(req, "><summary>Change Home Assistant or token</summary>");
        }
        out(req, s.ha == HA_CONNECTED ? "<form method=post action=/token><b>Connect to a different Home Assistant"
                                      : "<form class=box method=post action=/token><b>Connect to Home Assistant");
        out(req, "</b><label>1. Home Assistant address</label><input id=url name=url required autocapitalize=off "
                 "autocorrect=off placeholder='https://homeassistant.local:8123' value='");
        esc(req, addr);
        out(req, "'><p id=urlwarn class=bad hidden>Plain http: the token will cross your network unencrypted. Use "
                 "the https address if your Home Assistant has one.</p>");
        for (int i = 0; i < nfound; i++) {
            if (!i) out(req, "<p class=muted>Found on your network (anyone on it can answer): check it is yours before you use it.</p>");
            out(req, "<button type=button class=chip onclick=\"pick(this)\">");
            esc(req, found[i]);
            out(req, "</button>");
        }
        out(req, "<details><summary>This phone opens Home Assistant at a different address</summary>"
                 "<input id=signin name=signin autocapitalize=off autocorrect=off placeholder='https://home.example.com'>"
                 "<p class=muted>For example the https address you normally use. The panel still connects to the "
                 "address above.</p></details>"
                 "<label>2. Make a token</label><a id=tok class=btn target=_blank rel=noopener>Open my Home Assistant "
                 "profile</a><p class=muted>At the bottom of that page, under Long-lived access tokens: Create token, "
                 "name it Panel, then copy it.</p>"
                 "<label>3. Paste it here</label><textarea id=token name=token rows=4 required autocapitalize=off "
                 "autocorrect=off spellcheck=false placeholder='Click here and press Ctrl+V, or long-press and Paste'></textarea>"
                 "<button type=button class='chip paste' hidden onclick=\"pasteIt('token')\">Paste</button>"
                 "<p id=token-msg class=bad hidden></p>"
                 "<button>Connect</button>"
                 "<details><summary>Or sign in without a token</summary><p class=muted>Opens Home Assistant's own "
                 "sign-in page and comes back here. It does not work with every sign-in set-up; the token always "
                 "does.</p><button formaction=/ha formnovalidate>Sign in in the browser</button></details></form>");
        if (s.ha == HA_CONNECTED) out(req, "</details>");
        board_box(req);
        live_box(req);
        out(req, "<div class=box><b>Who answers after \"Jarvis\"</b><p>");
        out(req, s.openai ? "OpenAI answers. Home commands still go to Home Assistant." : openai_has_key()
            ? "Home Assistant answers. While it cannot be reached, OpenAI does." : "Home Assistant answers.");
        out(req, "</p><p class=muted>When OpenAI answers, what you say after \"Jarvis\" is sent to OpenAI.</p>");
        if (openai_has_key()) {
            out(req, "<p class=ok>OpenAI key saved.</p><form method=post action=/assistant><input type=hidden name=use value=");
            out(req, s.openai ? "ha><button>Use Home Assistant</button>" : "openai><button>Use OpenAI</button>");
            out(req, "</form><form method=post action=/aikey/remove><button class=chip>Remove key</button></form>");
        } else {
            out(req, "<details id=addkey"); out(req, open_attr);
            out(req, "><summary>Use OpenAI instead</summary><form method=post action=/aikey><label>1. Make a key</label><a class=btn target=_blank "
                     "rel=noopener href='https://platform.openai.com/api-keys'>Open OpenAI API keys</a>"
                     "<p class=muted>Sign in, create a key, name it Panel, then copy it.</p>"
                     "<label>2. Paste it here</label><textarea id=aikey name=key rows=3 required autocapitalize=off "
                     "autocorrect=off spellcheck=false placeholder='Click here and press Ctrl+V, or long-press and Paste'></textarea>"
                     "<button type=button class='chip paste' hidden onclick=\"pasteIt('aikey')\">Paste</button>"
                     "<p id=aikey-msg class=bad hidden></p>"
                     "<button>Save key and use OpenAI</button></form></details>");
        }
        out(req, "</div>");
        mqtt_box(req, open_attr);
        tailnet_box(req);
        out(req, "<script>"
                 "function base(){var v=(document.getElementById('signin').value||document.getElementById('url')"
                 ".value).trim().replace(/\\/+$/,'');if(v&&!/^https?:\\/\\//.test(v))v='http://'+v;return v}"
                 "function upd(){var b=base();document.getElementById('tok').href=b?b+'/profile/security':'#';"
                 "document.getElementById('urlwarn').hidden=!/^http:/.test(b)}"
                 "function pick(b){document.getElementById('url').value=b.textContent;upd()}"
                 // The Paste button shows only where the browser lets a page read the clipboard: a secure (https)
                 // page with clipboard.readText. This page is plain http, so usually it stays hidden and the box
                 // itself is the target. If a read is refused anyway, say so next to the box.
                 "function pasteIt(id){var box=document.getElementById(id),m=document.getElementById(id+'-msg');"
                 "function no(){m.textContent='This browser did not let the page read the clipboard. Click in the "
                 "box and press Ctrl+V, or long-press and Paste.';m.hidden=false;box.focus()}"
                 "try{navigator.clipboard.readText().then(function(t){box.value=t.trim();m.hidden=true},no)}catch(e){no()}}"
                 "if(window.isSecureContext&&navigator.clipboard&&navigator.clipboard.readText)"
                 "document.querySelectorAll('.paste').forEach(function(b){b.hidden=false});"
                 "document.getElementById('url').oninput=upd;document.getElementById('signin').oninput=upd;upd()"
                 "</script>");
    }
    out(req, "<form method=post action=/signout><button class=chip>Sign out of this page</button></form>");
    out(req, "<p class=muted>Firmware ");
    esc(req, esp_app_get_description()->version);
    out(req, "</p>");
    return finish(req);
}

// ---------------------------------------------------------------- who may use the page (web_auth.h)
static void web_random(void *buf, size_t len) { esp_fill_random(buf, len); }
static SemaphoreHandle_t auth_mutex;
static void auth_lock(void) { xSemaphoreTake(auth_mutex, portMAX_DELAY); }
static void auth_unlock(void) { xSemaphoreGive(auth_mutex); }

static bool header(httpd_req_t *req, const char *name, char *v, size_t size) {
    v[0] = 0;
    return httpd_req_get_hdr_value_str(req, name, v, size) == ESP_OK;
}

// The whole Cookie header: a phone may hold other cookies for the panel's address (cookies ignore the port), so
// it is read at its full length, up to 4 KB, rather than cut short where ours could be past the cut.
static bool signed_in(httpd_req_t *req) {
    size_t n = httpd_req_get_hdr_value_len(req, "Cookie");
    if (!n || n > 4096) return false;
    char *cookie = malloc(n + 1);
    if (!cookie) return false;
    bool ok = httpd_req_get_hdr_value_str(req, "Cookie", cookie, n + 1) == ESP_OK && web_auth_session_ok(cookie, now_s());
    free(cookie);
    return ok;
}

// A POST refused because the browser did not show it came from this page: logged with what it did send (the
// Origin and Referer headers, never the form), so a browser that sends something unexpected is seen at once.
static void log_origin_refused(httpd_req_t *req, const char *what) {
    char origin[64], referer[64], host[48];
    header(req, "Origin", origin, sizeof(origin));
    header(req, "Referer", referer, sizeof(referer));
    header(req, "Host", host, sizeof(host));
    for (char *c = origin; *c; c++) if (*c < ' ' || *c > '~') *c = '?';
    for (char *c = referer; *c; c++) if (*c < ' ' || *c > '~') *c = '?';
    for (char *c = host; *c; c++) if (*c < ' ' || *c > '~') *c = '?';
    printf("WEB refused %s: not from this page (Origin \"%s\", Referer \"%s\", Host \"%s\")\n", what, origin,
           referer[0] ? "present" : "", host);
}

static bool same_origin(httpd_req_t *req) {
    char host[80], origin[120], referer[200];
    header(req, "Host", host, sizeof(host));
    header(req, "Origin", origin, sizeof(origin));
    header(req, "Referer", referer, sizeof(referer));
    return web_same_origin(host, origin, referer);
}

// The Host header must be one of the panel's own addresses: a web page whose name points at the panel (DNS
// rebinding) would otherwise be "same origin" with it.
static bool host_ok(httpd_req_t *req) {
    char host[80], addrs[4][16];
    header(req, "Host", host, sizeof(host));
    int n = net_addresses(addrs);
    tailnet_ip(addrs[n], sizeof(addrs[n]));   // and its tailnet address, when it has one (same code, same guard)
    if (addrs[n][0]) n++;
    const char *list[4] = {addrs[0], addrs[1], addrs[2], addrs[3]};
    if (web_host_ok(host, list, n)) return true;
    printf("WEB refused a request for another host name\n");
    return false;
}

static esp_err_t wrong_host(httpd_req_t *req) {
    httpd_resp_set_status(req, "403 Forbidden");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, "Open this page by the panel's address, as the panel shows it.\n");
}

static bool six_digits(const char *c) {
    if (!c || strlen(c) != 6) return false;
    for (int i = 0; i < 6; i++) if (!isdigit((unsigned char)c[i])) return false;
    return true;
}

// prefill: a code from the panel's QR link, put in the box; the visitor still presses Continue.
// go: "connect" or "photos", the page to go on to rather than the first one; or "".
static esp_err_t login_page_for(httpd_req_t *req, const char *message, const char *prefill, const char *go) {
    begin(req, false, 0);
    if (message) { out(req, "<div class='box err' id=result>"); esc(req, message); out(req, "</div>"); }
    out(req, "<form class=box method=post action=/login><b>Enter the code shown on the panel</b>"
             "<label>Code</label><input name=code inputmode=numeric pattern='[0-9]{6}' maxlength=6 required "
             "autocomplete=one-time-code autofocus value='");
    if (six_digits(prefill)) out(req, prefill);
    out(req, "'>");
    if (go[0]) { out(req, "<input type=hidden name=go value="); out(req, go); out(req, ">"); }
    // The first browser to sign in tells the panel its time zone; one chosen in Settings is never changed.
    out(req, "<input type=hidden name=tz id=tz><script>try{document.getElementById('tz').value=Intl.DateTimeFormat().resolvedOptions().timeZone}"
             "catch(e){}</script><button>Continue</button></form>"
             "<p class=muted>On the panel, tap Show code (on the first-run screen, or Settings, then Set up from a "
             "phone). A code works once, for 10 minutes.</p>");
    return finish(req);
}

static esp_err_t login_page(httpd_req_t *req, const char *message, const char *prefill) {
    return login_page_for(req, message, prefill, "");
}

static web_login_t try_code(httpd_req_t *req, const char *code, uint32_t *wait) {
    web_login_t r = web_auth_login(code, now_s(), wait);
    if (r == WEB_LOGIN_OK) {
        static char cookie[96];
        web_auth_set_cookie(cookie, sizeof(cookie));
        httpd_resp_set_hdr(req, "Set-Cookie", cookie);
        printf("WEB signed in with the panel's code\n");
    } else printf("WEB code refused (%s)\n", r == WEB_LOGIN_WRONG ? "wrong" : r == WEB_LOGIN_LOCKED ? "locked out"
                                             : r == WEB_LOGIN_TOO_FAST ? "too fast" : "no code");
    return r;
}

static const char *login_why(web_login_t r, uint32_t wait) {
    static char m[160];
    if (r == WEB_LOGIN_NO_CODE)
        return "There is no code to enter: it expired or was used, or none was asked for. On the panel, tap Show code.";
    if (r == WEB_LOGIN_TOO_FAST) return "Wait a second between tries.";
    if (r == WEB_LOGIN_LOCKED) {
        unsigned min = (wait + 59) / 60;
        snprintf(m, sizeof(m), "Too many wrong codes. Wait %u minute%s, or tap Show code on the panel for a new one.",
                 min, min == 1 ? "" : "s");
        return m;
    }
    return "That is not the code on the panel. Check it and try again.";
}

// GET /: the page when signed in; otherwise the code page. /?code=123456 (the QR code on the panel) fills the code in.
static esp_err_t get_root(httpd_req_t *req) {
    if (!host_ok(req)) return wrong_host(req);
    char query[64], code[8] = "";
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) query_param(query, "code", code, sizeof(code));
    if (!signed_in(req)) return login_page(req, NULL, code);
    return page(req, NULL, false);
}

static esp_err_t get_old_connect(httpd_req_t *req) { return see_other(req, "/connect"); }   // its name before 0.13

static esp_err_t get_connect(httpd_req_t *req) {
    if (!host_ok(req)) return wrong_host(req);
    char query[64], code[8] = "";
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) query_param(query, "code", code, sizeof(code));
    return signed_in(req) ? connect_page(req, NULL, false, query_show(req)) : login_page_for(req, NULL, code, "connect");
}

// ?show=<id> (the configuration page) or ?id=<id> (the file): which assistant key.
static const char *query_show(httpd_req_t *req) {
    static char id[12];
    char query[48];
    id[0] = 0;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        !query_param(query, "show", id, sizeof(id))) query_param(query, "id", id, sizeof(id));
    return id[0] ? id : NULL;
}

static esp_err_t get_mcp_json(httpd_req_t *req) {
    if (!host_ok(req)) return wrong_host(req);
    if (!signed_in(req)) return login_page_for(req, NULL, NULL, "connect");
    char host[80];
    agent_key_t k;
    if (!agent_key_get(query_show(req), &k)) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "No such assistant");
    own_host(req, host, sizeof(host));
    char *t = mcp_json(host, k.key);
    memset(&k, 0, sizeof(k));
    if (!t) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=mcp.json");
    esp_err_t r = httpd_resp_sendstr(req, t);
    memset(t, 0, strlen(t));
    free(t);
    return r;
}

static esp_err_t get_zip(httpd_req_t *req) {
    if (!host_ok(req)) return wrong_host(req);
    httpd_resp_set_type(req, "application/zip");
    return httpd_resp_send(req, (const char *)mcp_zip, mcp_zip_end - mcp_zip);
}

static EXT_RAM_BSS_ATTR char body_buf[2400];   // one request at a time (the web server has one task); wiped after each

// Read a small urlencoded form body.
static bool form(httpd_req_t *req, char *body, size_t size) {
    if (req->content_len <= 0 || req->content_len >= size) return false;
    size_t got = 0;
    while (got < (size_t)req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return false;
        got += r;
    }
    body[got] = 0;
    return true;
}

static esp_err_t post_login(httpd_req_t *req) {
    if (!host_ok(req)) return wrong_host(req);
    char code[8] = "", go[8] = "", tz[48] = "";
    if (!same_origin(req)) {
        log_origin_refused(req, "a sign-in");
        httpd_resp_set_status(req, "403 Forbidden");
        return login_page(req, "The browser did not show that this came from the panel's own page, so the panel "
                               "refused it. Reload the page and try again.", NULL);
    }
    bool ok = form(req, body_buf, 160) && query_param(body_buf, "code", code, sizeof(code));
    if (ok) { query_param(body_buf, "go", go, sizeof(go)); query_param(body_buf, "tz", tz, sizeof(tz)); }
    const char *to = !strcmp(go, "connect") ? "connect" : !strcmp(go, "photos") ? "photos" : "";   // never what was sent
    char where[12];
    snprintf(where, sizeof(where), "/%s", to);
    memset(body_buf, 0, 160);
    if (!ok) return login_page(req, "Enter the code shown on the panel.", NULL);
    uint32_t wait = 0;
    web_login_t r = try_code(req, code, &wait);
    if (r == WEB_LOGIN_OK && !clock_zone()[0]) clock_set_zone(tz);
    return r == WEB_LOGIN_OK ? see_other(req, where) : login_page_for(req, login_why(r, wait), NULL, to);
}

typedef esp_err_t (*form_handler_t)(httpd_req_t *req, char *body);

// Every POST but /login: same origin, a signed-in session, and that session's form token in the body.
static esp_err_t guarded_post(httpd_req_t *req) {
    form_handler_t fn = (form_handler_t)req->user_ctx;
    if (!host_ok(req)) return wrong_host(req);
    char csrf[40] = "";
    bool origin = same_origin(req), session = signed_in(req);
    bool read = form(req, body_buf, sizeof(body_buf));
    if (read) query_param(body_buf, "csrf", csrf, sizeof(csrf));
    esp_err_t r;
    if (!session) r = login_page(req, "Enter the code shown on the panel first.", NULL);
    else if (!origin) {
        log_origin_refused(req, "a form");
        httpd_resp_set_status(req, "403 Forbidden");
        r = page(req, "The browser did not show that this form came from the panel's own page, so nothing was "
                      "changed. Reload the page and try again.", true);
    } else if (!read || !web_auth_csrf_ok(csrf)) {
        printf("WEB refused a form without this page's form token\n");
        httpd_resp_set_status(req, "403 Forbidden");
        r = page(req, "That form did not come from this page. Nothing was changed.", true);
    } else r = fn(req, body_buf);
    memset(body_buf, 0, sizeof(body_buf));
    return r;
}

// ---------------------------------------------------------------- the forms (signed in, checked by guarded_post)
static esp_err_t post_wifi(httpd_req_t *req, char *body) {
    char ssid[33] = "", pass[65] = "";
    bool ok = query_param(body, "ssid", ssid, sizeof(ssid));
    if (ok) query_param(body, "password", pass, sizeof(pass));
    esp_err_t err = ok ? net_set_wifi(ssid, pass) : ESP_ERR_INVALID_ARG;
    memset(pass, 0, sizeof(pass));
    if (err != ESP_OK) return page(req, "Check the network name and password (at least 8 characters).", true);
    return page(req, "Joining the network. When the panel shows its new address, open that address from a phone on "
                     "the same network to sign in to Home Assistant.", false);
}

static esp_err_t post_ha(httpd_req_t *req, char *body) {
    char url[160], signin[160] = "", base[96];
    static EXT_RAM_BSS_ATTR char authorize[800];   // one sign-in at a time
    const char *why = "That does not look like a Home Assistant address.";
    bool ok = query_param(body, "url", url, sizeof(url)) && device_base(req, base, sizeof(base));
    if (ok) query_param(body, "signin", signin, sizeof(signin));
    if (!ok || !ha_auth_begin(url, signin, base, authorize, sizeof(authorize), &why))
        return page(req, why, true);
    return see_other(req, authorize);
}

// Home Assistant sends the browser back here after its sign-in page. The session cookie does not come along (it is
// SameSite=Strict and this is a navigation from another site): the sign-in's own random state, which ha_auth checks,
// is what ties this to the POST /ha that started it. The code is exchanged for tokens by a job (it waits on Home
// Assistant); /auth/result says only whether it worked.
static esp_err_t get_callback(httpd_req_t *req) {
    if (!host_ok(req)) return wrong_host(req);
    char query[600], code[200], state[64];
    bool have = httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
                query_param(query, "state", state, sizeof(state)) && query_param(query, "code", code, sizeof(code));
    bool started = have && start_job(JOB_SIGNIN, NULL, code, state);
    memset(query, 0, sizeof(query)); memset(code, 0, sizeof(code));
    if (started) return see_other(req, "/auth/result");
    begin(req, false, 0);
    out(req, "<div class='box err' id=result>");
    esc(req, have ? "The panel is busy with another sign-in. Try again in a moment." : "Sign-in was cancelled.");
    out(req, "</div><a class=btn href=/>Back to the panel's page</a>");
    return finish(req);
}

static esp_err_t get_result(httpd_req_t *req) {
    if (!host_ok(req)) return wrong_host(req);
    bool mine = job.kind == JOB_SIGNIN;
    begin_to(req, false, mine && job.running ? 1 : 0, "/auth/result");
    if (mine && job.running) out(req, "<div class=box id=result>Signing in&hellip;</div>");
    else if (mine && job.done) {
        out(req, job.ok ? "<div class='box ok' id=result>" : "<div class='box err' id=result>");
        esc(req, job.ok ? "Signed in. The panel is connecting to Home Assistant." : job.why);
        out(req, "</div>");
    }
    out(req, "<a class=btn href=/>Back to the panel's page</a>");
    return finish(req);
}

static esp_err_t post_hatest(httpd_req_t *req, char *body) {
    (void)body;
    if (!ha_auth_configured()) return page(req, "Not connected to Home Assistant yet.", true);
    start_check(false);
    return see_other(req, "/");
}

static esp_err_t post_token(httpd_req_t *req, char *body) {
    char url[160], token[1024];
    const char *why = "Enter the Home Assistant address and the token.";
    bool ok = query_param(body, "url", url, sizeof(url)) && query_param(body, "token", token, sizeof(token));
    if (ok) {   // what a paste brings along: spaces, line breaks, a "Bearer " in front
        char *t = token, *w = token;
        if (!strncmp(t, "Bearer ", 7)) t += 7;
        for (; *t; t++) if (!isspace((unsigned char)*t)) *w++ = *t;
        *w = 0;
        if (!token[0]) { ok = false; why = "Paste the token first."; }
    }
    if (ok && !start_job(JOB_TOKEN, url, token, NULL)) { ok = false; why = "The panel is busy with another sign-in. Try again in a moment."; }
    memset(token, 0, sizeof(token));
    if (!ok) return page(req, why, true);
    return see_other(req, "/");   // the page shows "Checking" until the job and the connection have an outcome
}

static esp_err_t post_aikey(httpd_req_t *req, char *body) {
    char key[300];
    const char *why = "Paste the key first.";
    bool ok = query_param(body, "key", key, sizeof(key));
    if (ok) {
        char *t = key, *w = key;
        if (!strncmp(t, "Bearer ", 7)) t += 7;
        for (; *t; t++) if (!isspace((unsigned char)*t)) *w++ = *t;
        *w = 0;
        ok = key[0] && openai_set_key(key, &why);
    }
    memset(key, 0, sizeof(key));
    if (!ok) return page(req, why, true);
    openai_set_active(true);
    return page(req, "Key saved. OpenAI now answers after \"Jarvis\".", false);
}

static esp_err_t post_assistant(httpd_req_t *req, char *body) {
    char use[16] = "";
    query_param(body, "use", use, sizeof(use));
    bool ok = openai_set_active(!strcmp(use, "openai"));
    return page(req, !ok ? "Save an OpenAI key first." : openai_active() ? "OpenAI now answers." : "Home Assistant now answers.", !ok);
}

static esp_err_t post_aikey_remove(httpd_req_t *req, char *body) {
    (void)body;
    openai_remove_key();
    return page(req, "Key removed. Home Assistant answers.", false);
}

static esp_err_t post_mqtt(httpd_req_t *req, char *body) {
    char mode[8] = "", uri[128] = "", user[64] = "", pass[96] = "", name[48] = "";
    query_param(body, "mode", mode, sizeof(mode));
    query_param(body, "uri", uri, sizeof(uri));
    query_param(body, "user", user, sizeof(user));
    bool has_pass = query_param(body, "pass", pass, sizeof(pass)) && pass[0];
    query_param(body, "name", name, sizeof(name));
    const char *why;
    if (!strcmp(mode, "ha")) why = mqtt_link_use_home_assistant(name);
    else if (!strcmp(mode, "broker") && uri[0]) why = mqtt_link_configure(uri, user, has_pass ? pass : NULL, name);
    else why = mqtt_link_configure("", "", NULL, name);
    memset(pass, 0, sizeof(pass));
    static char msg[160];
    if (!why) snprintf(msg, sizeof(msg), "Saved. The panel as a device: %s.", mqtt_link_status());
    return page(req, why ? why : msg, why != NULL);
}

static esp_err_t post_dashboard(httpd_req_t *req, char *body) {
    char board[48] = "";
    static EXT_RAM_BSS_ATTR dash_board_t b[DASH_MAX_BOARDS];
    bool ok = query_param(body, "board", board, sizeof(board));   // "" (the default) included
    int n = dash_boards(b, DASH_MAX_BOARDS), found = -1;
    for (int i = 0; ok && i < n; i++) if (!strcmp(b[i].url_path, board)) found = i;
    if (found < 0) return page(req, "That is not one of Home Assistant's dashboards.", true);
    dash_choose(board);
    static char msg[96];
    snprintf(msg, sizeof(msg), "The panel now shows %s.", b[found].title);
    return page(req, msg, false);
}

static esp_err_t post_live(httpd_req_t *req, char *body) {
    static EXT_RAM_BSS_ATTR char map[CAMERA_MAP_MAX];
    bool ok = query_param(body, "map", map, sizeof(map)) && camera_set_map(map);
    return page(req, ok ? "Saved." : "A line there is not camera.NAME=SOURCE.", !ok);
}

static esp_err_t post_tailnet(httpd_req_t *req, char *body) {
    char what[16] = "", control[128] = "", key[160] = "";
    const char *why = "Something was missing.", *done = NULL;
    query_param(body, "do", what, sizeof(what));
    query_param(body, "control", control, sizeof(control));
    query_param(body, "key", key, sizeof(key));
    if (!strcmp(what, "off")) { tailnet_off(); done = "Remote access is off."; }
    else if (!strcmp(what, "forget")) { tailnet_forget(); done = "The panel left the tailnet and forgot its identity."; }
    else if (!strcmp(what, "join")) {
        char *t = key, *w = key;   // a pasted key often brings spaces and line breaks with it
        for (; *t; t++) if (!isspace((unsigned char)*t)) *w++ = *t;
        *w = 0;
        if (tailnet_join(control, key, &why)) {
            ha_ws_reconnect(); mqtt_link_reconnect();   // a connection made before would stay outside the tunnel
            done = "Joining. Refresh this page in a minute to see the panel's address.";
        }
    }
    memset(key, 0, sizeof(key));
    return page(req, done ? done : why, !done);
}

static esp_err_t post_message(httpd_req_t *req, char *body) {
    static EXT_RAM_BSS_ATTR char title[AGENT_TITLE_MAX * 4 + 1], text[1800];   // one request at a time
    char say[4] = "";
    title[0] = 0;
    bool ok = query_param(body, "text", text, sizeof(text));
    query_param(body, "title", title, sizeof(title));
    query_param(body, "say", say, sizeof(say));
    ok = ok && agent_show_text("From a phone", title, text);
    bool said = ok && say[0] && assist_say(text);
    memset(text, 0, sizeof(text)); memset(title, 0, sizeof(title));
    return connect_page(req, !ok ? "Write a message first (600 characters at most)." : say[0] && !said
                       ? "The panel shows it, but could not say it just now." : "The panel shows it.", !ok, NULL);
}

static esp_err_t post_agentkey(httpd_req_t *req, char *body) {
    (void)body;
    agent_keys_remove_all();
    return connect_page(req, "Done. Every assistant is disconnected, and its configuration stopped working.", false, NULL);
}

static esp_err_t post_connect_new(httpd_req_t *req, char *body) {
    char name[AGENT_KEY_NAME_MAX * 3 + 1] = "";
    agent_key_t k;
    query_param(body, "name", name, sizeof(name));
    if (!agent_key_new(name, &k)) return connect_page(req, "The panel keeps 8 assistants at most: remove one first.", true, NULL);
    printf("WEB new assistant key\n");
    char where[40];
    snprintf(where, sizeof(where), "/connect?show=%s#config", k.id);
    memset(&k, 0, sizeof(k));
    return see_other(req, where);
}

static esp_err_t post_connect_remove(httpd_req_t *req, char *body) {
    char id[12] = "";
    query_param(body, "id", id, sizeof(id));
    bool ok = agent_key_remove(id);
    return connect_page(req, ok ? "Removed: that assistant is disconnected." : "Not found (removed already?).", !ok, NULL);
}

static esp_err_t post_signout(httpd_req_t *req, char *body) {
    (void)body;
    web_auth_end();
    httpd_resp_set_hdr(req, "Set-Cookie", WEB_COOKIE "=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    return login_page(req, NULL, NULL);
}

// ---------------------------------------------------------------- photos (docs/PHOTOS.md)
#define PHOTOS_ON_PAGE 60
// The browser turns a photo the right way up, makes it no larger than the screen and a plain JPEG, which leaves
// everything else that was in the file (the place it was taken) on the phone. Then one POST for each.
static const char *PHOTO_JS =
    "<script>const F=document.getElementById('f'),L=document.getElementById('log');"
    "function say(t){L.textContent=t}"
    "function load(f){return new Promise((y,n)=>{const i=new Image();i.onload=()=>y(i);i.onerror=()=>n(new Error('this browser cannot read it'));i.src=URL.createObjectURL(f)})}"
    "async function small(f){const i=await load(f),w=i.naturalWidth,h=i.naturalHeight,c=document.createElement('canvas');"
    "let k=Math.max(1024/w,600/h);if(1024*600/(w*h*k*k)<.8)k=Math.min(1024/w,600/h);k=Math.min(k,Math.max(1,16/w,16/h));"
    "c.width=Math.max(16,Math.min(1024,Math.round(w*k)));c.height=Math.max(16,Math.min(600,Math.round(h*k)));"
    "const x=c.getContext('2d');x.fillStyle='#000';x.fillRect(0,0,c.width,c.height);x.imageSmoothingQuality='high';"
    "x.drawImage(i,(c.width-w*k)/2,(c.height-h*k)/2,w*k,h*k);URL.revokeObjectURL(i.src);"
    "let b;for(const q of[.85,.75,.65,.5]){b=await new Promise(r=>c.toBlob(r,'image/jpeg',q));if(b.size<=MOST)break}return b}"
    "function clean(f){let n=f.name.normalize('NFKD').replace(/\\.[^.]*$/,'').replace(/[^A-Za-z0-9_-]+/g,'-').replace(/^-+|-+$/g,'').slice(0,28);return n||'photo'}"
    "F.onchange=async()=>{let ok=0,no='';const all=[...F.files];F.disabled=true;for(const[i,f]of all.entries()){say('Sending '+(i+1)+' of '+all.length);"
    "try{const b=await small(f),n=clean(f);let t='exists';for(let k=1;t=='exists'&&k<100;k++){"
    "const r=await fetch('/photos/upload?name='+n+(k>1?'-'+k:'')+'.jpg',{method:'POST',headers:{'X-Csrf':CSRF,'Content-Type':'image/jpeg'},body:b});t=(await r.text()).trim()}"
    "if(t=='OK')ok++;else{no=t=='full'?'There is no room for more.':t;if(t=='full'||t=='sign-in')break}}catch(e){no=e.message}}"
    "if(ok==all.length)location.reload();else{F.disabled=false;F.value='';say(ok+' of '+all.length+' added. '+no)}}</script>";

static esp_err_t photos_page(httpd_req_t *req, const char *message, bool bad) {
    char t[200], token[33];
    photo_space_t b, c;
    photo_space(PHOTO_BUILTIN, &b);
    photo_space(PHOTO_CARD, &c);
    bool card = photo_card_state() == CARD_READY;
    begin(req, true, 0);
    if (message) { out(req, bad ? "<div class='box err' id=result>" : "<div class='box ok' id=result>"); esc(req, message); out(req, "</div>"); }
    snprintf(t, sizeof(t), "<div class=box><b>Photos</b><p id=room>%d stored. Free: %llu KB built in", photo_count(), (unsigned long long)b.free_bytes / 1024);
    out(req, t);
    if (card) { snprintf(t, sizeof(t), ", %llu MB on the memory card", (unsigned long long)c.free_bytes >> 20); out(req, t); }
    out(req, ".</p><label for=f>Add photos</label><input type=file id=f accept='image/*' multiple>"
             "<p id=log class=muted>They are made smaller on this phone, and sent without the place and time they were taken.</p></div>");
    web_auth_csrf(token);
    snprintf(t, sizeof(t), "<script>const CSRF='%s',MOST=%d</script>", token, card ? 250000 : 90000);
    out(req, t);
    out(req, PHOTO_JS);
    char query[24], from_text[8] = "";
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) query_param(query, "from", from_text, sizeof(from_text));
    int from = atoi(from_text), i = from < 0 ? 0 : from;
    photo_t p;
    for (int end = i + PHOTOS_ON_PAGE; i < end && photo_at(i, &p); i++) {   // (photo_name_ok: nothing in a name to escape)
        char row[420];
        const char *w = p.where == PHOTO_CARD ? "card" : "builtin";
        snprintf(row, sizeof(row), "<div class=row><img loading=lazy width=140 height=82 style='object-fit:contain;background:#000' alt='' src='/photos/file?name=%s&where=%s'>"
                 "<span>%s<br><small class=muted>%u KB%s</small></span>", p.name, w, p.name, (unsigned)(p.bytes + 1023) / 1024, p.bad ? ", cannot be shown" : "");
        out(req, row);
        out(req, "<form method=post action=/photos/delete><input type=hidden name=name value='"); out(req, p.name);
        out(req, "'><input type=hidden name=where value="); out(req, w);
        out(req, "><button class=chip onclick=\"return confirm('Delete this photo from the display?')\">Delete</button></form></div>");
    }
    if (photo_at(i, &p)) { snprintf(t, sizeof(t), "<p><a class=btn href='/photos?from=%d'>More</a></p>", i); out(req, t); }
    out(req, "<p><a href=/>Settings of the panel</a></p>");
    return finish(req);
}

static esp_err_t get_photos(httpd_req_t *req) {
    if (!host_ok(req)) return wrong_host(req);
    char query[64], code[8] = "";
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) query_param(query, "code", code, sizeof(code));
    return signed_in(req) ? photos_page(req, NULL, false) : login_page_for(req, NULL, code, "photos");
}

static photo_where_t photo_place(const char *w) { return !strcmp(w, "card") ? PHOTO_CARD : !strcmp(w, "builtin") ? PHOTO_BUILTIN : PHOTO_ANYWHERE; }

static esp_err_t get_photo(httpd_req_t *req) {
    if (!host_ok(req)) return wrong_host(req);
    if (!signed_in(req)) return httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Sign in first");
    char query[96], name[PHOTO_NAME_MAX + 1] = "", where[12] = "";
    photo_t p;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) { query_param(query, "name", name, sizeof(name)); query_param(query, "where", where, sizeof(where)); }
    if (!photo_at(photo_find(name, photo_place(where)), &p)) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "No such photo");
    size_t len = 0;
    uint8_t *jpg = photo_read(&p, &len);
    if (!jpg) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    esp_err_t r = httpd_resp_send(req, (const char *)jpg, len);
    free(jpg);
    return r;
}

static esp_err_t photo_says(httpd_req_t *req, const char *status, const char *word) {   // for the page's script
    if (status) { httpd_resp_set_status(req, status); httpd_resp_set_hdr(req, "Connection", "close"); }
    httpd_resp_set_type(req, "text/plain");
    esp_err_t r = httpd_resp_sendstr(req, word);
    return status ? ESP_FAIL : r;   // refused before the photo was read: the connection closes
}

// A photo from the page's script. The body is the JPEG, so the form token comes in a header, which another site's page
// cannot send; otherwise the same three checks as guarded_post.
static esp_err_t post_photo(httpd_req_t *req) {
    if (!host_ok(req)) return wrong_host(req);
    char csrf[40], query[96], name[PHOTO_NAME_MAX + 1] = "";
    header(req, "X-Csrf", csrf, sizeof(csrf));
    if (!signed_in(req)) return photo_says(req, "401 Unauthorized", "sign-in");
    if (!same_origin(req) || !web_auth_csrf_ok(csrf)) { log_origin_refused(req, "a photo"); return photo_says(req, "403 Forbidden", "refused"); }
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) query_param(query, "name", name, sizeof(name));
    if (!photo_name_ok(name)) return photo_says(req, "400 Bad Request", "bad-name");
    if (!req->content_len || req->content_len > PHOTO_BYTES_MAX) return photo_says(req, "413 Payload Too Large", "too-large");
    char *data = heap_caps_malloc(req->content_len, MALLOC_CAP_SPIRAM);
    if (!data) return photo_says(req, "503 Service Unavailable", "memory");
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, data + got, req->content_len - got);
        if (r <= 0) { free(data); return ESP_FAIL; }   // the phone went away: nothing was stored
        got += r;
    }
    const char *why = photo_add(name, (const uint8_t *)data, got, PHOTO_ANYWHERE, NULL);
    free(data);
    return photo_says(req, NULL, why ? why : "OK");
}

static esp_err_t post_photo_delete(httpd_req_t *req, char *body) {
    char name[PHOTO_NAME_MAX + 1] = "", where[12] = "";
    query_param(body, "name", name, sizeof(name));
    query_param(body, "where", where, sizeof(where));
    const char *why = photo_delete(name, photo_place(where));
    return photos_page(req, !why ? "Deleted." : !strcmp(why, "no-photo") ? "It is gone already." : "It could not be deleted.", why != NULL);
}

void web_start(void) {
    auth_mutex = xSemaphoreCreateMutex();
    web_auth_init(web_random, auth_lock, auth_unlock);
    httpd_handle_t server = NULL;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 30;
    if (httpd_start(&server, &cfg) != ESP_OK) { printf("WEB server failed to start\n"); return; }
    httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = get_root},
        {.uri = "/login", .method = HTTP_POST, .handler = post_login},
        {.uri = "/auth/callback", .method = HTTP_GET, .handler = get_callback},
        {.uri = "/auth/result", .method = HTTP_GET, .handler = get_result},
        {.uri = "/connect", .method = HTTP_GET, .handler = get_connect},
        {.uri = "/claude", .method = HTTP_GET, .handler = get_old_connect},
        {.uri = "/connect/mcp.json", .method = HTTP_GET, .handler = get_mcp_json},
        {.uri = "/hapanel_mcp.zip", .method = HTTP_GET, .handler = get_zip},
        {.uri = "/photos", .method = HTTP_GET, .handler = get_photos},
        {.uri = "/photos/file", .method = HTTP_GET, .handler = get_photo},
        {.uri = "/photos/upload", .method = HTTP_POST, .handler = post_photo},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) httpd_register_uri_handler(server, &routes[i]);
    static const struct { const char *uri; form_handler_t fn; } forms[] = {
        {"/wifi", post_wifi}, {"/ha", post_ha}, {"/token", post_token}, {"/hatest", post_hatest},
        {"/aikey", post_aikey}, {"/aikey/remove", post_aikey_remove}, {"/assistant", post_assistant},
        {"/mqtt", post_mqtt}, {"/dashboard", post_dashboard}, {"/live", post_live}, {"/tailnet", post_tailnet},
        {"/signout", post_signout}, {"/message", post_message}, {"/agentkey", post_agentkey},
        {"/connect/new", post_connect_new}, {"/connect/remove", post_connect_remove}, {"/photos/delete", post_photo_delete},
    };
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); i++) {
        httpd_uri_t u = {.uri = forms[i].uri, .method = HTTP_POST, .handler = guarded_post, .user_ctx = (void *)forms[i].fn};
        httpd_register_uri_handler(server, &u);
    }
    printf("WEB page on port 80\n");
}
