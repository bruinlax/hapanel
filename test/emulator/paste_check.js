// Runs the phone page's own script (saved by the panel scenario as page.html) against a stub browser, three ways:
//   1. plain http (no secure context): the Paste buttons stay hidden; the boxes say how to paste by hand;
//   2. a secure page that refuses the clipboard: a plain message appears next to the box;
//   3. a secure page that allows it: the box gets the clipboard text.
//   node paste_check.js page.html        prints PASS/FAIL lines; exit 0 when all pass
const fs = require("fs");
const html = fs.readFileSync(process.argv[2], "utf8");
const script = html.match(/<script>([\s\S]*?)<\/script>/)[1];
let failed = 0;
const check = (ok, what) => { console.log(`${ok ? "PASS" : "FAIL"} paste: ${what}`); if (!ok) failed++; };

function browser(secure, clipboard) {
  const els = {};
  for (const m of html.matchAll(/<(\w+)([^>]*?)\sid=([\w-]+)([^>]*)>/g)) {
    els[m[3]] = { id: m[3], value: "", textContent: "", href: "", hidden: /\shidden(\s|$|>)/.test(m[2] + m[4]),
                  focused: false, focus() { this.focused = true; } };
  }
  const pastes = [...html.matchAll(/class='chip paste' hidden/g)].map(() => ({ hidden: true }));
  const document = { getElementById: (id) => els[id], querySelectorAll: (sel) => (sel === ".paste" ? pastes : []) };
  const window = { isSecureContext: secure };
  const navigator = clipboard ? { clipboard } : {};
  const run = new Function("document", "window", "navigator", script + "; return pasteIt;");
  return { els, pastes, pasteIt: run(document, window, navigator) };
}

const placeholders = [...html.matchAll(/<textarea id=(token|aikey)[^>]*placeholder='([^']*)'/g)];
check(placeholders.length === 2 && placeholders.every((p) => p[2].includes("Ctrl+V") && p[2].includes("long-press")),
      "both boxes say: click and press Ctrl+V, or long-press and Paste");

const plain = browser(false, { readText: () => Promise.resolve("x") });
check(plain.pastes.length === 2 && plain.pastes.every((b) => b.hidden), "plain http: Paste buttons stay hidden");
const none = browser(true, undefined);
check(none.pastes.every((b) => b.hidden), "no clipboard API: Paste buttons stay hidden");

(async () => {
  for (const id of ["token", "aikey"]) {
    const refused = browser(true, { readText: () => Promise.reject(new Error("NotAllowedError")) });
    check(refused.pastes.every((b) => !b.hidden), `${id}: secure page with a clipboard shows Paste`);
    refused.pasteIt(id);
    await new Promise((r) => setTimeout(r, 10));
    const m = refused.els[id + "-msg"];
    check(m && !m.hidden && /did not let the page read the clipboard/.test(m.textContent) && refused.els[id].focused,
          `${id}: a refused read is explained next to the box, which gets the focus`);
    const allowed = browser(true, { readText: () => Promise.resolve("  abc123 \n") });
    allowed.pasteIt(id);
    await new Promise((r) => setTimeout(r, 10));
    check(allowed.els[id].value === "abc123" && allowed.els[id + "-msg"].hidden, `${id}: an allowed read fills the box`);
  }
  process.exit(failed ? 1 : 0);
})();
