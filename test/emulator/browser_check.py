"""The setup page in real browsers, for the emulator's browser scenario (run by test/emulator/emulate.sh in
Playwright's image, in the test Home Assistant's network namespace, next to the emulated panel).

The panel answers only to its own address (10.0.2.2), and Home Assistant is at 10.0.2.1:8123 as the panel sees it.
Here both are on 127.0.0.1 (ports 8080 and 8123), so the browsers use a small forwarding proxy that keeps the URL and
the Host header a phone would send. run.py, driving the panel, answers on 127.0.0.1:18100: /webcode gives the code
the panel would show; the results are POSTed back to it.

    python browser_check.py HA_STATE.json [browser ...]     (default: chromium webkit firefox)
"""
import json
import re
import socket
import socketserver
import sys
import threading
import time
import traceback
import urllib.request

from playwright.sync_api import sync_playwright

PANEL = "http://10.0.2.2"
CONTROL = "http://127.0.0.1:18100"
ROUTES = {("10.0.2.2", 80): ("127.0.0.1", 8080), ("10.0.2.1", 8123): ("127.0.0.1", 8123)}
PROXY_PORT = 18101


class Proxy(socketserver.ThreadingTCPServer):
    """A plain-http forward proxy for two addresses: the request line becomes origin-form, every header (Host,
    Origin, Referer, Cookie) goes through as the browser sent it, and the connection is closed after one exchange."""
    daemon_threads = True
    allow_reuse_address = True


class ProxyHandler(socketserver.BaseRequestHandler):
    def handle(self):
        c = self.request
        head = b""
        while b"\r\n\r\n" not in head:
            d = c.recv(65536)
            if not d:
                return
            head += d
        first, rest = head.split(b"\r\n", 1)
        method, url, version = first.decode().split(" ", 2)
        m = re.match(r"http://([^/:]+)(?::(\d+))?(/.*)?$", url)
        target = ROUTES.get((m.group(1), int(m.group(2) or 80))) if m else None
        if not target:
            c.sendall(b"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
            return
        hdrs, body = rest.split(b"\r\n\r\n", 1)
        lines = [l for l in hdrs.split(b"\r\n") if not re.match(rb"(?i)(proxy-connection|connection|keep-alive):", l)]
        lines.append(b"Connection: close")
        length = 0
        for l in lines:
            if l.lower().startswith(b"content-length:"):
                length = int(l.split(b":", 1)[1])
        while len(body) < length:
            d = c.recv(65536)
            if not d:
                break
            body += d
        u = socket.create_connection(target, timeout=60)
        u.sendall(f"{method} {m.group(3) or '/'} {version}\r\n".encode() + b"\r\n".join(lines) + b"\r\n\r\n" + body)
        c.sendall(read_response(u, method))   # one whole response (servers may keep the connection open), then close
        u.close()


def read_response(u, method):
    """One HTTP response, framed by Content-Length or chunked encoding, with Connection: close."""
    buf = b""
    while b"\r\n\r\n" not in buf:
        d = u.recv(65536)
        if not d:
            return buf
        buf += d
    head, body = buf.split(b"\r\n\r\n", 1)
    lines = head.split(b"\r\n")
    status = int(lines[0].split()[1])
    fields = {l.split(b":", 1)[0].strip().lower(): l.split(b":", 1)[1].strip() for l in lines[1:] if b":" in l}
    lines = [lines[0]] + [l for l in lines[1:] if not re.match(rb"(?i)(connection|keep-alive):", l)] + [b"Connection: close"]

    def more():
        d = u.recv(65536)
        if not d:
            raise EOFError
        return d
    try:
        if method == "HEAD" or status in (204, 304) or 100 <= status < 200:
            body = b""
        elif b"content-length" in fields:
            n = int(fields[b"content-length"])
            while len(body) < n:
                body += more()
            body = body[:n]
        elif fields.get(b"transfer-encoding", b"").lower() == b"chunked":
            while not re.search(rb"(^|\r\n)0\r\n(.*\r\n)?\r\n$", body, re.S):
                body += more()
        else:
            while True:
                body += more()
    except (EOFError, socket.timeout):
        pass
    return b"\r\n".join(lines) + b"\r\n\r\n" + body


def control(path):
    return urllib.request.urlopen(CONTROL + path, timeout=120).read().decode()


def text(page):
    return page.inner_text("body")


def wait_text(page, needle, timeout=30):
    end = time.time() + timeout
    while time.time() < end:
        try:
            if needle in text(page):
                return True
        except Exception:
            pass   # mid-navigation (the result page reloads itself)
        time.sleep(0.5)
    raise AssertionError(f"not on the page: {needle!r}; it says: {text(page)[-300:]!r}")


def run_browser(pw, name, ha, steps):
    browser = getattr(pw, name).launch(proxy={"server": f"http://127.0.0.1:{PROXY_PORT}"})
    ctx = browser.new_context(viewport={"width": 390, "height": 844})   # a phone-sized window
    page = ctx.new_page()
    posts = []
    page.on("request", lambda req: posts.append((req.url, req.headers.get("origin"), bool(req.headers.get("referer"))))
            if req.method == "POST" and req.url.startswith(PANEL) else None)

    def step(title, fn):
        try:
            detail = fn() or "ok"
            steps.append({"browser": name, "name": title, "ok": True, "detail": str(detail)[:200]})
            print(f"PASS {name}: {title}: {detail}", flush=True)
            return True
        except Exception as e:
            steps.append({"browser": name, "name": title, "ok": False, "detail": f"{type(e).__name__}: {e}"[:400]})
            print(f"FAIL {name}: {title}: {e}", flush=True)
            traceback.print_exc()
            return False

    def signed_in():
        wait_text(page, "Sign out of this page")
        return "signed in"

    def sign_in_with_form():
        page.goto(PANEL + "/")
        wait_text(page, "Enter the code shown on the panel")
        page.fill("input[name=code]", control("/webcode"))
        page.click("button:has-text('Continue')")
        signed_in()
        url, origin, referer = posts[-1]
        return f"POST {url} sent Origin {origin!r}, Referer {'yes' if referer else 'no'}"

    def dashboard_picker():
        page.select_option("select[name=board]", "panel-extras")
        page.click("button:has-text('Show this dashboard')")
        wait_text(page, "The panel now shows Extras")
        page.select_option("select[name=board]", "")
        page.click("button:has-text('Show this dashboard')")
        wait_text(page, "The panel now shows")
        return "Extras, then the default again"

    def assistant_choice():
        page.click("button:has-text('Use OpenAI')")
        wait_text(page, "OpenAI now answers.")
        page.click("button:has-text('Use Home Assistant')")
        wait_text(page, "Home Assistant now answers.")
        return "OpenAI, then Home Assistant"

    def sign_out():
        page.click("button:has-text('Sign out of this page')")
        wait_text(page, "Enter the code shown on the panel")
        page.goto(PANEL + "/")
        wait_text(page, "Enter the code shown on the panel")
        return "back to the code page, and it stays there"

    def qr_link():
        code = control("/webcode")
        page.goto(f"{PANEL}/?code={code}")   # what the panel's QR code opens
        wait_text(page, "Enter the code shown on the panel")
        prefilled = page.input_value("input[name=code]")
        assert prefilled == code, f"the code box holds {prefilled!r}"
        page.click("button:has-text('Continue')")
        signed_in()
        return "prefilled, Continue, signed in"

    def oauth():
        page.goto(PANEL + "/")
        signed_in()
        # Connected already: the sign-in form sits in "Change" and "Or sign in without a token", both closed.
        page.click("details#change > summary")
        page.click("summary:has-text('Or sign in without a token')")
        page.fill("input[name=url]", "http://10.0.2.1:8123")
        page.click("button:has-text('Sign in in the browser')")
        page.wait_for_url(re.compile(r"^http://10\.0\.2\.1:8123/auth/authorize"), timeout=30000)
        user = page.locator("input[autocomplete=username], input[name=username]").first
        user.wait_for(timeout=60000)
        user.fill(ha["username"])
        pw_box = page.locator("input[autocomplete=current-password], input[name=password]").first
        pw_box.fill(ha["password"])
        pw_box.press("Enter")
        page.wait_for_url(re.compile(r"^http://10\.0\.2\.2/auth/"), timeout=60000)
        wait_text(page, "Signed in. The panel is connecting to Home Assistant.", 60)
        page.click("text=Back to the panel's page")
        signed_in()
        return "Home Assistant's sign-in, the result page, and its link back to the signed-in page"

    ok = step("sign in through the form", sign_in_with_form)
    if ok:
        step("dashboard picker (a guarded form)", dashboard_picker)
        step("who answers (a guarded form)", assistant_choice)
        step("sign out", sign_out)
    step("the QR link: code filled in, Continue", qr_link)
    step("sign in to Home Assistant in the browser, then Back to the panel's page", oauth)
    step("sign out again", sign_out)
    def origins():
        bad = [p for p in posts if p[1] == "null" or (p[1] and p[1] != PANEL)]
        assert not bad, str(bad)
        return f"{len(posts)} POSTs, Origin {sorted({str(p[1]) for p in posts})}"
    step("no POST carried Origin null or another site's", origins)
    browser.close()


def main():
    ha = json.load(open(sys.argv[1]))
    browsers = sys.argv[2:] or ["chromium", "webkit", "firefox"]
    proxy = Proxy(("127.0.0.1", PROXY_PORT), ProxyHandler)
    threading.Thread(target=proxy.serve_forever, daemon=True).start()
    end = time.time() + 1800
    while time.time() < end:
        try:
            control("/ready")
            break
        except Exception:
            time.sleep(2)
    steps = []
    with sync_playwright() as pw:
        for b in browsers:
            try:
                run_browser(pw, b, ha, steps)
            except Exception as e:
                steps.append({"browser": b, "name": "start the browser", "ok": False, "detail": str(e)[:300]})
    req = urllib.request.Request(CONTROL + "/done", data=json.dumps({"steps": steps}).encode(), method="POST")
    urllib.request.urlopen(req, timeout=60).read()
    print("browser_check done:", sum(s["ok"] for s in steps), "of", len(steps), "passed", flush=True)


if __name__ == "__main__":
    main()
