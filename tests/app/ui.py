"""User-level actions on the Delta page: real mouse clicks at an element's position (after checking
the element is what a user would hit there), key presses and typed text, all sent as DevTools
Input events, plus helpers that read what the interface shows."""
import base64
import json
import time

from cdp import CdpError

ALT, CTRL, META, SHIFT = 1, 2, 4, 8

# key -> (code, windowsVirtualKeyCode, text)
KEYS = {
    "Enter": ("Enter", 13, "\r"),
    "Escape": ("Escape", 27, ""),
    "Tab": ("Tab", 9, ""),
    "Delete": ("Delete", 46, ""),
    "Backspace": ("Backspace", 8, ""),
    " ": ("Space", 32, " "),
    "ArrowDown": ("ArrowDown", 40, ""),
    "ArrowUp": ("ArrowUp", 38, ""),
    "ArrowLeft": ("ArrowLeft", 37, ""),
    "ArrowRight": ("ArrowRight", 39, ""),
    "Home": ("Home", 36, ""),
    "End": ("End", 35, ""),
    ",": ("Comma", 188, ","),
}


class UiFailure(AssertionError):
    pass


def js_string(value):
    return json.dumps(value)


class Ui:
    def __init__(self, page):
        self.page = page

    # ------------------------------------------------------------ reading

    def js(self, expression, timeout=30.0):
        return self.page.evaluate(expression, timeout=timeout)

    def wait(self, expression, timeout=10.0, interval=0.15, what=None):
        """Polls a JavaScript expression until it is truthy; returns its value."""
        end = time.monotonic() + timeout
        last = None
        while True:
            try:
                last = self.js(expression)
                if last:
                    return last
            except CdpError as error:
                last = "error: %s" % error
            if time.monotonic() >= end:
                raise UiFailure("timed out after %.0f s waiting for %s (last value %r)" % (timeout, what or expression, last))
            time.sleep(interval)

    def exists(self, selector):
        return bool(self.js("Boolean(document.querySelector(%s))" % js_string(selector)))

    def visible(self, selector):
        return bool(self.js("""(() => { const el = document.querySelector(%s); if (!el) return false;
            const r = el.getBoundingClientRect(); const s = getComputedStyle(el);
            return r.width > 0 && r.height > 0 && s.visibility !== 'hidden' && !el.closest('[hidden]'); })()""" % js_string(selector)))

    def text(self, selector):
        return self.js("(() => { const el = document.querySelector(%s); return el ? el.innerText.trim() : null; })()" % js_string(selector))

    def value(self, selector):
        return self.js("(() => { const el = document.querySelector(%s); return el ? el.value : null; })()" % js_string(selector))

    def active(self):
        """Describes the focused element: id, tag, data attributes and its text."""
        return self.js("""(() => { const el = document.activeElement; if (!el || el === document.body) return 'body';
            const label = el.id ? '#' + el.id : el.tagName.toLowerCase() + (el.dataset.close !== undefined ? '[data-close]' : '')
              + (el.getAttribute('type') ? '[type=' + el.getAttribute('type') + ']' : '');
            const dialog = el.closest('dialog');
            return label + (dialog ? ' in #' + dialog.id : '') + (el.tagName === 'BUTTON' ? ' "' + el.innerText.trim() + '"' : ''); })()""")

    def is_focused(self, selector):
        return bool(self.js("document.activeElement === document.querySelector(%s)" % js_string(selector)))

    def open_dialog(self):
        return self.js("(() => { const d = document.querySelector('dialog[open]'); return d ? d.id : null; })()")

    # ------------------------------------------------------------ pointer

    def _target(self, selector):
        return self.js("""(() => {
            const el = document.querySelector(%s);
            if (!el) return { missing: true };
            el.scrollIntoView({ block: 'nearest', inline: 'nearest' });
            const r = el.getBoundingClientRect();
            return { x: r.left + r.width / 2, y: r.top + r.height / 2, w: r.width, h: r.height,
                     disabled: Boolean(el.disabled) };
        })()""" % js_string(selector))

    def point_of(self, selector, timeout=8.0):
        """Waits until the element is present, has a size and stopped moving (dialogs animate in)."""
        end = time.monotonic() + timeout
        previous = None
        while True:
            box = self._target(selector)
            if not box.get("missing") and box["w"] > 0 and box["h"] > 0:
                if previous and abs(previous["x"] - box["x"]) < 0.5 and abs(previous["y"] - box["y"]) < 0.5 \
                        and abs(previous["w"] - box["w"]) < 0.5:
                    return box
                previous = box
            if time.monotonic() >= end:
                raise UiFailure("%s is not on screen (%r)" % (selector, box))
            time.sleep(0.08)

    def hit_check(self, selector, x, y):
        """True when a click at (x, y) lands on the element or inside it, as it would for a user."""
        return self.js("""(() => { const el = document.querySelector(%s); const hit = document.elementFromPoint(%f, %f);
            return Boolean(el && hit && (el === hit || el.contains(hit))); })()""" % (js_string(selector), x, y))

    def mouse(self, kind, x, y, button="left", buttons=0, clicks=1, modifiers=0):
        self.page.send("Input.dispatchMouseEvent", {"type": kind, "x": x, "y": y, "button": button,
                                                    "buttons": buttons, "clickCount": clicks, "modifiers": modifiers})

    def click(self, selector, modifiers=0, button="left", clicks=1, allow_disabled=False, timeout=7.0):
        # A user waits for a toast or an animation that covers the target; so does this click.
        end = time.monotonic() + timeout
        while True:
            box = self.point_of(selector)
            x, y = box["x"], box["y"]
            if self.hit_check(selector, x, y):
                break
            if time.monotonic() >= end:
                hit = self.js("(() => { const h = document.elementFromPoint(%f, %f); return h ? h.outerHTML.slice(0, 160) : null; })()" % (x, y))
                raise UiFailure("a click on %s would land on something else: %s" % (selector, hit))
            time.sleep(0.2)
        if box.get("disabled") and not allow_disabled:
            raise UiFailure("%s is disabled" % selector)
        mask = {"left": 1, "right": 2, "middle": 4}[button]
        self.mouse("mouseMoved", x, y, button="none", modifiers=modifiers)
        for count in range(1, clicks + 1):
            self.mouse("mousePressed", x, y, button=button, buttons=mask, clicks=count, modifiers=modifiers)
            self.mouse("mouseReleased", x, y, button=button, buttons=0, clicks=count, modifiers=modifiers)
        return box

    def double_click(self, selector):
        return self.click(selector, clicks=2)

    def right_click(self, selector):
        return self.click(selector, button="right")

    # ------------------------------------------------------------ keyboard

    def key(self, key, modifiers=0):
        if key in KEYS:
            code, vk, text = KEYS[key]
        elif len(key) == 1 and key.isalpha():
            code, vk, text = "Key" + key.upper(), ord(key.upper()), key
        elif len(key) == 1 and key.isdigit():
            code, vk, text = "Digit" + key, ord(key), key
        else:
            raise ValueError("unknown key " + key)
        if modifiers & (CTRL | ALT | META):
            text = ""
        if modifiers & SHIFT and key == "Tab":
            text = ""
        down = {"type": "keyDown" if text else "rawKeyDown", "key": key, "code": code, "windowsVirtualKeyCode": vk,
                "nativeVirtualKeyCode": vk, "modifiers": modifiers}
        if text:
            down["text"] = text
            down["unmodifiedText"] = text
        self.page.send("Input.dispatchKeyEvent", down)
        self.page.send("Input.dispatchKeyEvent", {"type": "keyUp", "key": key, "code": code, "windowsVirtualKeyCode": vk,
                                                   "nativeVirtualKeyCode": vk, "modifiers": modifiers})

    def type(self, text):
        """Types text into the focused element. Line breaks are pressed as Enter."""
        lines = text.split("\n")
        for index, line in enumerate(lines):
            if line:
                self.page.send("Input.insertText", {"text": line})
            if index + 1 < len(lines):
                self.key("Enter")

    def fill(self, selector, text):
        """Clicks into a field, selects what is there, and types the new text over it."""
        self.click(selector)
        self.key("a", CTRL)
        self.key("Delete")
        if text:
            self.type(text)
        actual = self.value(selector)
        if actual != text.replace("\r", ""):
            raise UiFailure("%s holds %r after typing %r" % (selector, actual, text))

    # ------------------------------------------------------------ drag and drop

    def drop(self, x, y, items=None, files=None):
        data = {"items": items or [], "dragOperationsMask": 1}
        if files:
            data["files"] = files
        for kind in ("dragEnter", "dragOver", "drop"):
            self.page.send("Input.dispatchDragEvent", {"type": kind, "x": x, "y": y, "data": data})

    # ------------------------------------------------------------ evidence

    def screenshot(self, path, timeout=5.0):
        """Saves what the page paints. Returns None when no frame comes (for example while another
        window covers Delta completely, Chromium may stop producing frames)."""
        try:
            shot = self.page.send("Page.captureScreenshot", {"format": "png"}, timeout=timeout)
            with open(path, "wb") as handle:
                handle.write(base64.b64decode(shot["data"]))
            return path
        except Exception:
            return None

    # ------------------------------------------------------------ Delta specifics

    def bridge(self, command, args=None):
        """Runs one bridge command inside the page, the same way the interface does.
        Used only for setup and for cross-checking what the interface shows."""
        expression = ("import('./js/bridge.js').then((m) => m.call(%s, %s)).catch((e) => ({ failed: e.message }))"
                      % (js_string(command), json.dumps(args or {})))
        return self.js(expression)

    def jobs(self):
        reply = self.bridge("snapshot")
        if reply.get("failed"):
            raise UiFailure("snapshot failed: " + reply["failed"])
        return reply["jobs"]

    def job(self, job_id):
        return next((job for job in self.jobs() if job["id"] == job_id), None)

    def rows(self):
        """What the list shows: one entry per visible row."""
        return self.js("""[...document.querySelectorAll('#rows .row')].map((row) => ({
            id: Number(row.dataset.id), status: row.dataset.status,
            name: row.querySelector('.name-text b').textContent, sub: row.querySelector('.name-text span').textContent,
            size: row.querySelector('.cell-size').textContent, state: row.querySelector('.state').innerText.trim(),
            percent: row.querySelector('output').textContent, speed: row.querySelector('.cell-speed').textContent,
            eta: row.querySelector('.cell-eta').textContent, selected: row.getAttribute('aria-selected') === 'true',
            cursor: row.hasAttribute('data-cursor'), toggle: row.querySelector('[data-act="toggle"]').title }))""")

    def row(self, job_id):
        return next((row for row in self.rows() if row["id"] == job_id), None)

    def row_by_name(self, name):
        return next((row for row in self.rows() if row["name"] == name), None)

    def stage(self):
        return self.js("""(() => { const card = document.querySelector('#stage-card');
            const now = card.querySelector('.now');
            if (!now) return { empty: true, text: card.innerText };
            const stats = {};
            now.querySelectorAll('.stat').forEach((s) => { stats[s.querySelector('dt').textContent] = s.querySelector('dd').innerText; });
            return { job: Number(card.dataset.job), title: now.querySelector('h1').textContent, percent: now.querySelector('.now-percent').innerText,
                     state: now.querySelector('.state').innerText.trim(), note: now.querySelector('.now-note').textContent,
                     toggle: now.querySelector('[data-stage="toggle"]').innerText.trim(), stats }; })()""")

    def toasts(self):
        return self.js("[...document.querySelectorAll('#toasts .toast')].map((t) => t.innerText.trim())")

    def tab_counts(self):
        return self.js("""Object.fromEntries([...document.querySelectorAll('#tabs .tab')].map((t) =>
            [t.dataset.tab, { count: Number(t.querySelector('.count').textContent), hidden: t.hidden, selected: t.getAttribute('aria-selected') === 'true' }]))""")
