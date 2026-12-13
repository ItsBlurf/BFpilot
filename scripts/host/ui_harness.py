"""Shared helpers for BFpilot browser tests against the host server.

Run with the workspace Playwright copy, for example:
  PYTHONPATH=<workspace>/build/bfpilot-archive-ab-20261130/browser-lib python scripts/host/ui_x.py
The server URL comes from BFPILOT_URL (default http://127.0.0.1:5905/).
"""
import json
import os
from pathlib import Path

from playwright.sync_api import sync_playwright

URL = os.environ.get("BFPILOT_URL", "http://127.0.0.1:5905/")
WORKSPACE = Path(__file__).resolve().parents[4]
AXE = Path(os.environ.get("BFPILOT_AXE",
                          WORKSPACE / "tools/agent-support/node_modules/axe-core/axe.min.js"))
PS5_UA = ("Mozilla/5.0 (PlayStation; PlayStation 5/11.60) AppleWebKit/605.1.15 "
          "(KHTML, like Gecko) Version/15.4 Safari/605.1.15")
VIEWPORTS = [
    ("ps5-tv", 1540, 700, PS5_UA),  # what the console browser reports on a 1080p TV
    ("ps5-1080", 1920, 1080, PS5_UA),
    ("ps5-720", 1280, 720, PS5_UA),
    ("desktop", 1440, 900, None),
    ("phone", 390, 844, None),
]

# A scriptable controller: window.__pad.press(index) taps a button for one frame
# set; window.__pad.axis(i, v) moves a stick. pollGamepad reads it like a real pad.
GAMEPAD_STUB = """
(() => {
  const buttons = Array.from({length: 17}, () => ({pressed: false, touched: false, value: 0}));
  const axes = [0, 0, 0, 0];
  const pad = {id: 'stub (Vendor: 054c Product: 0ce6)', index: 0, connected: true,
               mapping: 'standard', timestamp: 0, buttons, axes};
  navigator.getGamepads = () => [pad, null, null, null];
  window.__pad = {
    down(i) { buttons[i].pressed = true; buttons[i].value = 1; pad.timestamp++; },
    up(i) { buttons[i].pressed = false; buttons[i].value = 0; pad.timestamp++; },
    async press(i, ms = 120) { this.down(i); await new Promise(r => setTimeout(r, ms));
                               this.up(i); await new Promise(r => setTimeout(r, ms)); },
    axis(i, v) { axes[i] = v; pad.timestamp++; },
  };
  window.addEventListener('load', () => window.dispatchEvent(
    Object.assign(new Event('gamepadconnected'), {gamepad: pad})));
})();
"""

PAD = {"cross": 0, "circle": 1, "square": 2, "triangle": 3, "l1": 4, "r1": 5,
       "l2": 6, "r2": 7, "up": 12, "down": 13, "left": 14, "right": 15}


def run_axe(page):
    page.add_script_tag(path=str(AXE))
    return page.evaluate("""async () => (await axe.run({runOnly: {type: 'tag',
        values: ['wcag2a', 'wcag2aa', 'wcag21a', 'wcag21aa']}})).violations
        .map(v => ({id: v.id, nodes: v.nodes.slice(0, 3).map(n => n.target.join(' '))}))""")


def overflow(page):
    """Elements wider than the viewport, or text clipped horizontally."""
    return page.evaluate("""() => {
      const w = document.documentElement.clientWidth, out = [];
      for (const el of document.querySelectorAll('body *')) {
        const r = el.getBoundingClientRect();
        if (!r.width || getComputedStyle(el).visibility === 'hidden') continue;
        if (r.right > w + 1 && !el.closest('[data-scroll-x]'))
          out.push((el.id ? '#' + el.id : el.tagName.toLowerCase()) + ' ' + Math.round(r.right));
      }
      return out.slice(0, 10);
    }""")


def session(viewport, stub_pad=True):
    """Context manager-like generator: yields (browser, page) for one viewport."""
    name, w, h, ua = viewport
    pw = sync_playwright().start()
    browser = pw.chromium.launch(channel="chrome", headless=True)
    ctx = browser.new_context(viewport={"width": w, "height": h}, user_agent=ua,
                              device_scale_factor=1)
    if stub_pad:
        ctx.add_init_script(GAMEPAD_STUB)
    page = ctx.new_page()
    errors = []
    page.on("pageerror", lambda e: errors.append(str(e)))
    return pw, browser, page, errors


def report(results, path=None):
    text = json.dumps(results, indent=2)
    if path:
        Path(path).write_text(text)
    print(text)
