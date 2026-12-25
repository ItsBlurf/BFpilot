/*
 * BFpilot 0.5.0 sections: Packages, Payloads, Storage, Settings.
 * Loaded on first use by files.html; Files stays the default view.
 * Uses window.BF (api, toast, formatText, shortSize, showSection, openInFiles,
 * installPaths) from files.html. MIT, written for BFpilot.
 *
 * Layout: each section fills the screen below the top bar. A list of views
 * on the left (with counts), the open view on the right; only the right side
 * scrolls. Items with pictures are cards in a grid so a TV screen shows many
 * at once. The D-pad (arrow keys) moves focus to the nearest control in that
 * direction; Cross presses it.
 */
(function () {
  'use strict';
  const BF = window.BF;
  const t = (s, v) => BF.formatText(s, v);
  const msg = (s) => BF.translateMessage(s); // a message from the PS5 side
  const size = (n) => BF.shortSize(Number(n || 0)) || '0 B';

  /* ---------------------------------------------------------------- helpers */
  function h(tag, attrs, ...children) {
    const node = document.createElement(tag);
    for (const [k, v] of Object.entries(attrs || {})) {
      if (v === null || v === undefined || v === false) continue;
      if (k === 'class') node.className = v;
      else if (k === 'text') node.textContent = v;
      else if (k.startsWith('on')) node.addEventListener(k.slice(2), v);
      else if (k === 'dataset') Object.assign(node.dataset, v);
      else node.setAttribute(k, v === true ? '' : v);
    }
    for (const child of children.flat()) {
      if (child === null || child === undefined || child === false) continue;
      node.append(child instanceof Node ? child : document.createTextNode(String(child)));
    }
    return node;
  }
  /* New contents, without the null/false holes conditional parts leave. */
  function put(node, ...kids) {
    node.textContent = '';
    node.append(...kids.flat().filter(k => k !== null && k !== undefined && k !== false));
  }
  const button = (label, onclick, cls, attrs) => h('button', Object.assign({ type: 'button', class: cls || null, onclick }, attrs || {}), label);

  async function get(url) {
    return BF.api(url);
  }
  /* Mutating calls: POST with the extras action header; JSON body optional. */
  async function post(url, params, json) {
    const q = params ? '?' + new URLSearchParams(params) : '';
    const init = { method: 'POST', cache: 'no-store', headers: { 'X-BFpilot-Action': 'extras' } };
    if (json !== undefined) { init.headers['Content-Type'] = 'application/json'; init.body = JSON.stringify(json); }
    const r = await fetch(url + q, init);
    const body = await r.json().catch(() => null);
    if (!body || typeof body.ok !== 'boolean') throw new Error(t('Invalid response'));
    if (!r.ok || body.ok === false) {
      const e = new Error(body.error || ('HTTP ' + r.status));
      e.status = r.status;
      e.body = body;
      BF.featureOffReply(body);
      throw e;
    }
    return body;
  }
  function fail(err) { BF.toast(err.message || String(err), 'err'); }
  function when(sec) {
    if (!sec) return t('never');
    return new Date(sec * 1000).toLocaleString(BF.dateLocale());
  }
  /* Icon that falls back to the plain tile when the image cannot be decoded. */
  function img(src, glyph) {
    const node = h('img', { src, alt: '', loading: 'lazy' });
    node.addEventListener('error', () => node.replaceWith(tile(glyph)), { once: true });
    return node;
  }
  function tile(glyph) { return h('div', { class: 'sx-icon', 'aria-hidden': 'true' }, glyph || ''); }
  /* GitHub pictures load one after another: the first look-up of each asks
   * GitHub, and the browser's few connections stay free for the lists. */
  const picQueue = [];
  let picBusy = false;
  function pumpPictures() {
    if (picBusy) return;
    let next = picQueue.shift();
    while (next && !next.alive()) next = picQueue.shift();
    if (!next) return;
    picBusy = true;
    const done = () => { picBusy = false; pumpPictures(); };
    next.node.addEventListener('load', done, { once: true });
    next.node.addEventListener('error', () => { next.node.replaceWith(next.fallback()); done(); }, { once: true });
    next.node.src = next.src;
  }
  function queuedImg(src, cls, fallback) {
    const node = h('img', { alt: '', class: cls });
    picQueue.push({ node, src, fallback, alive: viewAlive() });
    setTimeout(pumpPictures, 0);
    return node;
  }
  const repoPic = (repo) => queuedImg('/api/payloads/github/icon?' + new URLSearchParams({ repo }), 'sx-chip-pic',
    () => h('span', { class: 'sx-chip-pic sx-icon', 'aria-hidden': 'true' }, repo.charAt(0).toUpperCase()));
  function empty(text) { return h('p', { class: 'sx-empty' }, text); }
  function warn(text) { return h('p', { class: 'sx-warn' }, text); }
  function note(text) { return h('p', { class: 'sx-note' }, text); }
  function badge(text, kind) { return h('span', { class: 'sx-badge ' + (kind || '') }, text); }
  const ext = (name) => (String(name).split('.').pop() || '').toUpperCase().slice(0, 4);

  /* Filter chips: [[key, label, count?]]; the picked one is pressed. */
  function chips(label, items, current, onpick) {
    return h('div', { class: 'sx-chips', role: 'group', 'aria-label': label },
      items.map(([key, text, count, pic]) => button([pic || null, text, count !== undefined ? h('span', { class: 'sx-count' }, String(count)) : null],
        () => onpick(key), null, { 'aria-pressed': String(key === current), dataset: { key: String(key) } })));
  }

  /* A card: picture, name line, detail lines, actions along the bottom. */
  function card(pic, name, lines, acts, extra) {
    return h('div', Object.assign({ class: 'sx-card' }, extra || {}),
      pic, h('div', { class: 'sx-main' }, h('div', { class: 'sx-name' }, name), lines.filter(Boolean).map(l =>
        typeof l === 'string' ? h('div', { class: 'sx-sub', text: l }) : l)),
      h('div', { class: 'sx-acts' }, acts));
  }
  /* A full-width row for lists without pictures. */
  function row(name, lines, acts) {
    return h('div', { class: 'sx-row' }, h('div', { class: 'sx-main' }, h('div', { class: 'sx-name' }, name),
      lines.filter(Boolean).map(l => typeof l === 'string' ? h('div', { class: 'sx-sub', text: l }) : l)),
      h('div', { class: 'sx-acts' }, acts));
  }

  /* Timers belong to the open view and stop when it changes. A view that
   * waited for the console asks alive() before it draws or starts a timer. */
  const timers = new Set();
  let viewId = 0;
  function viewAlive() { const id = viewId; return () => id === viewId; }
  function every(ms, fn) {
    let busy = false; // a slow console never gets overlapping requests
    timers.add(setInterval(async () => {
      if (busy) return;
      busy = true;
      try { await fn(); } finally { busy = false; }
    }, ms));
  }
  function later(ms, fn) { timers.add(setTimeout(fn, ms)); }
  function stopTimers() { viewId++; for (const id of timers) { clearInterval(id); clearTimeout(id); } timers.clear(); }

  /* ---------------------------------------------------------------- style */
  const css = `
  .sx-page { --sx-fs: calc(15px * var(--ts)); --sx-name: calc(16px * var(--ts)); --sx-sub: calc(13.5px * var(--ts)); --sx-ctl: calc(36px * var(--ts)); --sx-pic: calc(64px * var(--ts));
    display: grid; grid-template-columns: calc(220px * var(--ts)) minmax(0, 1fr); gap: calc(14px * var(--ts)); font-size: var(--sx-fs); min-height: 0; }
  .sx-page.nonav { grid-template-columns: minmax(0, 1fr); }
  .ps5 .sx-page { --sx-fs: calc(17px * var(--ts)); --sx-name: calc(18px * var(--ts)); --sx-sub: calc(15px * var(--ts)); --sx-ctl: calc(42px * var(--ts)); --sx-pic: calc(76px * var(--ts)); }
  .sx-page button, .sx-page select, .sx-page input:not([type="checkbox"]) { min-height: var(--sx-ctl); font-size: var(--sx-fs); }
  .sx-page button { padding: 0 calc(14px * var(--ts)); }
  .sx-nav { display: flex; flex-direction: column; gap: calc(6px * var(--ts)); min-height: 0; overflow: auto; }
  .sx-tabs { display: contents; }
  .sx-page [hidden] { display: none !important; }
  .sx-scroll > * + * { margin-top: calc(12px * var(--ts)); }
  .sx-nav h2 { margin: calc(2px * var(--ts)) 0 calc(8px * var(--ts)); font-size: calc(var(--sx-name) + 4px * var(--ts)); }
  .sx-nav button { display: flex; justify-content: space-between; align-items: center; gap: calc(8px * var(--ts)); text-align: start; width: 100%; }
  .sx-nav button[aria-selected="true"], .sx-chips button[aria-pressed="true"] {
    border-color: #426f59; background: #183126; color: #c6e8d6; font-weight: 600; }
  .sx-nav .sx-thanks { margin-top: calc(8px * var(--ts)); }
  .sx-thanks b, .sx-thanks a, .sx-support b { color: #a9e2c4; font-weight: 600; }
  .sx-page .sx-thanks a:focus-visible { border-radius: 4px; }
  .sx-count { color: var(--muted); font-weight: 400; font-size: var(--sx-sub); }
  .sx-pane { display: flex; flex-direction: column; gap: calc(10px * var(--ts)); min-height: 0; min-width: 0; }
  .sx-bar-top { display: flex; flex-wrap: wrap; gap: calc(8px * var(--ts)); align-items: center; }
  .sx-bar-top h3 { margin: 0 calc(6px * var(--ts)) 0 0; font-size: var(--sx-name); }
  .sx-scroll { flex: 1 1 auto; min-height: 0; overflow: auto; padding: calc(2px * var(--ts)) calc(4px * var(--ts)) calc(12px * var(--ts)) calc(2px * var(--ts)); }
  .ps5 .sx-scroll { margin-right: -8px; padding-right: 12px; } /* the scrollbar lies beside the panels */
  .sx-panel { border: 1px solid var(--line); border-radius: 8px; background: var(--panel); padding: calc(14px * var(--ts));
    box-shadow: 0 8px 22px var(--shadow); min-width: 0; }
  .sx-panel h3 { margin: 0 0 calc(10px * var(--ts)); font-size: var(--sx-name); }
  .sx-chips { display: flex; flex-wrap: wrap; gap: calc(6px * var(--ts)); }
  #sx-language button { padding: 0 calc(7px * var(--ts)); }
  .sx-chips .sx-chip-pic { width: calc(22px * var(--ts)); height: calc(22px * var(--ts)); border-radius: 5px; object-fit: cover;
    vertical-align: middle; margin: calc(-3px * var(--ts)) calc(8px * var(--ts)) 0 calc(-4px * var(--ts)); background: var(--soft); }
  .ps5 .sx-chips .sx-chip-pic { width: calc(26px * var(--ts)); height: calc(26px * var(--ts)); }
  .sx-chips span.sx-chip-pic { display: inline-grid; font-size: calc(12px * var(--ts)); }
  .sx-chips .sx-count { margin-left: calc(8px * var(--ts)); }
  .sx-cards { display: grid; grid-template-columns: repeat(auto-fill, minmax(calc(360px * var(--ts)), 1fr)); gap: calc(10px * var(--ts)); }
  .sx-card { display: grid; grid-template-columns: var(--sx-pic) minmax(0, 1fr); gap: calc(10px * var(--ts)) calc(12px * var(--ts)); align-content: start;
    padding: calc(12px * var(--ts)); border: 1px solid var(--line); border-radius: 8px; background: var(--panel-2); min-width: 0; }
  .sx-card > .sx-acts { grid-column: 1 / -1; }
  .sx-card img, .sx-icon { width: var(--sx-pic); height: var(--sx-pic); border-radius: 8px; object-fit: cover; background: var(--soft); }
  .sx-icon { display: grid; place-items: center; color: var(--muted); font-weight: 700; font-size: var(--sx-sub); letter-spacing: .04em; }
  .sx-row { display: grid; grid-template-columns: minmax(0, 1fr) auto; gap: calc(12px * var(--ts)); align-items: center;
    padding: calc(10px * var(--ts)) calc(12px * var(--ts)); border: 1px solid var(--line); border-radius: 8px; background: var(--panel-2); }
  .sx-rows { display: grid; gap: calc(8px * var(--ts)); }
  .sx-main { min-width: 0; }
  .sx-name { font-weight: 600; font-size: var(--sx-name); overflow-wrap: anywhere; line-height: 1.3; }
  .sx-sub { color: var(--muted); font-size: var(--sx-sub); overflow-wrap: anywhere; margin-top: calc(3px * var(--ts)); line-height: 1.35; }
  .sx-sub.clamp { display: -webkit-box; -webkit-line-clamp: 2; -webkit-box-orient: vertical; overflow: hidden; }
  .sx-acts { display: flex; gap: calc(8px * var(--ts)); flex-wrap: wrap; align-items: center; }
  .sx-row > .sx-acts { justify-content: flex-end; }
  /* A release with its files: the name above, the files below on the full width. */
  .sx-row.sx-rel { grid-template-columns: minmax(0, 1fr); }
  .sx-row.sx-rel > .sx-acts { justify-content: flex-start; }
  .sx-badge { display: inline-block; border: 1px solid var(--line); border-radius: 999px; padding: 1px calc(10px * var(--ts));
    font-size: var(--sx-sub); font-weight: 400; color: var(--muted); margin-left: calc(8px * var(--ts)); vertical-align: 1px; }
  .sx-badge.ok { color: #a9e2c4; border-color: #426f59; }
  .sx-badge.warn { color: #e6d79c; border-color: #6b6136; }
  .sx-badge.bad { color: var(--red); border-color: #71333a; }
  .sx-empty { color: var(--muted); margin: calc(8px * var(--ts)) 0; }
  .sx-note { color: var(--muted); font-size: var(--sx-sub); margin: 0; line-height: 1.4; }
  .sx-warn { overflow-wrap: anywhere; color: #e6d79c; font-size: var(--sx-sub); margin: 0; }
  .sx-form { display: flex; gap: calc(8px * var(--ts)); flex-wrap: wrap; align-items: center; }
  .sx-page input[type="text"], .sx-page input[type="url"], .sx-page input[type="number"], .sx-page select {
    padding: calc(6px * var(--ts)) calc(10px * var(--ts)); color: var(--ink); background: var(--paper); border: 1px solid #3b4d60;
    border-radius: 4px; font: inherit; min-width: 0; }
  .sx-page input[type="text"], .sx-page input[type="url"] { flex: 1 1 calc(260px * var(--ts)); }
  .sx-page input[type="number"] { width: 6em; }
  .sx-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(calc(380px * var(--ts)), 1fr)); gap: calc(12px * var(--ts)); }
  .sx-meter { height: calc(10px * var(--ts)); border-radius: 5px; background: var(--soft); overflow: hidden; margin-top: calc(8px * var(--ts)); }
  .sx-meter > span { display: block; height: 100%; background: var(--deep-2); }
  .sx-kv { display: grid; grid-template-columns: auto 1fr; gap: calc(6px * var(--ts)) calc(16px * var(--ts)); margin: 0; }
  .sx-kv + .sx-note { margin-top: calc(8px * var(--ts)); }
  .sx-kv dt { color: var(--muted); }
  .sx-kv dd { margin: 0; font-weight: 600; }
  .sx-big { font-size: calc(var(--sx-name) + 6px * var(--ts)); font-weight: 700; }
  .sx-size { font-weight: 700; white-space: nowrap; }
  .sx-page label { display: inline-flex; align-items: center; gap: calc(8px * var(--ts)); }
  .sx-page input[type="checkbox"] { width: calc(22px * var(--ts)); height: calc(22px * var(--ts)); min-height: 0; margin: 0; }
  .sx-page :focus-visible { outline: none; border-color: var(--deep-2); box-shadow: 0 0 0 3px var(--focus); }
  .sx-page .sx-card:focus-within, .sx-page .sx-row:focus-within { border-color: #35594a; }
  /* Settings: two even columns; every option is one line with its control at the end. */
  .sx-set { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: calc(12px * var(--ts)); }
  .sx-col, .sx-set .sx-panel { display: flex; flex-direction: column; min-width: 0; }
  .sx-col > .sx-panel + .sx-panel { margin-top: calc(12px * var(--ts)); flex: 1 1 auto; }
  .sx-set h3 { margin-bottom: calc(6px * var(--ts)); }
  .sx-opt { display: flex; gap: calc(16px * var(--ts)); align-items: center; flex: 1 1 auto;
    padding: calc(8px * var(--ts)) 0; border-top: 1px solid var(--line); }
  .sx-two { flex: none; display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); column-gap: calc(30px * var(--ts)); }
  .sx-two .sx-opt { padding: calc(3px * var(--ts)) 0; }
  .sx-set h3 .sx-note { margin-left: calc(12px * var(--ts)); font-weight: 400; }
  .sx-set h3 .sx-thanks, .w-nav .sx-set h3 .sx-note { display: block; margin: calc(2px * var(--ts)) 0 0; }
  .sx-opt > .sx-main { flex: 1 1 0; }
  .sx-opt > .sx-acts { flex: none; flex-wrap: nowrap; }
  /* The standard PS5 view is only 700px tall. Keep all controls and
     the extra DNS status line visible without shrinking the text. */
  .ps5:not(.full) .sx-set .sx-panel { padding-top:calc(9px * var(--ts)); padding-bottom:calc(9px * var(--ts)); }
  .ps5:not(.full) .sx-panel > .sx-opt { padding:calc(2px * var(--ts)) 0; }
  .ps5:not(.full) .sx-set .sx-opt .sx-name { line-height: 1.2; }
  .ps5:not(.full) .sx-set .sx-opt .sx-note { margin-top: 1px; line-height: 1.25; }
  .full .sx-opt { padding: calc(14px * var(--ts)) 0; }
  .full .sx-facts { margin: calc(10px * var(--ts)) 0 calc(20px * var(--ts)); row-gap: calc(18px * var(--ts)); }
  .sx-opt .sx-name { display: block; cursor: inherit; }
  .sx-opt .sx-note { margin-top: calc(2px * var(--ts)); }
  .sx-opt .sx-note:empty { display: none; }
  .sx-opt.choice { flex-wrap: wrap; row-gap: calc(6px * var(--ts)); }
  .sx-opt.choice > .sx-main { min-width: min(100%, 10em); }
  .sx-opt.choice > .sx-acts { min-width: 0; max-width: 100%; }
  .sx-opt.choice > .sx-acts > div { min-width: 0; }
  .sx-opt > .sx-acts > :last-child, .sx-opt .sx-chips > :last-child { margin-right: 0; }
  .sx-facts { display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: calc(10px * var(--ts)) calc(16px * var(--ts)); margin: calc(4px * var(--ts)) 0 calc(12px * var(--ts)); }
  .sx-facts.four { grid-template-columns: repeat(4, minmax(0, 1fr)); }
  .sx-facts dt { color: var(--muted); font-size: var(--sx-sub); }
  .sx-facts dd { margin: calc(2px * var(--ts)) 0 0; font-weight: 600; overflow-wrap: anywhere; }
  .sx-facts.four dd { font-size: calc(var(--sx-name) + 4px * var(--ts)); }
  .sx-cache { position: relative; padding-right: calc(80px * var(--ts)); }
  .sx-cache button { position: absolute; right: 0; top: 50%; margin: calc(var(--sx-ctl) / -2) 0 0; }
  .w-mid .sx-cache { padding: 0; }
  .w-mid .sx-cache button { display: block; position: static; margin: calc(6px * var(--ts)) 0 0; }
  [dir="rtl"]:not(.w-mid) .sx-cache { padding-right: 0; padding-left: calc(80px * var(--ts)); }
  [dir="rtl"] .sx-cache button { right: auto; left: 0; }
  [dir="rtl"] .sx-set h3 .sx-note { margin-left: 0; margin-right: calc(12px * var(--ts)); }
  [dir="rtl"] .sx-chips .sx-count { margin-left: 0; margin-right: calc(8px * var(--ts)); }
  .sx-step { display: flex; }
  .sx-step button { width: var(--sx-ctl); padding: 0; font-size: calc(var(--sx-name) + 2px * var(--ts)); }
  .sx-step button:first-child { border-radius: 6px 0 0 6px; }
  .sx-step button:last-child { border-radius: 0 6px 6px 0; }
  .sx-page .sx-step input[type="text"] { flex: none; width: 3.2em; text-align: center; border-radius: 0; border-color: var(--line); border-left: 0; border-right: 0; }
  .sx-step :focus { position: relative; }
  .sx-page input.sx-switch { -webkit-appearance: none; appearance: none; flex: none; position: relative; cursor: pointer;
    width: calc(54px * var(--ts)); height: calc(30px * var(--ts)); border: 1px solid #3b4d60; border-radius: 999px; background: var(--paper); }
  .sx-page input.sx-switch::before { content: ""; position: absolute; left: calc(3px * var(--ts)); top: 50%; width: calc(22px * var(--ts)); height: calc(22px * var(--ts));
    margin-top: calc(-11px * var(--ts)); border-radius: 50%; background: var(--muted); transition: transform .12s; }
  .sx-page input:disabled { opacity: .5; cursor: default; }
  .sx-set .off .sx-name, .sx-set .off .sx-facts dd { color: var(--muted); }
  .sx-page input.sx-switch:checked { background: #1f4a37; border-color: #426f59; }
  .sx-page input.sx-switch:checked::before { background: #c6e8d6; transform: translateX(calc(24px * var(--ts))); }
  .old-focus .sx-page :focus { outline: none; border-color: var(--deep-2); box-shadow: 0 0 0 3px var(--focus); }
  /* w-nav: a page up to 760px wide at normal text size (BFText in files.html). */
  .w-nav .sx-page { grid-template-columns: minmax(0, 1fr); }
  .w-nav .sx-nav { flex-direction: row; flex-wrap: wrap; overflow: visible; }
  .w-nav .sx-nav h2 { width: 100%; }
  .w-nav .sx-nav .sx-thanks { width: 100%; margin: 0; }
  .w-nav .sx-nav button { width: auto; }
  .w-nav .sx-page button { max-width: 100%; white-space: normal; overflow-wrap: anywhere; }
  .w-nav .sx-cards, .w-nav .sx-grid { grid-template-columns: minmax(0, 1fr); }
  .w-nav .sx-row, .w-nav .sx-two, .w-nav .sx-set { grid-template-columns: minmax(0, 1fr); }
  .w-nav .sx-opt:not(.sw) { display: block; }
  .w-nav .sx-opt .sx-chips { flex-wrap: wrap; }
  .w-nav .sx-opt:not(.sw) > .sx-acts { margin-top: calc(8px * var(--ts)); flex-wrap: wrap; }
  .w-nav .sx-facts, .w-nav .sx-facts.four { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .w-nav .sx-row > .sx-acts { justify-content: flex-start; }
  `;
  window.BFOldStyles(document.head.appendChild(h('style', { id: 'sections-style' }, css)));

  /* ---------------------------------------------------------------- frame */
  /* The page frame of one section: title + view list on the left, the open
   * view on the right. views: [[key, label]]; counts are filled in later. */
  /* A thank-you to the creator whose work inspired a feature: their donation page,
   * or their project when they have none, and where to find their donation
   * options. On the PS5 a link would leave BFpilot, so the profile is spelled out. */
  const CREATORS = {
    packages: ['ItsPLK', 'https://github.com/itsPLK/ps5-pkg-manager/blob/main/DONATE.md', 'github.com/itsPLK'],
    payloads: ['ItsPLK', 'https://github.com/itsPLK/ps5-payload-manager/blob/main/DONATE.md', 'github.com/itsPLK'],
    storage: ['igorwojda', 'https://github.com/igorwojda/ps5-disk-space-analyzer', 'github.com/igorwojda'],
    fan: ['drakmor', 'https://github.com/drakmor/fan_target', 'github.com/drakmor']
  };
  function thanks(feature, tag) {
    const [name, href, profile] = CREATORS[feature], [before, after] = t('Like this feature? Support {name}:').split('{name}');
    const who = document.documentElement.classList.contains('ps5') ? h('b', { text: name }) : h('a', { href, target: '_blank', rel: 'noopener noreferrer', text: name });
    return h(tag, { class: 'sx-note sx-thanks' }, before, who, after, ' ',
      h('span', { class: 'sx-thanks-where', text: t('donation options on {profile}.', { profile }) }));
  }
  function frame(title, views, currentView, onview, feature) {
    const pane = h('section', { class: 'sx-pane', 'aria-label': title });
    let nav = null;
    const navButtons = new Map();
    if (views) {
      nav = h('nav', { class: 'sx-nav', 'aria-label': title }, h('h2', { text: title }),
        h('div', { class: 'sx-tabs', role: 'tablist', 'aria-label': title }, views.map(([key, label]) => {
          const b = button([h('span', {}, label), h('span', { class: 'sx-count' })], () => onview(key), null,
            { role: 'tab', 'aria-selected': String(key === currentView), dataset: { view: key } });
          navButtons.set(key, b);
          return b;
        })), thanks(feature, 'p'));
    }
    const page = h('div', { class: 'sx-page' + (views ? '' : ' nonav') }, nav, pane);
    return {
      page, pane, nav,
      select(key) { for (const [k, b] of navButtons) b.setAttribute('aria-selected', String(k === key)); },
      count(key, n) { const b = navButtons.get(key); if (b) b.lastChild.textContent = n === undefined || n === null ? '' : String(n); }
    };
  }
  /* Pane contents: a fixed top bar and a scrolling body. */
  function paneParts(pane, top) {
    const scroll = h('div', { class: 'sx-scroll' });
    put(pane, top ? h('div', { class: 'sx-bar-top' }, top) : null, scroll);
    return scroll;
  }

  /* ================================================================ Payloads */
  const pay = { view: 'library', repo: '', source: 0, category: '', filter: '', showSystem: false };

  async function renderPayloads(root) {
    const f = frame(t('Payloads'), [['library', t('Library')], ['github', t('GitHub')], ['catalog', t('Catalog')],
      ['running', t('Running')], ['autoload', t('Autoload')]], pay.view, (k) => { pay.view = k; f.select(k); openView(); }, 'payloads');
    put(root, f.page);
    payFrame = f;
    const job = jobBox();
    async function openView() {
      stopTimers();
      put(f.pane, empty(t('Loading…')));
      every(700, job.tick);
      const alive = viewAlive();
      const fn = { library: payLibrary, github: payGithub, catalog: payCatalog, running: payRunning, autoload: payAutoload }[pay.view];
      try { await fn(f.pane, job.box); } catch (e) { if (alive()) put(f.pane, warn(msg(e.message || String(e)))); }
    }
    refreshPayCounts();
    await openView();
  }
  let payFrame = null;
  async function refreshPayCounts() {
    const f = payFrame;
    if (!f) return;
    get('/api/payloads/library').then(l => f.count('library', l.payloads.length)).catch(() => {});
    get('/api/payloads/autoload').then(a => f.count('autoload', a.config.entries.length || '')).catch(() => {});
    get('/api/system/processes').then(p => f.count('running', p.processes.filter(x => x.kind === 'started' || x.kind === 'payload').length)).catch(() => {});
  }

  /* Download job status, shared by GitHub and catalog downloads. A download
   * that fails at once (no internet, no DNS) ends before the first look, so
   * one started here is watched from its start (startedAt) to its result. */
  let startedAt = 0;
  function jobBox() {
    const box = h('div', { class: 'sx-panel', id: 'sx-job', hidden: true });
    let lastState = '';
    const tick = async () => {
      let j;
      const alive = viewAlive(), asked = Date.now();
      try { j = await get('/api/payloads/job'); } catch (e) { return; }
      if (!alive()) return;
      const running = j.state === 'running';
      if (running) startedAt = 0;
      else if (startedAt && asked >= startedAt && j.state !== 'idle') { startedAt = 0; lastState = 'running'; }
      // Show a running job, and the result of one this view watched finish.
      if (!running && lastState !== 'running') { lastState = j.state; return; }
      box.hidden = !running;
      const pct = j.total ? Math.floor(j.done * 100 / j.total) : 0;
      if (running) {
        put(box, h('div', { class: 'sx-bar-top' },
          h('strong', { text: t('Downloading {name}', { name: j.name }) }),
          h('span', { class: 'sx-note', text: `${size(j.done)} / ${j.total ? size(j.total) : '?'}` }),
          button(t('Cancel'), () => post('/api/payloads/job/cancel').catch(fail), 'danger')),
          h('div', { class: 'sx-meter', role: 'progressbar', 'aria-valuenow': pct, 'aria-valuemin': 0,
            'aria-valuemax': 100, 'aria-label': t('Download progress') }, h('span', { style: `width:${pct}%` })));
      }
      if (lastState === 'running' && !running) {
        BF.toast(j.message, j.state === 'done' ? '' : 'err');
        refreshPayCounts();
        if (pay.view === 'library' || pay.view === 'catalog') reopen();
      }
      lastState = j.state;
    };
    tick();
    return { box, tick };
  }
  /* Re-open the current view of the current section (after a change). */
  function reopen() {
    const b = host && host.querySelector('.sx-nav [aria-selected="true"]');
    if (b) b.click(); else render(current);
  }

  async function startDownload(url, params) {
    try {
      await post(url, params);
      startedAt = Date.now();
      BF.toast(t('Download started'));
    } catch (err) {
      if (err.status === 409 && err.body && err.body.conflict) {
        const replace = confirm(t('A payload with this name is already in the library. Replace it?'));
        if (!replace && !confirm(t('Keep both files?'))) return;
        try { await post(url, Object.assign({}, params, { mode: replace ? 'replace' : 'keep' })); startedAt = Date.now(); BF.toast(t('Download started')); }
        catch (e) { fail(e); }
      } else fail(err);
    }
  }

  async function updatePayload(up) {
    if (up.source === 'github') {
      return startDownload('/api/payloads/github/download', { repo: up.repo, tag: up.latest, asset: up.asset, mode: 'update', target: up.name });
    }
    try {
      const s = await get('/api/payloads/catalogs');
      const index = s.sources.findIndex(x => x.url === up.catalog_url);
      if (index < 0) { BF.toast(t('That catalog is no longer in your list'), 'err'); return; }
      return startDownload('/api/payloads/catalog/download', { source: index, catalogKey: s.sources[index].key || '', id: up.catalog_id, mode: 'update', target: up.name });
    } catch (e) { fail(e); }
  }

  async function payLibrary(pane, jobBoxNode) {
    const alive = viewAlive();
    const lib = await get('/api/payloads/library');
    if (!alive()) return;
    const list = lib.payloads.slice().sort((a, b) => (b.favorite - a.favorite) || a.name.localeCompare(b.name));
    const grid = h('div', { class: 'sx-cards' });
    const check = button(t('Check for updates'), async () => {
      check.disabled = true;
      try {
        const u = await get('/api/payloads/updates?refresh=1');
        draw(new Map(u.updates.map(x => [x.name, x])));
        const messages = [];
        if (u.updates.length) messages.push(t('{n} update(s) available', { n: u.updates.length }));
        if (u.failed) messages.push(t('Some sources could not be checked'));
        BF.toast(messages.join(' · ') || (u.checked ? t('Everything is up to date') : t('No update sources')));
      } catch (e) { fail(e); } finally { check.disabled = false; }
    });
    const scroll = paneParts(pane, [h('h3', { text: t('Library') }), check,
      lib.https ? null : badge(t('Downloads unavailable in this build'), 'warn'),
      h('span', { class: 'sx-note', text: t('Stored in {folder}', { folder: lib.folder }) })]);
    put(scroll, jobBoxNode, grid);
    function draw(upMap) {
      put(grid, ...(list.length ? list.map(p => {
        const m = p.meta || {};
        const from = m.source === 'github' ? `GitHub · ${m.repo} ${m.tag}` : m.source === 'catalog' ? `${m.catalog_name || t('Catalog')} · ${m.version}` : t('Added from Files');
        const up = upMap.get(p.name);
        const pic = p.icon ? img('/api/payloads/icon?' + new URLSearchParams({ name: p.name, v: p.mtime }), ext(p.name)) : tile(ext(p.name));
        return card(pic, [p.favorite ? '★ ' : '', p.name, up ? badge(t('Update: {v}', { v: up.latest }), 'warn') : null],
          [from, size(p.size)],
          [button(t('Launch'), async event => {
            const trigger = event.currentTarget;
            if (trigger.disabled) return;
            if (!confirm(t('Send {name} to the payload loader?', { name: p.name }))) return;
            trigger.disabled = true;
            try { BF.toast((await post('/api/payloads/launch', { name: p.name })).message); refreshPayCounts(); } catch (e) { fail(e); }
            finally { trigger.disabled = false; }
          }, 'primary'),
          up ? button(t('Update'), () => updatePayload(up)) : null,
          button(p.favorite ? t('Unfavorite') : t('Favorite'), async () => {
            try { await post('/api/payloads/favorite', { name: p.name, on: p.favorite ? 0 : 1 }); reopen(); } catch (e) { fail(e); }
          }),
          button(t('Delete'), async () => {
            if (!confirm(t('Delete {name} from Payloads? The file is removed from {folder}.', { name: p.name, folder: lib.folder }))) return;
            try { await post('/api/payloads/delete', { name: p.name }); refreshPayCounts(); reopen(); } catch (e) { fail(e); }
          }, 'danger')]);
      }) : [empty(t('No payloads yet. Download one from GitHub or the Catalog, or use "Add to Payloads" on a file in Files.'))]));
    }
    draw(new Map());
  }

  async function payGithub(pane, jobBoxNode) {
    const alive = viewAlive();
    const r = await get('/api/payloads/github/repos');
    if (!alive()) return;
    if (!pay.repo || !r.repos.includes(pay.repo)) pay.repo = r.repos[0] || '';
    const repo = pay.repo;
    let releaseRequest = 0;
    const input = h('input', { type: 'text', placeholder: 'owner/repo', 'aria-label': t('Add a repository') });
    const add = button(t('Add'), async () => {
      try { const res = await post('/api/payloads/github/repos/add', { repo: input.value }); pay.repo = res.repos[res.repos.length - 1]; reopen(); }
      catch (e) { fail(e); }
    });
    const remove = button(t('Remove'), async () => {
      if (!pay.repo || !confirm(t('Remove {repo} from the list?', { repo: pay.repo }))) return;
      try { await post('/api/payloads/github/repos/remove', { repo: pay.repo }); pay.repo = ''; reopen(); } catch (e) { fail(e); }
    });
    const list = h('div', { class: 'sx-rows' }, empty(t('Loading releases…')));
    const repos = chips(t('Repository'), r.repos.map(x => [x, x, undefined, repoPic(x)]), pay.repo, (k) => { pay.repo = k; reopen(); });
    const scroll = paneParts(pane, [h('h3', { text: t('GitHub releases') }), button(t('Refresh'), () => loadReleases(1)), remove]);
    put(scroll, jobBoxNode, h('div', { class: 'sx-panel' }, repos,
      h('div', { class: 'sx-form', style: 'margin-top:calc(10px * var(--ts))' }, input, add),
      note(t('Release lists are kept for an hour to stay within GitHub\'s limits.'))), list);
    /* The newest release shows its files under its name; older ones open on
     * request. Files built only for the PS4 wait behind one button, since
     * BFpilot runs on a PS5 (repositories such as zftpd ship both). */
    let shown = 8, last = null;
    const opened = new Set(), withPs4 = new Set();
    const ps4Only = (name) => /(^|[^a-z0-9])ps4([^a-z0-9]|$)/i.test(name) && !/ps5/i.test(name);
    function draw(focusTag) {
      const d = last;
      const parts = [];
      if (d.stale) parts.push(warn(t('Showing the saved list: {w}', { w: msg(d.warning) })));
      if (!d.releases.length) parts.push(empty(t('No releases.')));
      d.releases.slice(0, shown).forEach((rel, i) => {
        const head = [rel.name || rel.tag, rel.prerelease ? badge(t('pre-release'), 'warn') : null];
        const when = `${rel.tag} · ${rel.published_at ? rel.published_at.slice(0, 10) : ''}`;
        let card;
        if (i > 0 && !opened.has(rel.tag)) {
          card = row(head, [when], [rel.assets.length
            ? button(t('Show files ({n})', { n: rel.assets.length }), () => { opened.add(rel.tag); draw(rel.tag); })
            : h('span', { class: 'sx-note', text: t('No payload files') })]);
        } else {
          const ps5 = rel.assets.filter(a => !ps4Only(a.name)), ps4 = rel.assets.filter(a => ps4Only(a.name));
          const all = withPs4.has(rel.tag) || !ps5.length;
          const files = (all ? ps5.concat(ps4) : ps5).map(a =>
            button(`${a.name} (${size(a.size)})`, () => startDownload('/api/payloads/github/download',
              { repo, tag: rel.tag, asset: a.name }), 'primary',
              { title: a.checksum ? t('Checked against GitHub\'s SHA-256 after download') : t('GitHub published no checksum for this file') }));
          if (!all && ps4.length) files.push(button(t('Show PS4 files ({n})', { n: ps4.length }), () => { withPs4.add(rel.tag); draw(rel.tag); }));
          if (!rel.assets.length) files.push(h('span', { class: 'sx-note', text: t('No payload files') }));
          card = row(head, [when, rel.body ? h('div', { class: 'sx-sub clamp', text: rel.body.slice(0, 400) }) : null], files);
          card.classList.add('sx-rel');
        }
        card.dataset.tag = rel.tag;
        parts.push(card);
      });
      if (d.releases.length > shown) parts.push(button(t('Show older releases ({n})', { n: d.releases.length - shown }), () => { shown += 20; draw(); }));
      put(list, ...parts);
      // After opening files, the controller stays on that release.
      const again = focusTag && [...list.children].find(n => n.dataset && n.dataset.tag === focusTag);
      const first = again && again.querySelector('.sx-acts button');
      if (first) first.focus();
    }
    async function loadReleases(force) {
      const mine = ++releaseRequest;
      if (!pay.repo) { put(list, empty(t('Add a repository to start.'))); return; }
      put(list, empty(t('Loading releases…')));
      try {
        const answer = await get('/api/payloads/github/releases?' + new URLSearchParams({ repo, refresh: force ? 1 : 2 }));
        if (!alive() || mine !== releaseRequest) return;
        last = answer;
        draw();
      } catch (e) { if (alive() && mine === releaseRequest) put(list, warn(msg(e.message))); }
    }
    loadReleases(0);
  }

  async function payCatalog(pane, jobBoxNode) {
    const alive = viewAlive();
    const s = await get('/api/payloads/catalogs');
    if (!alive()) return;
    if (pay.source >= s.sources.length) pay.source = 0;
    const source = pay.source, catalog = s.sources[source];
    const binding = catalog && catalog.key ? {catalogKey: catalog.key} : {};
    let catalogRequest = 0;
    const url = h('input', { type: 'url', placeholder: 'https://…/payloads_v2.json', 'aria-label': t('Catalog link') });
    const addRow = h('div', { class: 'sx-form', hidden: true }, url, button(t('Add catalog'), async () => {
      try { const r = await post('/api/payloads/catalogs/add', { url: url.value }); pay.source = r.sources.length - 1; reopen(); }
      catch (e) { fail(e); }
    }));
    const remove = s.sources[pay.source] && !s.sources[pay.source].default ? button(t('Remove this catalog'), async () => {
      if (!confirm(t('Remove this catalog from the list?'))) return;
      try { await post('/api/payloads/catalogs/remove', { index: source, ...binding }); pay.source = 0; reopen(); } catch (e) { fail(e); }
    }) : null;
    const search = h('input', { type: 'text', placeholder: t('Search'), 'aria-label': t('Filter payloads'), value: pay.filter });
    const cats = h('div');
    const grid = h('div', { class: 'sx-cards' }, empty(t('Loading catalog…')));
    const info = h('div');
    const scroll = paneParts(pane, [h('h3', { text: t('Catalog') }),
      chips(t('Catalog'), s.sources.map((x, i) => [i, x.name]), pay.source, (k) => { pay.source = Number(k); pay.category = ''; reopen(); }),
      button(t('Refresh'), () => load(1)),
      button(t('Add a catalog…'), () => { addRow.hidden = !addRow.hidden; if (!addRow.hidden) url.focus(); }), remove]);
    put(scroll, jobBoxNode, addRow, h('div', { class: 'sx-form' }, search), cats, info, grid,
      note(t('The default list is ItsPLK\'s payload mirror (itsPLK/ps5-payloads-mirror). Files are checked against the listed SHA-256 when there is one.')));
    let data = null, icons = {};
    function drawCats() {
      const counts = {};
      for (const p of data.payloads) counts[p.category] = (counts[p.category] || 0) + 1;
      put(cats, chips(t('Category'), [['', t('All'), data.payloads.length], ...Object.keys(counts).sort().map(c => [c, c, counts[c]])],
        pay.category, (k) => { pay.category = k; drawCats(); draw(); }));
    }
    function draw() {
      if (!data) return;
      const q = search.value.trim().toLowerCase();
      pay.filter = search.value;
      const items = data.payloads.filter(p => (!pay.category || p.category === pay.category) &&
        (!q || (p.name + ' ' + p.description + ' ' + p.author).toLowerCase().includes(q)));
      put(info, data.stale ? warn(t('Showing the saved list: {w}', { w: msg(data.warning) })) : null,
        data.rejected ? note(t('{n} entries were skipped (missing file name, not HTTPS, or invalid checksum).', { n: data.rejected })) : null);
      put(grid, ...(items.length ? items.map(p => {
        const icon = icons[p.icon_key || p.id];
        return card(icon ? img(icon, ext(p.filename)) : tile(ext(p.filename)),
          [p.name, p.installed ? badge(p.update ? t('update available') : t('in library'), p.update ? 'warn' : 'ok') : null],
          [[p.version, p.category, p.author, p.installed && p.installed !== p.filename ? p.installed : ''].filter(Boolean).join(' · '),
            p.description ? h('div', { class: 'sx-sub clamp', text: p.description }) : null],
          [button(p.installed ? (p.update ? t('Update') : t('Download again')) : t('Download'),
            () => startDownload('/api/payloads/catalog/download', { source, ...binding, id: p.id, mode: p.installed ? 'update' : '', target: p.installed }), 'primary')]);
      }) : [empty(t('Nothing matches.'))]));
    }
    search.addEventListener('input', draw);
    async function load(force) {
      const mine = ++catalogRequest;
      data = null;
      put(cats);
      put(grid, empty(t('Loading catalog…')));
      try {
        const reply = await get('/api/payloads/catalog?' + new URLSearchParams({ source, ...binding, refresh: force ? 1 : 2 }));
        if (!alive() || mine !== catalogRequest) return;
        data = reply;
        if (pay.category && !data.payloads.some(p => p.category === pay.category)) pay.category = '';
        drawCats();
        draw();
        if (data.has_icons) {
          fetch('/api/payloads/catalog/icons?' + new URLSearchParams({source, ...binding})).then(r => r.json()).then(j => { if (!alive() || mine !== catalogRequest) return; icons = j.icons || {}; draw(); }).catch(() => {});
        }
      } catch (e) { if (alive() && mine === catalogRequest) put(grid, warn(msg(e.message))); }
    }
    load(0);
  }

  async function payRunning(pane) {
    const alive = viewAlive();
    const list = h('div', { class: 'sx-rows' });
    const kinds = { bfpilot: t('BFpilot'), helper: t('BFpilot helper'), loader: t('Loader / service'), started: t('Started by BFpilot'), payload: t('Other payload'), system: t('System') };
    const toggle = h('input', { type: 'checkbox', id: 'sx-system', checked: pay.showSystem, onchange: (e) => { pay.showSystem = e.target.checked; load(); } });
    const scroll = paneParts(pane, [h('h3', { text: t('Running') }), button(t('Refresh'), () => load()),
      h('label', { for: 'sx-system' }, toggle, t('Show system processes'))]);
    put(scroll, note(t('Every payload is named payload.elf by the loader; BFpilot labels the ones it started.')), list);
    let processRequest = 0;
    async function load() {
      const mine = ++processRequest;
      let d;
      try { d = await get('/api/system/processes' + (pay.showSystem ? '?system=1' : '')); } catch (e) { if (alive() && mine === processRequest) put(list, warn(msg(e.message))); return; }
      if (!alive() || mine !== processRequest) return;
      const focused = document.activeElement && document.activeElement.dataset && document.activeElement.dataset.pid;
      put(list, ...d.processes.map(p => row([p.label || p.name, badge(kinds[p.kind] || p.kind, p.kind === 'started' ? 'ok' : '')],
        [`PID ${p.pid}` + (p.rss ? ` · ${size(p.rss)}` : '')],
        [p.stoppable ? button(t('Stop'), () => stop(p), 'danger', { dataset: { pid: String(p.pid) } }) : null])));
      if (focused) { const b = list.querySelector(`[data-pid="${focused}"]`); if (b) b.focus(); }
      if (payFrame) payFrame.count('running', d.processes.filter(x => x.kind === 'started' || x.kind === 'payload').length);
    }
    async function stop(p) {
      const name = p.label || p.name;
      if (!confirm(t('Stop {name} (PID {pid})?', { name, pid: p.pid }))) return;
      try {
        BF.toast((await post('/api/system/processes/stop', { pid: p.pid, identity: p.identity })).message);
      } catch (e) {
        if (e.status === 409 && confirm(t('BFpilot did not start this payload. Stopping it can affect whatever it was doing. Stop it anyway?'))) {
          try { BF.toast((await post('/api/system/processes/stop', { pid: p.pid, identity: p.identity, foreign: 1 })).message); } catch (e2) { fail(e2); }
        } else if (e.status !== 409) fail(e);
      }
      load();
    }
    await load();
    if (alive()) every(3000, load);
  }

  let savingAutoload;
  async function payAutoload(pane) {
    const alive = viewAlive();
    if (savingAutoload) await savingAutoload.catch(() => {});
    const [a, lib] = await Promise.all([get('/api/payloads/autoload'), get('/api/payloads/library')]);
    if (!alive()) return;
    const cfg = JSON.parse(JSON.stringify(a.config));
    const status = h('div');
    const rows = h('div', { class: 'sx-rows' });
    const enabled = h('input', { type: 'checkbox', id: 'sx-al-on', checked: cfg.enabled, onchange: (e) => { cfg.enabled = e.target.checked; } });
    const wait = h('input', { type: 'number', id: 'sx-al-wait', min: a.limits.wait_min_ms / 1000, max: a.limits.wait_max_ms / 1000, step: 1, value: cfg.wait_ms / 1000 });
    const pick = h('select', { 'aria-label': t('Payload to add') }, lib.payloads.filter(p => !/^bfpilot/i.test(p.name)).map(p => h('option', { value: p.name }, p.name)));
    function draw() {
      put(rows, ...(cfg.entries.length ? cfg.entries.map((e, i) => row([`${i + 1}. ${e.name}`, e.exists === false ? badge(t('missing'), 'bad') : null],
        [h('div', { class: 'sx-form', style: 'margin-top:calc(6px * var(--ts))' },
          h('label', {}, t('Wait before (s)'), h('input', { type: 'number', min: 0, max: a.limits.delay_ms / 1000, step: 0.5,
            value: e.delay_ms / 1000, 'aria-label': t('Delay for {name}', { name: e.name }),
            onchange: (ev) => { e.delay_ms = Math.round(Number(ev.target.value || 0) * 1000); } })),
          h('label', {}, h('input', { type: 'checkbox', checked: e.enabled !== false, 'aria-label': t('Run {name}', { name: e.name }), onchange: (ev) => { e.enabled = ev.target.checked; } }), t('On')))],
        [button('↑', () => { if (i) { cfg.entries.splice(i - 1, 0, cfg.entries.splice(i, 1)[0]); draw(); } }, null, { 'aria-label': t('Move up') }),
          button('↓', () => { if (i < cfg.entries.length - 1) { cfg.entries.splice(i + 1, 0, cfg.entries.splice(i, 1)[0]); draw(); } }, null, { 'aria-label': t('Move down') }),
          button(t('Remove'), () => { cfg.entries.splice(i, 1); draw(); })])) : [empty(t('The list is empty.'))]));
    }
    draw();
    const config = () => ({ enabled: cfg.enabled, wait_ms: Math.round(Number(wait.value) * 1000),
      entries: cfg.entries.map(e => ({ name: e.name, delay_ms: e.delay_ms, enabled: e.enabled !== false })) });
    let saved = JSON.stringify(config());
    const run = button(t('Run now'), async () => {
      if (savingAutoload || JSON.stringify(config()) !== saved) return BF.toast(t('Save the list first'), 'err');
      run.disabled = true;
      try { BF.toast((await post('/api/payloads/autoload/run')).message); }
      catch (e) { fail(e); }
      finally { run.disabled = false; }
    });
    const save = button(t('Save'), async () => {
      if (savingAutoload) return;
      const snapshot = config();
      run.disabled = save.disabled = true;
      try {
        savingAutoload = post('/api/payloads/autoload/save', null, snapshot);
        await savingAutoload;
        saved = JSON.stringify(snapshot);
        BF.toast(t('Saved'));
        refreshPayCounts();
      } catch (e) { fail(e); }
      finally { savingAutoload = null; run.disabled = save.disabled = false; }
    }, 'primary');
    const scroll = paneParts(pane, [h('h3', { text: t('Autoload') }), save, run]);
    put(scroll, h('div', { class: 'sx-panel' },
      h('label', { for: 'sx-al-on' }, enabled, t('Run this list when BFpilot starts')),
      h('div', { class: 'sx-form', style: 'margin:calc(10px * var(--ts)) 0' }, h('label', { for: 'sx-al-wait' }, t('Wait before starting'), wait, t('seconds'))),
      note(t('During the wait you can cancel here. The list runs once until the PS5 restarts, so reopening BFpilot does not start the payloads again. If you use another autoloader, do not add the same payloads there too.')),
      a.config_error ? warn(msg(a.config_error)) : null),
    status, rows,
    h('div', { class: 'sx-form' }, pick, button(t('Add to the list'), () => {
      if (!pick.value) return;
      if (cfg.entries.some(e => e.name === pick.value)) { BF.toast(t('Already on the list'), 'err'); return; }
      if (cfg.entries.length >= a.limits.entries) { BF.toast(t('At most {n} payloads', { n: a.limits.entries }), 'err'); return; }
      cfg.entries.push({ name: pick.value, delay_ms: cfg.entries.length ? 1000 : 0, enabled: true, exists: true }); draw();
    })), note(t('Changes apply after Save.')));
    async function tick() {
      let s;
      try { s = await get('/api/payloads/autoload'); } catch (e) { return; }
      const r = s.run;
      // Only a run has something to say; on or off is the checkbox's job.
      const title = { countdown: t('Autoload starts in {s} s', { s: Math.ceil(r.countdown_ms / 1000) }), running: t('Autoload is running'),
        done: r.message ? t('Autoload finished with problems') : t('Autoload finished'), cancelled: t('Autoload was cancelled'),
        skipped: t('Autoload already ran'), failed: t('Autoload could not run') }[r.state];
      if (!title) { put(status); return; }
      const word = { queued: t('waiting'), waiting: t('waiting'), running: t('sending'), sent: t('sent to loader'), off: t('turned off'),
        missing: t('file not found'), failed: t('could not send'), cancelled: t('cancelled') };
      put(status, h('div', { class: 'sx-panel', id: 'sx-al-status' },
        h('div', { class: 'sx-bar-top' }, h('strong', { text: title }), r.message ? h('span', { class: 'sx-note', text: msg(r.message) }) : null,
          (r.state === 'countdown' || r.state === 'running') ? button(t('Cancel'), () => post('/api/payloads/autoload/cancel').catch(fail), 'danger') : null),
        r.items.length ? note(r.items.map(i => `${i.name}: ${word[i.status] || i.status}${i.status === 'failed' && i.message ? ' (' + msg(i.message) + ')' : ''}`).join(' · ')) : null));
    }
    tick();
    every(1000, tick);
  }

  /* ================================================================ Packages */
  const pk = { view: 'all' };
  async function renderPackages(root) {
    const f = frame(t('Packages'), [['all', t('All packages')], ['update', t('Updates')], ['not_installed', t('Not installed')],
      ['same', t('Already installed')], ['folders', t('Scan folders')]], pk.view, (k) => { pk.view = k; f.select(k); open(); }, 'packages');
    put(root, f.page);
    let data = null;
    const stateText = { not_installed: [t('Not installed'), ''], older: [t('Update for installed game'), 'warn'],
      same: [t('Same version installed'), 'ok'], newer: [t('Installed version is newer'), 'bad'], unknown: [t('Unknown'), ''] };
    const match = (p, v) => v === 'all' || (v === 'update' ? p.state === 'older' : v === 'same' ? (p.state === 'same' || p.state === 'newer') : p.state === v);
    function counts() {
      if (!data) return;
      for (const v of ['all', 'update', 'not_installed', 'same']) f.count(v, data.packages.filter(p => match(p, v)).length);
    }
    function open() {
      if (pk.view === 'folders') return openFolders();
      const grid = h('div', { class: 'sx-cards' });
      const info = h('span', { class: 'sx-note' });
      const scan = button(t('Scan again'), async () => {
        if (!data || !data.scanning) return load(1);
        scan.disabled = true;
        try { await post('/api/packages/cancel'); }
        catch (e) { scan.disabled = false; fail(e); }
      });
      const network = button(t('Scan network'), scanNetwork);
      const scroll = paneParts(f.pane, [h('h3', { text: f.nav.querySelector('[aria-selected="true"] span').textContent }),
        scan, network, info]);
      put(scroll, grid);
      let drawn = '';
      draw();
      function draw(failed) {
        if (failed) {
          drawn = '';
          scan.disabled = network.disabled = false;
          scan.textContent = t('Scan again');
          info.textContent = '';
          put(grid, warn(t('Invalid response')));
          return;
        }
        if (!data) { put(grid, empty(t('Looking for packages…'))); return; }
        network.disabled = data.scanning;
        if (!data.scanning) scan.disabled = false;
        scan.textContent = data.scanning ? (scan.disabled ? t('Cancelling') : t('Cancel')) : t('Scan again');
        info.textContent = data.scanning ? (data.network ? t('Scanning network…') : t('Scanning…'))
          : [data.scanned_at && t('Scanned {when}', { when: when(data.scanned_at) }), msg(data.note)].filter(Boolean).join(' · ');
        const items = data.packages.filter(p => match(p, pk.view)).sort((a, b) => a.title.localeCompare(b.title) || a.path.localeCompare(b.path));
        // Rebuilding the same cards would take the focus away during a scan.
        const content = JSON.stringify(items.length ? items : data.scanning);
        if (content === drawn) return;
        drawn = content;
        put(grid, ...(items.length ? items.map(p => {
          const [label, kind] = stateText[p.state] || stateText.unknown;
          return card(p.has_icon ? img('/api/fs/pkg/icon?path=' + encodeURIComponent(p.path), 'PKG') : tile('PKG'),
            [p.title || p.path.split('/').pop()],
            [h('div', {}, badge(label, kind)),
              [p.title_id, p.version && t('version {v}', { v: p.version }),
                p.installed_version && p.state !== 'not_installed' && t('installed {v}', { v: p.installed_version }), size(p.size)].filter(Boolean).join(' · '),
              p.place ? p.place + ': /' + p.path.split('/').slice(3).join('/') : p.path],
            [button(t('Install'), () => {
              if ((p.state === 'same' || p.state === 'newer') &&
                !confirm(t('{what}. Install this package anyway?', { what: label }))) return;
              BF.installPaths([p.path]);
            }, 'warn'),
            button(t('Show in Files'), () => BF.openInFiles(p.path))]);
        }) : [empty(data.scanning ? t('Scanning…') : t('No packages here. Packages on USB or M.2 drives, in /data/pkg, in your scan folders and those found by Index All in Files are listed. Scan network looks in the connections saved in Files.'))]));
      }
      drawPackages = draw;
    }
    let scanRequest = 0, drawPackages = () => {};
    async function openFolders() {
      const folderInput = h('input', { type: 'text', placeholder: '/data/my-packages', 'aria-label': t('Folder to scan') });
      const list = h('div', { class: 'sx-rows' });
      const scroll = paneParts(f.pane, [h('h3', { text: t('Scan folders') })]);
      put(scroll, h('div', { class: 'sx-form' }, folderInput, button(t('Add folder'), async () => {
        try { await post('/api/packages/folders/add', { path: folderInput.value }); folderInput.value = ''; drawFolders(); load(1); } catch (e) { fail(e); }
      }, 'primary')), list,
      note(t('Always scanned: the top of each USB and M.2 drive and its pkg folder, /data/pkg, and packages found by Index All in Files. Scan network looks at the top of each saved connection and in its pkg folder.')));
      folderInput.addEventListener('keydown', e => {
        if (e.isComposing) return;
        const next = folderInput.nextElementSibling;
        if (e.key === 'Enter' || (e.key === 'ArrowRight' && folderInput.selectionStart === folderInput.value.length)) {
          e.preventDefault();
          e.stopPropagation();
          if (e.key === 'Enter') next.click(); else next.focus();
        }
      });
      async function drawFolders() {
        try {
          const d = await get('/api/packages/folders');
          put(list, ...(d.folders.length ? d.folders.map(x => row(x, [], [button(t('Remove'), async () => {
            try { await post('/api/packages/folders/remove', { path: x }); drawFolders(); load(1); } catch (e) { fail(e); }
          }, null, { 'aria-label': t('Remove {f}', { f: x }) })])) : [empty(t('No extra folders.'))]));
        } catch (e) { fail(e); }
      }
      drawFolders();
    }
    async function scanNetwork() {
      try { await post('/api/packages/scan-network'); load(0); } catch (e) { fail(e); }
    }
    async function load(force) {
      const mine = ++scanRequest;
      const alive = viewAlive();
      try {
        const fresh = await get('/api/packages/list' + (force ? '?refresh=1' : ''));
        if (!alive() || mine !== scanRequest) return;
        data = fresh;
        counts();
        drawPackages();
        if (data.scanning) later(800, () => { if (mine === scanRequest) load(0); });
      } catch (e) {
        if (!alive() || mine !== scanRequest) return;
        data = null;
        counts();
        drawPackages(true);
        BF.toast(e.message, 'err');
      }
    }
    open();
    load(0);
  }

  /* ================================================================ Storage */
  const st = { view: 'overview', kind: 'all', search: '', bigType: 'all', root: '/' };
  const kindName = () => ({ app: t('Game / app'), patch: t('Update'), addcont: t('Add-on') });
  async function renderStorage(root) {
    const f = frame(t('Storage'), [['overview', t('Overview')], ['titles', t('Games and apps')],
      ['files', t('Biggest files')], ['folders', t('Biggest folders')]], st.view, (k) => { st.view = k; f.select(k); open(); }, 'storage');
    put(root, f.page);
    let titles = null, places = null, titlesPartial = false;
    const titlesReady = get('/api/storage/titles').then(d => { titles = d.titles; titlesPartial = !!d.truncated; f.count('titles', titles.length); return titles; })
      .catch(e => { titles = []; throw e; });
    titlesReady.catch(() => {});
    const placesReady = get('/api/fs/places').then(p => { places = p.places || []; return places; });
    function open() {
      stopTimers();
      ({ overview: overview, titles: openTitles, files: () => openBig('files'), folders: () => openBig('folders') })[st.view]();
    }

    function drives(list) {
      const seen = new Set();
      return list.filter(x => x.statvfs && x.totalBytes > 0 && !['root', 'mounts', 'network'].includes(x.kind)).filter(x => {
        // /user and /data are one drive, though the console gives them different device numbers.
        const key = (['user', 'internal'].includes(x.kind) ? 'console' : x.dev) + ':' + x.totalBytes;
        if (seen.has(key)) return false;
        seen.add(key);
        return true;
      });
    }
    function driveCard(x) {
      const total = Number(x.usableTotalBytes || x.totalBytes);
      const free = Number(x.availableBytes === undefined ? x.freeBytes : x.availableBytes);
      const pct = total ? Math.min(100, Math.round((total - free) * 100 / total)) : 0;
      const label = ['user', 'internal'].includes(x.kind) ? t('Console storage') : BF.placeLabel(x);
      return h('div', { class: 'sx-panel' }, h('div', { class: 'sx-name', text: label }),
        h('div', { class: 'sx-big', text: t('{free} free', { free: size(free) }) }),
        h('div', { class: 'sx-sub', text: t('of {total} · {p}% used', { total: size(total), p: pct }) }),
        h('div', { class: 'sx-meter', role: 'meter', 'aria-valuenow': pct, 'aria-valuemin': 0, 'aria-valuemax': 100, 'aria-label': t('{p}% used', { p: pct }) }, h('span', { style: `width:${pct}%` })));
    }

    async function findNtfs(list) {
      put(list, empty(t('Looking…')));
      try {
        const d = await BF.discoverNtfs();
        if (!d.drives.length) {
          put(list, empty(d.failed ? t('A drive could not be read. Unplug it, plug it in again and retry.') : t('No NTFS drive found. Drives locked with BitLocker cannot be opened.')));
          return;
        }
        put(list, ...d.drives.map((x, i) => {
          const name = t('NTFS drive {n}', { n: i + 1 });
          const detail = size(x.size) + ' · ' + x.path.split('/').pop() + (x.partition ? ' / ' + x.partition : '');
          async function openDrive(write) {
            if (write && !confirm(t('Enable writing on {drive} for this session only?\n\nBack up your files first. Close WFM and all other tools using this drive. Finish all transfers.\n\nBefore unplugging, use “Close NTFS volume” and safely eject the drive.', { drive: name + ' (' + detail + ')' }))) return;
            try { await BF.openNtfs(x.path, x.partition, write, x.generation); } catch (e) { fail(e); }
          }
          return row(name, [detail], [
            button(t('Open'), () => openDrive(false), 'primary'),
            button(t('Enable writing'), () => openDrive(true), 'sx-ntfs-write')
          ]);
        }));
      } catch (e) { put(list, warn(msg(e.message))); }
    }
    function titleWarning() {
      return titlesPartial ? warn(t('Only part of the list is shown.')) : null;
    }
    function indexWarning(d) {
      const messages = [];
      if (d.partial || d.indexTruncated) messages.push(t('Some files are missing from these results.'));
      if (d.indexedRoot && !['system', 'all', '/'].includes(d.indexedRoot))
        messages.push(t('Only {root} was indexed.', { root: d.indexedRoot }));
      if (d.stale) messages.push(t('Files changed since; run Index All in Files for fresh numbers.'));
      return messages.length ? warn(messages.join(' ')) : null;
    }
    async function overview() {
      const driveGrid = h('div', { class: 'sx-grid' }, empty(t('Loading…')));
      const summary = h('div', { class: 'sx-panel' }, h('h3', { text: t('Installed') }), empty(t('Loading…')));
      const top = h('div', { class: 'sx-panel' }, h('h3', { text: t('Biggest files') }), empty(t('Loading…')));
      const scroll = paneParts(f.pane, [h('h3', { text: t('Overview') })]);
      const ntfs = h('div', { class: 'sx-panel', style: 'margin-top:calc(12px * var(--ts))' }), found = h('div', { class: 'sx-rows' });
      put(ntfs, h('div', { class: 'sx-bar-top' }, h('h3', { text: t('Windows (NTFS) USB drives') }), button(t('Look for NTFS drives'), () => findNtfs(found))),
        found, note(t('Open is read-only. Writing is optional on supported drives.')));
      put(scroll, driveGrid, h('div', { class: 'sx-grid', style: 'margin-top:calc(12px * var(--ts))' }, summary, top), ntfs);
      findNtfs(found);
      placesReady.then(list => put(driveGrid, ...drives(list).map(driveCard))).catch(e => put(driveGrid, warn(msg(e.message))));
      titlesReady.then(() => {
        const list = titles;
        const by = { app: 0, patch: 0, addcont: 0 };
        for (const x of list) by[x.kind] = (by[x.kind] || 0) + 1;
        put(summary, h('h3', { text: t('Installed') }), titleWarning(), h('dl', { class: 'sx-kv' },
          h('dt', { text: t('Games and apps') }), h('dd', { text: String(by.app) }),
          h('dt', { text: t('Updates') }), h('dd', { text: String(by.patch) }),
          h('dt', { text: t('Add-ons') }), h('dd', { text: String(by.addcont) })),
          h('div', { class: 'sx-form', style: 'margin-top:calc(12px * var(--ts))' }, button(t('Show games and apps'), () => f.nav.querySelector('[data-view="titles"]').click())));
      }).catch(e => put(summary, warn(msg(e.message))));
      try {
        const d = await get('/api/storage/largest?' + new URLSearchParams({ root: '/', kind: 'files', type: 'all', limit: 6 }));
        await titlesReady.catch(() => {});
        put(top, h('h3', { text: t('Biggest files') }), indexWarning(d), bigRows(d.results, 'files'),
          h('div', { class: 'sx-form', style: 'margin-top:calc(10px * var(--ts))' }, button(t('See more'), () => f.nav.querySelector('[data-view="files"]').click())));
      } catch (e) { put(top, h('h3', { text: t('Biggest files') }), indexProblem(e)); }
    }
    function indexProblem(e) {
      return /empty/.test(e.message) ? warn(t('The search index is empty. Use Index All in Files first.')) : warn(msg(e.message));
    }
    function bigRows(results, kind) {
      if (!results.length) return empty(t('Nothing found.'));
      const max = Math.max(...results.map(r => Number(r.size) || 0), 1);
      // Games are all called app.pkg, so show whose file it is.
      const owner = (path) => ((titles || []).filter(x => x.name && x.folder && (path + '/').startsWith(x.folder + '/'))
        .sort((a, b) => b.folder.length - a.folder.length)[0] || {}).name;
      const label = (path) => [owner(path), path.split('/').pop() || path].filter(Boolean).join(' · ');
      return h('div', { class: 'sx-rows' }, results.map(r => row([label(r.path)],
        [r.path, h('div', { class: 'sx-meter', 'aria-hidden': 'true' }, h('span', { style: `width:${Math.max(1, Math.round(Number(r.size) * 100 / max))}%` }))],
        [h('span', { class: 'sx-size', text: size(r.size) }), button(t('Show in Files'), () => BF.openInFiles(kind === 'folders' ? r.path + '/' : r.path))])));
    }

    async function openBig(kind) {
      const list = h('div', {}, empty(t('Loading…')));
      const info = h('span', { class: 'sx-note' });
      const types = [['all', t('All types')], ['pkg', 'PKG'], ['image', t('Disk images')], ['video', t('Videos')], ['archive', t('Archives')], ['save', t('Saves')]];
      const typeChips = h('div');
      const rootChips = h('div');
      const scroll = paneParts(f.pane, [h('h3', { text: kind === 'files' ? t('Biggest files') : t('Biggest folders') }), info]);
      put(scroll, rootChips, typeChips, list);
      const drawTypes = () => put(typeChips, chips(t('Type'), types, st.bigType, (k) => { st.bigType = k; drawTypes(); load(); }));
      drawTypes();
      placesReady.then(all => {
        const roots = [['/', t('Everywhere')], ...all.filter(x => x.mounted !== false && !['root', 'mounts', 'network'].includes(x.kind))
          .map(x => [x.path, ['user', 'internal'].includes(x.kind) ? `${t('Console storage')} (${x.path})` : BF.placeLabel(x)])];
        if (!roots.some(([v]) => v === st.root)) st.root = '/';
        const drawRoots = () => put(rootChips, chips(t('Drive'), roots, st.root, (k) => { st.root = k; drawRoots(); load(); }));
        drawRoots();
        load();
      }).catch(() => { st.root = '/'; load(); });
      let asked = 0;
      async function load() {
        const mine = ++asked; // an older answer never replaces a newer choice
        put(list, empty(t('Loading…')));
        try {
          const d = await get('/api/storage/largest?' + new URLSearchParams({ root: st.root, kind, type: st.bigType, limit: 50 }));
          await titlesReady.catch(() => {});
          if (mine !== asked) return;
          info.textContent = t('From the search index of {when}.', { when: when(d.builtAt) });
          put(list, indexWarning(d), bigRows(d.results, kind));
        } catch (e) { if (mine === asked) { info.textContent = ''; put(list, indexProblem(e)); } }
      }
    }

    async function openTitles() {
      const grid = h('div', { class: 'sx-cards' }, empty(t('Loading…')));
      const search = h('input', { type: 'text', placeholder: t('Search by name or ID'), 'aria-label': t('Search titles'), value: st.search });
      const kindChips = h('div');
      const scroll = paneParts(f.pane, [h('h3', { text: t('Games and apps') }), search]);
      put(scroll, kindChips, note(t('Uninstalling asks the console to remove the title, the same way the home screen does. Saved data is kept.')), grid);
      let list = [];
      try { await titlesReady; list = titles; } catch (e) { put(grid, warn(msg(e.message))); return; }
      const order = { app: 0, patch: 1, addcont: 2 };
      function drawKinds() {
        const by = { app: 0, patch: 0, addcont: 0 };
        for (const x of list) by[x.kind]++;
        put(kindChips, titleWarning(), chips(t('Show'), [['all', t('All'), list.length], ['app', t('Games and apps'), by.app],
          ['patch', t('Updates'), by.patch], ['addcont', t('Add-ons'), by.addcont]], st.kind, (k) => { st.kind = k; drawKinds(); draw(); }));
      }
      function draw() {
        const q = search.value.trim().toLowerCase();
        st.search = search.value;
        const names = kindName();
        const items = list.filter(x => (st.kind === 'all' || x.kind === st.kind) &&
          (!q || (x.name + ' ' + x.id + ' ' + (x.label || '')).toLowerCase().includes(q)))
          .sort((a, b) => a.name.localeCompare(b.name) || order[a.kind] - order[b.kind]);
        put(grid, ...(items.length ? items.map(x => card(
          x.icon ? img('/api/storage/icon?id=' + encodeURIComponent(x.id), x.id.slice(0, 4)) : tile(x.id.slice(0, 4)),
          [x.name],
          [h('div', {}, badge(names[x.kind], x.kind === 'app' ? '' : 'warn')),
            [x.id, x.label, x.version && t('version {v}', { v: x.version }), x.base === '/user' ? t('internal') : x.base].filter(Boolean).join(' · ')],
          [button(t('Uninstall'), () => uninstall(x, names[x.kind]), 'danger'),
            button(t('Show in Files'), () => BF.openInFiles(x.folder + '/'))])) : [empty(t('Nothing matches.'))]));
      }
      search.addEventListener('input', draw);
      drawKinds();
      draw();
      async function uninstall(x, kindLabel) {
        const what = `${x.name} (${x.id}${x.label ? ' ' + x.label : ''}, ${kindLabel})`;
        if (!confirm(t('Uninstall {what}?', { what }))) return;
        if (!confirm(t('This removes {what} from the console. Saved data is kept. Uninstall now?', { what }))) return;
        try {
          const r = await post('/api/storage/uninstall', { kind: x.kind, id: x.id, label: x.label || '' });
          BF.toast(r.message);
          for (let i = 0; i < 120; i++) {
            await new Promise(res => setTimeout(res, 1000));
            const e = await get('/api/storage/exists?' + new URLSearchParams({ kind: x.kind, id: x.id, label: x.label || '' }));
            if (!e.exists) {
              BF.toast(t('Removed {name}', { name: x.name }));
              const index = titles.indexOf(x);
              if (index >= 0) titles.splice(index, 1);
              list = titles;
              f.count('titles', list.length);
              drawKinds();
              draw();
              return;
            }
          }
          BF.toast(t('The console is still removing it.'));
        } catch (e) { fail(e); }
      }
    }
    open();
  }

  /* ================================================================ Settings */
  /* One setting: its name and what it does on the left, its control on the right. */
  function option(name, about, control, id) {
    return h('div', { class: 'sx-opt' + (id ? ' sw' : control && control.nodeType === 1 ? ' choice' : '') }, h('div', { class: 'sx-main' },
      h(id ? 'label' : 'div', { class: 'sx-name', for: id || null }, name), about), h('div', { class: 'sx-acts' }, control));
  }
  /* Facts in even columns: [[name, value]]. */
  function facts(node, items) {
    put(node, items.map(([k, v]) => h('div', {}, h('dt', { text: k }), h('dd', { text: v || '—' }))));
  }
  /* A switch that saves at once and goes back when that fails or save answers false. */
  function toggle(id, on, save) {
    const box = h('input', { type: 'checkbox', class: 'sx-switch', id, checked: on });
    box.addEventListener('change', async () => {
      const on = box.checked;
      box.disabled = true;
      const request = Promise.resolve().then(() => save(on));
      pendingSettings.add(request);
      try { if (await request === false) box.checked = !on; } catch (e) { box.checked = !on; fail(e); }
      finally { pendingSettings.delete(request); }
      box.disabled = false;
      if (document.activeElement === document.body) box.focus({ preventScroll: true });
    });
    return box;
  }

  const pendingSettings = new Set();
  let pendingCopyMode = null;
  async function renderSettings(root) {
    const f = frame(t('Settings'), null);
    const alive = viewAlive();
    put(root, f.page);
    const scroll = paneParts(f.pane, null);
    // A quick return to Settings must read the result of the previous save.
    if (pendingCopyMode) await pendingCopyMode.catch(() => {});
    await Promise.all([...pendingSettings].map(p => p.catch(() => {})));
    if (!alive()) return;
    const [prefs, first, about] = await Promise.all(['prefs', 'system', 'console'].map(x => get('/api/settings/' + x).catch(() => null)));
    if (!alive()) return;
    // Another device may have changed them since this page was opened.
    if (prefs) for (const name of ['packages', 'payloads', 'storage', 'fan']) if (prefs[name] === window.BFOff.includes(name)) BF.setFeature(name, prefs[name]);
    if (prefs) BF.setCopyMode(prefs.copy_mode);

    /* Buttons of which one is picked. They are drawn again after a pick, with the picked one in focus. */
    function choice(label, items, current, onpick) {
      const box = h('div');
      function draw(focus) {
        put(box, chips(label, items, current(), async (key) => {
          const asked = onpick(key);
          draw(true);
          try { await asked; } catch (e) { fail(e); draw(); }
        }));
        if (!focus) return;
        const picked = box.querySelector('[aria-pressed="true"]');
        picked.focus({ preventScroll: true });
        picked.scrollIntoView({ block: 'nearest' });
      }
      draw();
      return box;
    }
    const sizes = choice(t('Text size'), [['normal', t('Normal')], ['large', t('Large')], ['xlarge', t('Extra large')]], () => window.BFText.get(), (size) => {
      window.BFText.set(size);
      return document.documentElement.classList.contains('ps5') && post('/api/settings/prefs', { text_size: size });
    });
    const copying = chips(t('Copy and move'), [['paste', t('Clipboard')], ['folder', t('Destination')], ['both', t('Both')]], window.BFCopy, async (mode) => {
      if (pendingCopyMode || mode === window.BFCopy) return;
      const buttons = copying.querySelectorAll('button');
      for (const b of buttons) b.disabled = b.dataset.key !== mode;
      try {
        pendingCopyMode = post('/api/settings/prefs', { copy_mode: mode });
        await pendingCopyMode;
        // Destination clears the clipboard. Do that only after the save succeeds.
        BF.setCopyMode(mode);
        for (const b of buttons) b.setAttribute('aria-pressed', String(b.dataset.key === mode));
      } catch (e) { fail(e); }
      finally {
        pendingCopyMode = null;
        for (const b of buttons) b.disabled = false;
      }
    });
    /* Features: off means nothing of it runs and its tab is gone. */
    const feature = (name, title, ask) => option(title, note(t('Inspired by {name}', { name: CREATORS[name][0] })), toggle('sx-on-' + name, prefs[name], async (on) => {
      const question = on || !ask ? '' : await ask();
      if (question && !confirm(question + '\n' + t('Turn it off?'))) return false;
      BF.toast((await post('/api/settings/feature', { name, enabled: on ? 1 : 0 })).message);
      prefs[name] = on;
      BF.setFeature(name, on);
      if (name === 'payloads') payloadSwitches();
      if (name === 'fan') await tick();
      drawInfo();
    }), 'sx-on-' + name);
    const features = prefs && h('div', { class: 'sx-panel' }, h('h3', {}, t('Features'),
      h('span', { class: 'sx-note' }, t('Turn on what you need. Files still opens .pkg and .elf files.'))), h('div', { class: 'sx-two' },
      feature('packages', t('Packages')),
      feature('payloads', t('Payloads'), async () => {
        const a = await get('/api/payloads/autoload');
        return a.config.enabled && a.config.entries.length ? t('Autoload will not run while Payloads is off.') : '';
      }),
      feature('storage', t('Storage')),
      feature('fan', t('Temperature and fan'), async () =>
        fan && fan.enabled ? t('BFpilot\'s fan control stops and {max} °C, this console\'s own value, comes back.', { max: fan.stock }) : '')));
    const payloadSwitches = () => { const box = document.getElementById('sx-gh-dns'); if (box) box.disabled = !prefs.payloads; };
    const pref = (name) => async (on) => { await post('/api/settings/prefs', { [name]: on ? 1 : 0 }); BF.toast(t('Saved')); };
    const dns = first && first.github_dns, dnsLast = h('p', { class: 'sx-note', id: 'sx-gh-dns-last' });
    const cacheSize = h('span'), cache = h('div', { class: 'sx-cache' }, h('dt', { text: t('Saved download lists') }), h('dd', {}, cacheSize,
      button(t('Clear'), async () => {
        try { await post('/api/settings/cache/clear'); BF.toast(t('Cleared. The lists download again when you open them.')); } catch (e) { fail(e); }
        drawInfo();
      }, null, { 'aria-label': t('Clear saved download lists') })));
    const language = chips(t('Language'), BF.languages, BF.getLanguage(), async (key) => {
      try {
        await BF.setLanguage(key, true);
        if (!alive() || key !== BF.getLanguage()) return;
        await render('settings');
        if (current !== 'settings') return;
        const selected = root.querySelector('#sx-language [aria-pressed="true"]');
        if (selected) selected.focus();
      } catch (e) { fail(e); }
    });
    language.id = 'sx-language';
    let resume = false;
    try { resume = localStorage.getItem('bfpilot:resume:v1') === '1'; } catch (e) {}
    const general = h('div', { class: 'sx-panel' }, h('h3', { text: t('General') }),
      option(t('Text size'), note(t('Your TV, PC and phone each keep their own size.')), sizes),
      option(t('Language'), note(t('For this browser.')), language),
      prefs && option(t('Copy and move'), note(t('The buttons beside the list in Files.')), copying),
      option(t('Resume transfers'), note(t('Repeat a local transfer to continue a file of 64 MiB or more.')),
        toggle('sx-resume', resume, on => { localStorage.setItem('bfpilot:resume:v1', on ? '1' : '0'); }), 'sx-resume'),
      prefs && option(t('Open in fullscreen'), note(t('For the BFpilot icon on the home screen. The button next to Exit switches at any time.')),
        toggle('sx-full', prefs.fullscreen, pref('fullscreen')), 'sx-full'),
      prefs && option(t('Tell me when a long job finishes'), note(t('A PS5 notification when a job took 15 seconds or more, and after autoload.')),
        toggle('sx-notify', prefs.notify_jobs, pref('notify_jobs')), 'sx-notify'),
      dns && option(t('GitHub-only DNS'), [note(t('Only when the console\'s own DNS cannot find GitHub. Asks {servers}.', { servers: dns.servers.join(' / ') })), dnsLast],
        toggle('sx-gh-dns', dns.enabled, async (on) => { BF.toast((await post('/api/settings/github-dns', { enabled: on ? 1 : 0 })).message); }), 'sx-gh-dns'));

    const temps = h('dl', { class: 'sx-facts four' }), fanState = h('span'), fanOff = h('span'), fanBox = h('div', { class: 'sx-panel' }, h('h3', {}, t('Temperature and fan'), fanOff, thanks('fan', 'span')), temps);
    const info = h('dl', { class: 'sx-facts' });
    let input = null, atStart = null, fan = null, fanLook = '';
    function drawFan() {
      const max = fan.stock || 91;
      input = h('input', { type: 'text', inputmode: 'numeric', maxlength: 2, id: 'sx-fan-target', value: fan.saved_target || Math.max(fan.min, max - 10), 'aria-label': t('Target in °C') });
      const step = (by) => { input.value = Math.min(max, Math.max(fan.min, (parseInt(input.value, 10) || max) + by)); };
      const send = async (path, args) => { try { BF.toast((await post(path, args)).message); } catch (e) { fail(e); } await tick(); };
      atStart = toggle('sx-fan-start', fan.apply_at_start, async (on) => {
        if (fan.enabled && fan.guard !== 'guarding') { BF.toast(t('Saved when you press Apply')); return; }
        await post('/api/settings/fan', Object.assign({ apply_at_start: on ? 1 : 0 }, fan.enabled ? { target: fan.saved_target, enabled: 1 } : { enabled: 0 }));
        BF.toast(t('Saved'));
      });
      fanBox.append(
        option([t('Fan target'), fanState], note(t('Lower starts the fan sooner. {min}–{max} °C; {max} is this console\'s own value. BFpilot sets it again when a game resets it.', { min: fan.min, max })),
          [h('div', { class: 'sx-step' }, button('−', () => step(-1), null, { 'aria-label': t('Lower') }), input, button('+', () => step(1), null, { 'aria-label': t('Higher') })),
            button(t('Apply'), () => {
              if (confirm(t('Set the fan target to {n} °C?', { n: input.value }))) send('/api/settings/fan', { target: input.value, enabled: 1, apply_at_start: atStart.checked ? 1 : 0 });
            }, 'primary')]),
        option(t('Also when BFpilot starts'), note(t('Sets your target again each time BFpilot starts.')), atStart, 'sx-fan-start'),
        option(t('Console default'), note(t('Stops BFpilot\'s fan control and puts {max} °C back.', { max })), button(t('Restore default'), () => send('/api/settings/fan/restore'))));
    }
    function draw(s) {
      fan = s.fan;
      dnsLast.textContent = s.github_dns && s.github_dns.last ? t('Last lookup: {m}', { m: s.github_dns.last }) : '';
      fanBox.classList.toggle('off', !fan.on);
      put(fanOff, fan.on ? null : badge(t('Off')));
      facts(temps, [[t('CPU'), s.temps.cpu >= 0 && `${s.temps.cpu} °C`], [t('GPU (closest sensor)'), s.temps.gpu >= 0 && `${s.temps.gpu} °C`],
        [t('Fan speed'), fan.duty_pct >= 0 && `${fan.duty_pct}%`], [t('Fan target now'), fan.supported && `${fan.target} °C`]]);
      const look = [fan.on, fan.supported, fan.stock].join();
      if (look !== fanLook) {
        fanLook = look;
        for (const old of fanBox.querySelectorAll('.sx-opt, .sx-warn')) old.remove();
        if (fan.on && !fan.supported) fanBox.append(warn(t('The fan device is not available on this console or firmware.')));
        else drawFan();
        // Turned off: everything stays in its place, grey and out of reach.
        if (!fan.on) for (const c of fanBox.querySelectorAll('button, input')) c.disabled = true;
      }
      const state = { guarding: [t('On: {n} °C', { n: fan.saved_target }), 'ok'], stopped: [t('Stopped'), 'warn'],
        conflict: [t('Stopped: another tool changes it'), 'warn'], failed: [t('Stopped: {m}', { m: msg(fan.message) }), 'bad'] }[fan.guard];
      put(fanState, state ? badge(state[0], state[1]) : null);
    }
    async function tick() {
      let s;
      try { s = await get('/api/settings/system'); } catch (e) { return; }
      draw(s);
    }
    function drawAbout(c) {
      const focused = cache.contains(document.activeElement) && document.activeElement;
      const up = c.uptime_s, min = Math.floor(up / 60) % 60, hours = Math.floor(up / 3600) % 24, days = Math.floor(up / 86400);
      facts(info, [[t('Firmware'), c.firmware], [t('Model'), c.model], [t('Address'), c.ip && `${c.ip}:${location.port || 80}`],
        [t('PS5 on for'), up >= 0 && (days ? t('{d} d {h} h', { d: days, h: hours }) : hours ? t('{h} h {m} min', { h: hours, m: min }) : t('{m} min', { m: min }))],
        [t('BFpilot and its memory'), [document.getElementById('build').textContent.split(' ')[0].replace(/^bfpilot-/, ''), c.memory && `${(c.memory / 1048576).toFixed(1)} MB`].filter(Boolean).join(', ')]]);
      cacheSize.textContent = c.cache == null ? t('Unknown') : c.cache ? BF.shortSize(c.cache) : t('empty');
      info.append(cache);
      if (focused) focused.focus({ preventScroll: true });
    }
    async function drawInfo() {
      let c;
      try { c = await get('/api/settings/console'); } catch (e) { return; }
      drawAbout(c);
    }
    if (first) draw(first);
    if (about) drawAbout(about);
    put(scroll, h('div', { class: 'sx-set' }, h('div', { class: 'sx-col' }, general, features), h('div', { class: 'sx-col' }, fanBox,
      h('div', { class: 'sx-panel' }, h('h3', { text: t('Console') }), info,
        h('p', { class: 'sx-note sx-support' }, t('BFpilot is MIT-licensed homebrew by ItsBlurf; credits are in NOTICE.md. If you like it, please consider supporting me: '),
          h('b', { text: 'paypal.me/nblurf' }), '.')))));
    if (prefs) payloadSwitches();
    every(2000, tick);
    every(30000, drawInfo);
  }

  /* ================================================================ shell */
  let current = '';
  let host = null;
  const renderers = { payloads: renderPayloads, packages: renderPackages, storage: renderStorage, settings: renderSettings };

  let renders = 0;
  async function render(name) {
    if (name !== current || !host) return;
    const mine = ++renders;
    stopTimers();
    try {
      await renderers[name](host);
    } catch (err) {
      if (mine === renders && current) put(host, h('div', { class: 'sx-panel' }, warn(msg(err.message || String(err)))));
    }
    if (mine === renders && current) fit();
  }

  /* Make the page exactly fill the screen below the top bar, so only the
   * view's own list scrolls (narrow screens scroll the page instead). */
  function fit() {
    if (!host) return;
    const page = host.querySelector('.sx-page');
    if (!page) return;
    if (document.documentElement.classList.contains('w-nav')) { page.style.height = ''; return; }
    const top = page.getBoundingClientRect().top + window.scrollY;
    const pad = parseFloat(getComputedStyle(host).paddingBottom) || 0;
    const height = Math.max(320, window.innerHeight - top - pad);
    page.style.height = height + 'px';
    // Anything below the section (footer, status) still counts: take it off.
    const extra = document.scrollingElement.scrollHeight - window.innerHeight;
    if (extra > 0) page.style.height = Math.max(320, height - extra) + 'px';
  }
  window.addEventListener('resize', fit);
  /* The top bar grows when the drives are listed: fill the rest again. */
  if (window.ResizeObserver) new ResizeObserver(fit).observe(document.querySelector('header.top'));

  function focusables() {
    return Array.from(host.querySelectorAll('button:not([disabled]),input:not([disabled]),select:not([disabled]),a[href]'))
      .filter(n => n.offsetParent !== null && !n.closest('[hidden]'));
  }

  /* Move focus to the nearest control in a direction (dx, dy). */
  function spatial(dx, dy) {
    const list = focusables();
    if (!list.length) return false;
    const a = document.activeElement;
    if (!a || !host.contains(a)) { list[0].focus(); list[0].scrollIntoView({ block: 'nearest' }); return true; }
    const r = a.getBoundingClientRect();
    const cx = r.left + r.width / 2, cy = r.top + r.height / 2;
    let best = null, bestScore = Infinity;
    const box = a.closest('.sx-opt') && a.closest('.sx-panel');
    for (const n of list) {
      if (n === a) continue;
      const b = n.getBoundingClientRect();
      const nx = b.left + b.width / 2, ny = b.top + b.height / 2;
      // Must lie in the direction pressed (edges, not centers, so wide rows work).
      const ahead = dy > 0 ? b.top >= r.bottom - 4 : dy < 0 ? b.bottom <= r.top + 4 : dx > 0 ? b.left >= r.right - 4 : b.right <= r.left + 4;
      if (!ahead) continue;
      const main = dy ? Math.abs(ny - cy) : Math.abs(nx - cx);
      const side = dy ? Math.max(0, Math.max(b.left - r.right, r.left - b.right)) : Math.max(0, Math.max(b.top - r.bottom, r.top - b.bottom));
      // Boxes of options: up and down visit every option of this column, sideways stays in the row or changes column.
      const own = box && box.contains(n);
      if (own && !dy && side) continue;
      const other = box && !own && n.closest('.sx-panel');
      if (other) {
        const o = other.getBoundingClientRect(), mine = box.getBoundingClientRect();
        if ((o.left < mine.right && o.right > mine.left) !== Boolean(dy)) continue;
      }
      const score = main + side * (own ? .1 : 3);
      if (score < bestScore) { bestScore = score; best = n; }
    }
    if (!best) return false;
    best.focus({ preventScroll: true });
    best.scrollIntoView({ block: 'nearest', inline: 'nearest' });
    return true;
  }

  /* Arrow keys (the PS5 D-pad) inside an open section. Text fields keep
   * left/right for the caret; lists and number fields keep their own keys. */
  document.addEventListener('keydown', (event) => {
    if (!current || !host || host.hidden || event.defaultPrevented) return;
    const code = event.keyCode || 0;
    const dir = { 37: [-1, 0], 38: [0, -1], 39: [1, 0], 40: [0, 1] }[code] ||
      { ArrowLeft: [-1, 0], ArrowUp: [0, -1], ArrowRight: [1, 0], ArrowDown: [0, 1] }[event.key];
    if (!dir) return;
    const a = document.activeElement;
    if (a && a !== document.body && !host.contains(a)) return;
    const tag = a ? a.tagName : '';
    if (tag === 'SELECT' || tag === 'TEXTAREA') return;
    if (tag === 'INPUT' && a.type !== 'checkbox' && !a.closest('.sx-step') && (dir[0] !== 0 || a.type === 'number')) return;
    if (spatial(dir[0], dir[1])) event.preventDefault();
  });

  window.BFSections = {
    async show(name, root) {
      host = root;
      current = name;
      put(host, h('p', { class: 'sx-empty', text: t('Loading…') }));
      await render(name);
      if (current !== name) return;
      const first = host.querySelector('.sx-nav [aria-selected="true"]') || focusables()[0];
      if (first) first.focus({ preventScroll: true });
    },
    hide() {
      stopTimers();
      current = '';
      payFrame = null;
    },
    /* Gamepad D-pad (when the browser offers the Gamepad API). */
    move(delta) { spatial(0, delta); },
    /* R1: press the focused control. */
    activate() {
      const a = document.activeElement;
      if (a && host && host.contains(a) && (a.tagName === 'BUTTON' || a.type === 'checkbox')) a.click();
    }
  };
})();
