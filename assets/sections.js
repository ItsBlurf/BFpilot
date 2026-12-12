/*
 * BFpilot 0.5.0 sections: Packages, Payloads, Storage, Settings.
 * Loaded on first use by files.html; Files stays the default view.
 * Uses window.BF (api, toast, formatText, shortSize, showSection, openInFiles,
 * installPaths) from files.html. MIT, written for BFpilot.
 */
(function () {
  'use strict';
  const BF = window.BF;
  const t = (s, v) => BF.formatText(s, v);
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
  /* replaceChildren without the null/false holes conditional parts leave. */
  function put(node, ...kids) { node.replaceChildren(...kids.flat().filter(k => k !== null && k !== undefined && k !== false)); }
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
    const body = await r.json().catch(() => ({}));
    if (!r.ok || body.ok === false) {
      const e = new Error(body.error || ('HTTP ' + r.status));
      e.status = r.status;
      e.body = body;
      throw e;
    }
    return body;
  }
  function fail(err) { BF.toast(err.message || String(err), 'err'); }
  function when(sec) {
    if (!sec) return t('never');
    const d = new Date(sec * 1000);
    return d.toLocaleString();
  }
  /* Icon that falls back to the plain tile when the image cannot be decoded. */
  function img(src) {
    const node = h('img', { src, alt: '', loading: 'lazy' });
    node.addEventListener('error', () => node.replaceWith(h('div', { class: 'sx-icon', 'aria-hidden': 'true' })), { once: true });
    return node;
  }
  function empty(text) { return h('p', { class: 'sx-empty' }, text); }
  function badge(text, kind) { return h('span', { class: 'sx-badge ' + (kind || '') }, text); }

  /* Tabs inside a section. */
  function tabs(names, current, onpick) {
    return h('div', { class: 'sx-tabs', role: 'tablist' },
      names.map(([key, label]) => button(label, () => onpick(key), null,
        { role: 'tab', 'aria-selected': String(key === current) })));
  }

  /* Timers belong to the section that started them and stop when it hides. */
  const timers = new Set();
  function every(ms, fn) { const id = setInterval(fn, ms); timers.add(id); return id; }
  function stopTimers() { for (const id of timers) clearInterval(id); timers.clear(); }

  /* ---------------------------------------------------------------- style */
  const css = `
  .sx { display: grid; gap: 12px; }
  .sx-head { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; }
  .sx-head h2 { margin: 0 8px 0 0; font-size: 17px; }
  .sx-panel { border: 1px solid var(--line); border-radius: 8px; background: var(--panel); padding: 12px;
    box-shadow: 0 8px 22px var(--shadow); min-width: 0; }
  .sx-panel h3 { margin: 0 0 8px; font-size: 14px; }
  .sx-tabs { display: flex; flex-wrap: wrap; gap: 4px; }
  .sx-tabs [aria-selected="true"] { border-color: #426f59; background: #183126; color: #c6e8d6; font-weight: 600; }
  .sx-row { display: grid; grid-template-columns: 48px minmax(0, 1fr) auto; gap: 10px; align-items: center;
    padding: 8px 6px; border-top: 1px solid var(--line); }
  .sx-row.noicon { grid-template-columns: minmax(0, 1fr) auto; }
  .sx-row:first-child { border-top: 0; }
  .sx-row img, .sx-icon { width: 48px; height: 48px; border-radius: 6px; object-fit: cover; background: var(--soft); }
  .sx-main { min-width: 0; }
  .sx-name { font-weight: 600; overflow-wrap: anywhere; }
  .sx-sub { color: var(--muted); font-size: 12px; overflow-wrap: anywhere; margin-top: 2px; }
  .sx-acts { display: flex; gap: 6px; flex-wrap: wrap; justify-content: flex-end; }
  .sx-badge { display: inline-block; border: 1px solid var(--line); border-radius: 999px; padding: 1px 8px;
    font-size: 11px; color: var(--muted); margin-left: 6px; vertical-align: 1px; }
  .sx-badge.ok { color: #a9e2c4; border-color: #426f59; }
  .sx-badge.warn { color: #e6d79c; border-color: #6b6136; }
  .sx-badge.bad { color: var(--red); border-color: #71333a; }
  .sx-empty { color: var(--muted); margin: 6px 0; }
  .sx-note { color: var(--muted); font-size: 12px; margin: 4px 0 0; }
  .sx-warn { color: #e6d79c; font-size: 12px; margin: 4px 0 0; }
  .sx-form { display: flex; gap: 6px; flex-wrap: wrap; align-items: center; }
  .sx-form input[type="text"], .sx-form input[type="url"], .sx-form input[type="number"], .sx-form select, .sx select {
    min-height: 34px; padding: 6px 8px; color: var(--ink); background: var(--paper); border: 1px solid #3b4d60;
    border-radius: 4px; font: inherit; min-width: 0; }
  .sx-form input[type="text"], .sx-form input[type="url"] { flex: 1 1 260px; }
  .sx-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(320px, 1fr)); gap: 12px; }
  .sx-bar { height: 8px; border-radius: 4px; background: var(--soft); overflow: hidden; margin-top: 6px; }
  .sx-bar > span { display: block; height: 100%; background: var(--deep-2); }
  .sx-list { max-height: calc(100vh - 290px); overflow: auto; }
  .sx-kv { display: grid; grid-template-columns: auto 1fr; gap: 4px 12px; font-size: 13px; }
  .sx-kv dt { color: var(--muted); }
  .sx-kv dd { margin: 0; }
  .sx input[type="checkbox"] { width: 16px; height: 16px; min-height: 0; margin: 0 4px 0 0; vertical-align: -3px; }
  .sx :focus-visible { outline: none; border-color: var(--deep-2); box-shadow: 0 0 0 3px var(--focus); }
  .ps5 .sx-head h2 { font-size: 15px; }
  .ps5 .sx-row { padding: 6px 4px; }
  .ps5 .sx-row img, .ps5 .sx-icon { width: 40px; height: 40px; }
  .ps5 .sx-row { grid-template-columns: 40px minmax(0, 1fr) auto; }
  .ps5 .sx-row.noicon { grid-template-columns: minmax(0, 1fr) auto; }
  @media (max-width: 700px) {
    .sx-row { grid-template-columns: 40px minmax(0, 1fr); }
    .sx-row.noicon { grid-template-columns: minmax(0, 1fr); }
    .sx-row .sx-acts { grid-column: 1 / -1; justify-content: flex-start; }
    .sx-grid { grid-template-columns: minmax(0, 1fr); }
  }`;
  document.head.appendChild(h('style', { id: 'sections-style' }, css));

  /* ================================================================ Payloads */
  const pay = { tab: 'library', repo: '', source: 0, category: '', filter: '' };

  async function renderPayloads(root) {
    const body = h('div', { class: 'sx-panel' });
    const head = h('div', { class: 'sx-head' }, h('h2', { text: t('Payloads') }),
      tabs([['library', t('Library')], ['github', t('GitHub')], ['catalog', t('Catalogs')],
        ['running', t('Running')], ['autoload', t('Autoload')]], pay.tab,
        (k) => { pay.tab = k; stopTimers(); render('payloads'); }));
    put(root, h('div', { class: 'sx' }, head, jobBox(), body));
    const fn = { library: payLibrary, github: payGithub, catalog: payCatalog, running: payRunning, autoload: payAutoload }[pay.tab];
    await fn(body);
  }

  /* Download job status, shared by GitHub and catalog downloads. */
  function jobBox() {
    const box = h('div', { class: 'sx-panel', id: 'sx-job', hidden: true });
    let lastState = '';
    const tick = async () => {
      let j;
      try { j = await get('/api/payloads/job'); } catch (e) { return; }
      const running = j.state === 'running';
      // Show a running job, and the result of one this view watched finish.
      if (!running && lastState !== 'running') { lastState = j.state; return; }
      box.hidden = false;
      const pct = j.total ? Math.floor(j.done * 100 / j.total) : 0;
      put(box, ...[
        h('div', { class: 'sx-head' },
          h('strong', { text: running ? t('Downloading {name}', { name: j.name }) : j.message }),
          running ? button(t('Cancel'), () => post('/api/payloads/job/cancel').catch(fail), 'danger') : null),
        running ? h('div', { class: 'sx-bar', role: 'progressbar', 'aria-valuenow': pct, 'aria-valuemin': 0,
          'aria-valuemax': 100, 'aria-label': t('Download progress') }, h('span', { style: `width:${pct}%` })) : null,
        running ? h('p', { class: 'sx-note', text: `${size(j.done)} / ${j.total ? size(j.total) : '?'}` }) : null].filter(Boolean));
      if (lastState === 'running' && !running) {
        BF.toast(j.message, j.state === 'done' ? '' : 'err');
        if (pay.tab === 'library' || pay.tab === 'catalog') render('payloads');
      }
      lastState = j.state;
    };
    every(700, tick);
    tick();
    return box;
  }

  async function startDownload(url, params) {
    try {
      await post(url, params);
      BF.toast(t('Download started'));
    } catch (err) {
      if (err.status === 409 && err.body && err.body.conflict) {
        const replace = confirm(t('A payload with this name is already in the library. Replace it? Choose Cancel to keep both.'));
        try { await post(url, Object.assign({}, params, { mode: replace ? 'replace' : 'keep' })); BF.toast(t('Download started')); }
        catch (e) { fail(e); }
      } else fail(err);
    }
  }

  async function updatePayload(up) {
    if (up.source === 'github') {
      return startDownload('/api/payloads/github/download', { repo: up.repo, tag: up.latest, asset: up.asset, mode: 'replace' });
    }
    try {
      const s = await get('/api/payloads/catalogs');
      const index = s.sources.findIndex(x => x.url === up.catalog_url);
      if (index < 0) { BF.toast(t('That catalog is no longer in your list'), 'err'); return; }
      return startDownload('/api/payloads/catalog/download', { source: index, id: up.catalog_id, mode: 'replace' });
    } catch (e) { fail(e); }
  }

  async function payLibrary(body) {
    const [lib, upd] = await Promise.all([get('/api/payloads/library'), Promise.resolve(null)]);
    const updates = new Map((upd && upd.updates || []).map(u => [u.name, u]));
    const list = lib.payloads.slice().sort((a, b) => (b.favorite - a.favorite) || a.name.localeCompare(b.name));
    const rows = h('div', { class: 'sx-list' });
    const draw = (upMap) => {
      put(rows, ...(list.length ? list.map(p => {
        const m = p.meta || {};
        const from = m.source === 'github' ? `GitHub ${m.repo} ${m.tag}` : m.source === 'catalog' ? `${m.catalog_name || t('Catalog')} ${m.version}` : t('Added from Files');
        const up = upMap.get(p.name);
        return h('div', { class: 'sx-row noicon' },
          h('div', { class: 'sx-main' },
            h('div', { class: 'sx-name' }, p.favorite ? '★ ' : '', p.name,
              up ? badge(t('Update: {v}', { v: up.latest }), 'warn') : null),
            h('div', { class: 'sx-sub', text: `${from} · ${size(p.size)}` })),
          h('div', { class: 'sx-acts' },
            button(t('Launch'), async () => {
              if (!confirm(t('Send {name} to the payload loader?', { name: p.name }))) return;
              try { BF.toast((await post('/api/payloads/launch', { name: p.name })).message); } catch (e) { fail(e); }
            }, 'primary'),
            up ? button(t('Update'), () => updatePayload(up)) : null,
            button(p.favorite ? t('Unfavorite') : t('Favorite'), async () => {
              try { await post('/api/payloads/favorite', { name: p.name, on: p.favorite ? 0 : 1 }); render('payloads'); } catch (e) { fail(e); }
            }),
            button(t('Delete'), async () => {
              if (!confirm(t('Delete {name} from Payloads? The file is removed from {folder}.', { name: p.name, folder: lib.folder }))) return;
              try { await post('/api/payloads/delete', { name: p.name }); render('payloads'); } catch (e) { fail(e); }
            }, 'danger')));
      }) : [empty(t('No payloads yet. Download one from GitHub or a catalog, or use "Add to Payloads" on a file in Files.'))]));
    };
    draw(updates);
    const check = button(t('Check for updates'), async () => {
      check.disabled = true;
      try {
        const u = await get('/api/payloads/updates?refresh=1');
        draw(new Map(u.updates.map(x => [x.name, x])));
        BF.toast(u.updates.length ? t('{n} update(s) available', { n: u.updates.length }) :
          u.failed ? t('Some sources could not be checked') : t('Everything is up to date'));
      } catch (e) { fail(e); } finally { check.disabled = false; }
    });
    put(body, h('div', { class: 'sx-head' }, h('h3', { text: t('Library') }), check,
      lib.https ? null : badge(t('Downloads unavailable in this build'), 'warn')),
      h('p', { class: 'sx-note', text: t('Stored in {folder}.', { folder: lib.folder }) }), rows);
  }

  async function payGithub(body) {
    const r = await get('/api/payloads/github/repos');
    if (!pay.repo || !r.repos.includes(pay.repo)) pay.repo = r.repos[0] || '';
    const select = h('select', { 'aria-label': t('Repository'), onchange: (e) => { pay.repo = e.target.value; render('payloads'); } },
      r.repos.map(x => h('option', { value: x, selected: x === pay.repo }, x)));
    const input = h('input', { type: 'text', placeholder: 'owner/repo', 'aria-label': t('Add a repository') });
    const add = button(t('Add'), async () => {
      try { const res = await post('/api/payloads/github/repos/add', { repo: input.value }); pay.repo = res.repos[res.repos.length - 1]; render('payloads'); }
      catch (e) { fail(e); }
    });
    const remove = button(t('Remove'), async () => {
      if (!pay.repo || !confirm(t('Remove {repo} from the list?', { repo: pay.repo }))) return;
      try { await post('/api/payloads/github/repos/remove', { repo: pay.repo }); pay.repo = ''; render('payloads'); } catch (e) { fail(e); }
    });
    const list = h('div', { class: 'sx-list' }, empty(t('Loading releases…')));
    const refresh = button(t('Refresh'), () => loadReleases(1));
    put(body, h('div', { class: 'sx-form' }, select, refresh, remove),
      h('div', { class: 'sx-form' }, input, add),
      h('p', { class: 'sx-note', text: t('Release lists are kept for an hour to stay within GitHub\'s limits.') }), list);
    async function loadReleases(force) {
      if (!pay.repo) { put(list, empty(t('Add a repository to start.'))); return; }
      put(list, empty(t('Loading releases…')));
      try {
        const d = await get('/api/payloads/github/releases?' + new URLSearchParams({ repo: pay.repo, refresh: force ? 1 : 2 }));
        const parts = [];
        if (d.stale) parts.push(h('p', { class: 'sx-warn', text: t('Showing the saved list: {w}', { w: d.warning }) }));
        if (!d.releases.length) parts.push(empty(t('No releases.')));
        for (const rel of d.releases) {
          parts.push(h('div', { class: 'sx-row noicon' },
            h('div', { class: 'sx-main' },
              h('div', { class: 'sx-name' }, rel.name || rel.tag, rel.prerelease ? badge(t('pre-release'), 'warn') : null),
              h('div', { class: 'sx-sub', text: `${rel.tag} · ${rel.published_at ? rel.published_at.slice(0, 10) : ''}` }),
              rel.body ? h('div', { class: 'sx-sub', text: rel.body.slice(0, 300) }) : null),
            h('div', { class: 'sx-acts' }, rel.assets.length ? rel.assets.map(a =>
              button(`${a.name} (${size(a.size)})`, () => startDownload('/api/payloads/github/download',
                { repo: pay.repo, tag: rel.tag, asset: a.name }), 'primary',
                { title: a.checksum ? t('Checked against GitHub\'s SHA-256 after download') : t('GitHub published no checksum for this file') }))
              : h('span', { class: 'sx-note', text: t('No payload files') }))));
        }
        put(list, ...parts);
      } catch (e) {
        put(list, h('p', { class: 'sx-warn', text: e.message }));
      }
    }
    loadReleases(0);
  }

  async function payCatalog(body) {
    const s = await get('/api/payloads/catalogs');
    if (pay.source >= s.sources.length) pay.source = 0;
    const select = h('select', { 'aria-label': t('Catalog'), onchange: (e) => { pay.source = Number(e.target.value); render('payloads'); } },
      s.sources.map((x, i) => h('option', { value: i, selected: i === pay.source }, x.name)));
    const url = h('input', { type: 'url', placeholder: 'https://…/payloads_v2.json', 'aria-label': t('Catalog link') });
    const add = button(t('Add catalog'), async () => {
      try { const r = await post('/api/payloads/catalogs/add', { url: url.value }); pay.source = r.sources.length - 1; render('payloads'); }
      catch (e) { fail(e); }
    });
    const remove = button(t('Remove'), async () => {
      if (!confirm(t('Remove this catalog from the list?'))) return;
      try { await post('/api/payloads/catalogs/remove', { index: pay.source }); pay.source = 0; render('payloads'); } catch (e) { fail(e); }
    });
    const search = h('input', { type: 'text', placeholder: t('Filter'), 'aria-label': t('Filter payloads'), value: pay.filter });
    const cat = h('select', { 'aria-label': t('Category') });
    const list = h('div', { class: 'sx-list' }, empty(t('Loading catalog…')));
    put(body, 
      h('div', { class: 'sx-form' }, select, button(t('Refresh'), () => load(1)), remove),
      h('div', { class: 'sx-form' }, url, add),
      h('div', { class: 'sx-form' }, search, cat),
      h('p', { class: 'sx-note', text: t('The default list is PLK\'s payload mirror (itsPLK/ps5-payloads-mirror). Files are checked against the listed SHA-256 when there is one.') }),
      list);
    let data = null, icons = {};
    function draw() {
      if (!data) return;
      const q = search.value.trim().toLowerCase();
      pay.filter = search.value;
      pay.category = cat.value;
      const items = data.payloads.filter(p => (!cat.value || p.category === cat.value) &&
        (!q || (p.name + ' ' + p.description + ' ' + p.author).toLowerCase().includes(q)));
      const parts = [];
      if (data.stale) parts.push(h('p', { class: 'sx-warn', text: t('Showing the saved list: {w}', { w: data.warning }) }));
      if (data.rejected) parts.push(h('p', { class: 'sx-note', text: t('{n} entries were skipped (missing file name, not HTTPS, or invalid checksum).', { n: data.rejected }) }));
      for (const p of items) {
        const icon = icons[p.icon_key || p.id];
        parts.push(h('div', { class: 'sx-row' },
          icon ? img(icon) : h('div', { class: 'sx-icon', 'aria-hidden': 'true' }),
          h('div', { class: 'sx-main' },
            h('div', { class: 'sx-name' }, p.name, p.version ? badge(p.version) : null,
              p.installed ? badge(p.update ? t('update available') : t('in library'), p.update ? 'warn' : 'ok') : null),
            h('div', { class: 'sx-sub', text: [p.category, p.author, p.last_update].filter(Boolean).join(' · ') }),
            p.description ? h('div', { class: 'sx-sub', text: p.description }) : null),
          h('div', { class: 'sx-acts' }, button(p.installed ? (p.update ? t('Update') : t('Download again')) : t('Download'),
            () => startDownload('/api/payloads/catalog/download', { source: pay.source, id: p.id, mode: p.installed ? 'replace' : '' }), 'primary'))));
      }
      if (!items.length) parts.push(empty(t('Nothing matches.')));
      put(list, ...parts);
    }
    search.addEventListener('input', draw);
    cat.addEventListener('change', draw);
    async function load(force) {
      put(list, empty(t('Loading catalog…')));
      try {
        data = await get('/api/payloads/catalog?' + new URLSearchParams({ source: pay.source, refresh: force ? 1 : 2 }));
        const cats = [...new Set(data.payloads.map(p => p.category))].sort();
        put(cat, h('option', { value: '' }, t('All categories')),
          ...cats.map(c => h('option', { value: c, selected: c === pay.category }, c)));
        draw();
        if (data.has_icons) {
          fetch('/api/payloads/catalog/icons?source=' + pay.source).then(r => r.json()).then(j => { icons = j.icons || {}; draw(); }).catch(() => {});
        }
      } catch (e) { put(list, h('p', { class: 'sx-warn', text: e.message })); }
    }
    load(0);
  }

  async function payRunning(body) {
    let showSystem = false;
    const list = h('div', { class: 'sx-list' });
    const toggle = h('input', { type: 'checkbox', id: 'sx-system', onchange: (e) => { showSystem = e.target.checked; load(); } });
    const kinds = { bfpilot: t('BFpilot'), helper: t('BFpilot helper'), loader: t('Loader / service'), started: t('Started by BFpilot'), payload: t('Other payload'), system: t('System') };
    put(body, h('div', { class: 'sx-form' }, button(t('Refresh'), () => load()),
      h('label', { for: 'sx-system' }, toggle, ' ', t('Show system processes'))),
      h('p', { class: 'sx-note', text: t('Every payload is named payload.elf by the loader; BFpilot labels the ones it started.') }), list);
    async function load() {
      let d;
      try { d = await get('/api/system/processes' + (showSystem ? '?system=1' : '')); } catch (e) { put(list, h('p', { class: 'sx-warn', text: e.message })); return; }
      const focused = document.activeElement && document.activeElement.dataset && document.activeElement.dataset.pid;
      put(list, ...d.processes.map(p => h('div', { class: 'sx-row noicon' },
        h('div', { class: 'sx-main' },
          h('div', { class: 'sx-name' }, p.label || p.name, badge(kinds[p.kind] || p.kind, p.kind === 'started' ? 'ok' : '')),
          h('div', { class: 'sx-sub', text: `PID ${p.pid} · ${size(p.rss)}` })),
        h('div', { class: 'sx-acts' }, p.stoppable ? button(t('Stop'), () => stop(p), 'danger', { dataset: { pid: String(p.pid) } }) : null))));
      if (focused) { const b = list.querySelector(`[data-pid="${focused}"]`); if (b) b.focus(); }
    }
    async function stop(p) {
      const name = p.label || p.name;
      if (!confirm(t('Stop {name} (PID {pid})?', { name, pid: p.pid }))) return;
      try {
        BF.toast((await post('/api/system/processes/stop', { pid: p.pid })).message);
      } catch (e) {
        if (e.status === 409 && confirm(t('BFpilot did not start this payload. Stopping it can affect whatever it was doing. Stop it anyway?'))) {
          try { BF.toast((await post('/api/system/processes/stop', { pid: p.pid, foreign: 1 })).message); } catch (e2) { fail(e2); }
        } else if (e.status !== 409) fail(e);
      }
      load();
    }
    await load();
    every(3000, load);
  }

  async function payAutoload(body) {
    const [a, lib] = await Promise.all([get('/api/payloads/autoload'), get('/api/payloads/library')]);
    const cfg = JSON.parse(JSON.stringify(a.config));
    const status = h('div');
    const rows = h('div');
    const enabled = h('input', { type: 'checkbox', id: 'sx-al-on', checked: cfg.enabled, onchange: (e) => { cfg.enabled = e.target.checked; } });
    const pick = h('select', { 'aria-label': t('Payload to add') }, lib.payloads.filter(p => !/^bfpilot/i.test(p.name)).map(p => h('option', { value: p.name }, p.name)));
    function draw() {
      put(rows, ...(cfg.entries.length ? cfg.entries.map((e, i) => h('div', { class: 'sx-row noicon' },
        h('div', { class: 'sx-main' },
          h('div', { class: 'sx-name' }, `${i + 1}. ${e.name}`, e.exists === false ? badge(t('missing'), 'bad') : null),
          h('div', { class: 'sx-form' },
            h('label', {}, t('Wait before (s) '), h('input', { type: 'number', min: 0, max: a.limits.delay_ms / 1000, step: 0.5,
              value: e.delay_ms / 1000, 'aria-label': t('Delay for {name}', { name: e.name }),
              onchange: (ev) => { e.delay_ms = Math.round(Number(ev.target.value || 0) * 1000); } })),
            h('label', {}, h('input', { type: 'checkbox', checked: e.enabled !== false, onchange: (ev) => { e.enabled = ev.target.checked; } }), ' ', t('On')))),
        h('div', { class: 'sx-acts' },
          button('↑', () => { if (i) { cfg.entries.splice(i - 1, 0, cfg.entries.splice(i, 1)[0]); draw(); } }, null, { 'aria-label': t('Move up') }),
          button('↓', () => { if (i < cfg.entries.length - 1) { cfg.entries.splice(i + 1, 0, cfg.entries.splice(i, 1)[0]); draw(); } }, null, { 'aria-label': t('Move down') }),
          button(t('Remove'), () => { cfg.entries.splice(i, 1); draw(); })))) : [empty(t('The list is empty.'))]));
    }
    draw();
    put(body, 
      h('div', { class: 'sx-form' }, h('label', { for: 'sx-al-on' }, enabled, ' ', t('Run this list once after each console start'))),
      h('p', { class: 'sx-note', text: t('Starts {s} seconds after BFpilot is ready (cancel here). Restarting BFpilot does not run it again. If you also use another autoloader, do not list the same payloads twice.', { s: 5 }) }),
      a.config_error ? h('p', { class: 'sx-warn', text: a.config_error }) : null,
      status, rows,
      h('div', { class: 'sx-form' }, pick, button(t('Add'), () => {
        if (!pick.value) return;
        if (cfg.entries.length >= a.limits.entries) { BF.toast(t('At most {n} payloads', { n: a.limits.entries }), 'err'); return; }
        cfg.entries.push({ name: pick.value, delay_ms: cfg.entries.length ? 1000 : 0, enabled: true, exists: true }); draw();
      })),
      h('div', { class: 'sx-form' },
        button(t('Save'), async () => {
          try {
            await post('/api/payloads/autoload/save', null, { enabled: cfg.enabled, entries: cfg.entries.map(e => ({ name: e.name, delay_ms: e.delay_ms, enabled: e.enabled !== false })) });
            BF.toast(t('Saved'));
          } catch (e) { fail(e); }
        }, 'primary'),
        button(t('Run now'), async () => { try { BF.toast((await post('/api/payloads/autoload/run')).message); } catch (e) { fail(e); } })));
    async function tick() {
      let s;
      try { s = await get('/api/payloads/autoload'); } catch (e) { return; }
      const r = s.run;
      const label = { idle: '', countdown: t('Starting in {s} s', { s: Math.ceil(r.countdown_ms / 1000) }), running: t('Running'),
        done: t('Last run finished'), cancelled: t('Cancelled'), skipped: t('Already ran after this console start'),
        disabled: t('Off'), failed: t('Problem') }[r.state] || r.state;
      if (!label && !r.items.length) { put(status); return; }
      put(status, h('div', { class: 'sx-panel' },
        h('div', { class: 'sx-head' }, h('strong', { text: label }), r.message ? h('span', { class: 'sx-note', text: r.message }) : null,
          (r.state === 'countdown' || r.state === 'running') ? button(t('Cancel'), () => post('/api/payloads/autoload/cancel').catch(fail), 'danger') : null),
        r.items.length ? h('p', { class: 'sx-note', text: r.items.map(i => `${i.name}: ${i.status}${i.message ? ' (' + i.message + ')' : ''}`).join(' · ') }) : null));
    }
    tick();
    every(1000, tick);
  }

  /* ================================================================ Packages */
  const pk = { filter: 'all' };
  async function renderPackages(root) {
    const list = h('div', { class: 'sx-list' }, empty(t('Looking for packages…')));
    const info = h('p', { class: 'sx-note' });
    const filter = h('select', { 'aria-label': t('Show'), onchange: (e) => { pk.filter = e.target.value; draw(); } },
      [['all', t('All packages')], ['update', t('Updates for installed games')], ['not_installed', t('Not installed')], ['same', t('Already installed')]]
        .map(([v, l]) => h('option', { value: v, selected: v === pk.filter }, l)));
    const folderInput = h('input', { type: 'text', placeholder: '/data/my-packages', 'aria-label': t('Folder to scan') });
    const folders = h('div', { class: 'sx-form' });
    put(root, h('div', { class: 'sx' },
      h('div', { class: 'sx-head' }, h('h2', { text: t('Packages') }), button(t('Scan again'), () => load(1)), filter),
      h('div', { class: 'sx-panel' }, info, list),
      h('div', { class: 'sx-panel' }, h('h3', { text: t('Also scan these folders') }), folders,
        h('div', { class: 'sx-form' }, folderInput, button(t('Add folder'), async () => {
          try { await post('/api/packages/folders/add', { path: folderInput.value }); folderInput.value = ''; drawFolders(); load(1); } catch (e) { fail(e); }
        })),
        h('p', { class: 'sx-note', text: t('Always scanned: the top of each USB and M.2 drive and its pkg folder, /data/pkg, and packages found by Index All in Files.') }))));
    let data = null;
    const stateText = { not_installed: [t('Not installed'), ''], older: [t('Update for installed game'), 'warn'],
      same: [t('Same version installed'), 'ok'], newer: [t('Installed version is newer'), 'bad'], unknown: [t('Unknown'), ''] };
    function draw() {
      if (!data) return;
      const items = data.packages.filter(p => pk.filter === 'all' || (pk.filter === 'update' ? p.state === 'older' : p.state === pk.filter))
        .sort((a, b) => a.title.localeCompare(b.title) || a.path.localeCompare(b.path));
      info.textContent = data.scanning ? t('Scanning…') : t('{n} packages · scanned {when}', { n: data.packages.length, when: when(data.scanned_at) }) +
        (data.note ? ' · ' + data.note : '');
      put(list, ...(items.length ? items.map(p => {
        const [label, kind] = stateText[p.state] || stateText.unknown;
        return h('div', { class: 'sx-row' },
          p.has_icon ? img('/api/fs/pkg/icon?path=' + encodeURIComponent(p.path)) : h('div', { class: 'sx-icon', 'aria-hidden': 'true' }),
          h('div', { class: 'sx-main' },
            h('div', { class: 'sx-name' }, p.title || p.path.split('/').pop(), badge(label, kind)),
            h('div', { class: 'sx-sub', text: [p.title_id, p.version && t('version {v}', { v: p.version }),
              p.installed_version && p.state !== 'not_installed' && t('installed {v}', { v: p.installed_version }), size(p.size), p.platform].filter(Boolean).join(' · ') }),
            h('div', { class: 'sx-sub', text: p.path })),
          h('div', { class: 'sx-acts' },
            button(t('Show in Files'), () => BF.openInFiles(p.path)),
            button(t('Install'), () => {
              if ((p.state === 'same' || p.state === 'newer') &&
                !confirm(t('{what}. Install this package anyway?', { what: label }))) return;
              BF.installPaths([p.path]);
            }, 'warn')));
      }) : [empty(data.scanning ? t('Scanning…') : t('No packages found.'))]));
    }
    async function drawFolders() {
      try {
        const f = await get('/api/packages/folders');
        put(folders, ...(f.folders.length ? f.folders.map(x => h('span', { class: 'sx-badge' }, x, ' ',
          button('×', async () => { try { await post('/api/packages/folders/remove', { path: x }); drawFolders(); } catch (e) { fail(e); } }, null, { 'aria-label': t('Remove {f}', { f: x }) }))) : [h('span', { class: 'sx-note', text: t('None') })]));
      } catch (e) { fail(e); }
    }
    async function load(force) {
      try {
        data = await get('/api/packages/list' + (force ? '?refresh=1' : ''));
        draw();
        if (data.scanning) setTimeout(() => { if (current === 'packages') load(0); }, 800);
      } catch (e) { put(list, h('p', { class: 'sx-warn', text: e.message })); }
    }
    drawFolders();
    load(0);
  }

  /* ================================================================ Storage */
  const st = { kind: 'files', type: 'all', root: '/data' };
  async function renderStorage(root) {
    const drives = h('div', { class: 'sx-grid' });
    const big = h('div', { class: 'sx-list' }, empty(t('Loading…')));
    const bigInfo = h('p', { class: 'sx-note' });
    const titles = h('div', { class: 'sx-list' }, empty(t('Loading…')));
    const rootSel = h('select', { 'aria-label': t('Drive'), onchange: (e) => { st.root = e.target.value; loadBig(); } });
    const kindSel = h('select', { 'aria-label': t('Files or folders'), onchange: (e) => { st.kind = e.target.value; loadBig(); } },
      [['files', t('Biggest files')], ['folders', t('Biggest folders')]].map(([v, l]) => h('option', { value: v, selected: v === st.kind }, l)));
    const typeSel = h('select', { 'aria-label': t('Type'), onchange: (e) => { st.type = e.target.value; loadBig(); } },
      [['all', t('All types')], ['pkg', 'PKG'], ['image', t('Disk images')], ['video', t('Videos')], ['archive', t('Archives')], ['save', t('Saves')]]
        .map(([v, l]) => h('option', { value: v, selected: v === st.type }, l)));
    put(root, h('div', { class: 'sx' },
      h('div', { class: 'sx-head' }, h('h2', { text: t('Storage') })),
      drives,
      h('div', { class: 'sx-panel' }, h('div', { class: 'sx-head' }, h('h3', { text: t('What takes space') }), rootSel, kindSel, typeSel),
        bigInfo, big),
      h('div', { class: 'sx-panel' }, h('h3', { text: t('Installed games and apps') }),
        h('p', { class: 'sx-note', text: t('Uninstalling asks the console to remove the title, the same way the home screen does.') }), titles)));
    try {
      const p = await get('/api/fs/places');
      const seen = new Set();
      const places = (p.places || []).filter(x => x.statvfs && x.totalBytes > 0 &&
        !['root', 'mounts', 'network'].includes(x.kind)).filter(x => {
        const key = x.dev + ':' + x.totalBytes;
        if (seen.has(key)) return false;
        seen.add(key);
        return true;
      });
      put(drives, ...places.map(x => {
        const total = Number(x.usableTotalBytes || x.totalBytes);
        const free = Number(x.availableBytes ?? x.freeBytes);
        const pct = total ? Math.min(100, Math.round((total - free) * 100 / total)) : 0;
        const label = ['user', 'internal'].includes(x.kind) ? t('Console storage') : (x.label || x.path);
        return h('div', { class: 'sx-panel' }, h('div', { class: 'sx-name', text: label }),
          h('div', { class: 'sx-sub', text: t('{free} free of {total}', { free: size(free), total: size(total) }) }),
          h('div', { class: 'sx-bar', role: 'meter', 'aria-valuenow': pct, 'aria-valuemin': 0, 'aria-valuemax': 100, 'aria-label': t('{p}% used', { p: pct }) }, h('span', { style: `width:${pct}%` })));
      }));
      const roots = [['/', t('Everything indexed')], ...(p.places || [])
        .filter(x => x.mounted !== false && !['root', 'mounts', 'network'].includes(x.kind)).map(x => [x.path, `${x.label} (${x.path})`])];
      if (!roots.some(([v]) => v === st.root)) st.root = '/';
      put(rootSel, ...roots.map(([v, l]) => h('option', { value: v, selected: v === st.root }, l)));
    } catch (e) { put(drives, h('p', { class: 'sx-warn', text: e.message })); }
    async function loadBig() {
      put(big, empty(t('Loading…')));
      try {
        const d = await get('/api/storage/largest?' + new URLSearchParams({ root: st.root, kind: st.kind, type: st.type, limit: 50 }));
        bigInfo.textContent = t('From the search index of {when}.', { when: when(d.builtAt) }) + (d.stale ? ' ' + t('Files changed since; rebuild the index in Files (Index All) for fresh numbers.') : '');
        put(big, ...(d.results.length ? d.results.map(r => h('div', { class: 'sx-row noicon' },
          h('div', { class: 'sx-main' }, h('div', { class: 'sx-name', text: r.path.split('/').pop() || r.path }), h('div', { class: 'sx-sub', text: r.path })),
          h('div', { class: 'sx-acts' }, h('strong', { text: size(r.size) }), button(t('Show in Files'), () => BF.openInFiles(st.kind === 'folders' ? r.path + '/' : r.path))))) : [empty(t('Nothing found.'))]));
      } catch (e) {
        bigInfo.textContent = '';
        put(big, h('p', { class: 'sx-warn', text: /empty/.test(e.message) ? t('The search index is empty. Use Index All in Files first.') : e.message }));
      }
    }
    async function loadTitles() {
      try {
        const d = await get('/api/storage/titles');
        const kindName = { app: t('Game / app'), patch: t('Update'), addcont: t('Add-on') };
        put(titles, ...(d.titles.length ? d.titles.map(x => h('div', { class: 'sx-row' },
          x.icon ? img('/api/storage/icon?id=' + encodeURIComponent(x.id)) : h('div', { class: 'sx-icon', 'aria-hidden': 'true' }),
          h('div', { class: 'sx-main' }, h('div', { class: 'sx-name' }, x.name, badge(kindName[x.kind])),
            h('div', { class: 'sx-sub', text: [x.id, x.label, x.version && t('version {v}', { v: x.version }), x.base === '/user' ? t('internal') : x.base].filter(Boolean).join(' · ') })),
          h('div', { class: 'sx-acts' }, button(t('Show in Files'), () => BF.openInFiles(x.folder + '/')),
            button(t('Uninstall'), () => uninstall(x, kindName[x.kind]), 'danger')))) : [empty(t('No installed titles found.'))]));
      } catch (e) { put(titles, h('p', { class: 'sx-warn', text: e.message })); }
    }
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
          if (!e.exists) { BF.toast(t('Removed {name}', { name: x.name })); loadTitles(); return; }
        }
        BF.toast(t('The console is still removing it.'));
      } catch (e) { fail(e); }
    }
    loadBig();
    loadTitles();
  }

  /* ================================================================ Settings */
  async function renderSettings(root) {
    const fanBox = h('div', { class: 'sx-panel' });
    const temps = h('dl', { class: 'sx-kv' });
    const dnsBox = h('div', { class: 'sx-panel' });
    put(root, h('div', { class: 'sx' },
      h('div', { class: 'sx-head' }, h('h2', { text: t('Settings') })),
      h('div', { class: 'sx-grid' }, fanBox, h('div', { class: 'sx-panel' }, h('h3', { text: t('Temperatures') }), temps)),
      dnsBox,
      h('div', { class: 'sx-panel' }, h('h3', { text: t('About') }),
        h('p', { class: 'sx-note', text: t('BFpilot is MIT-licensed homebrew. Payload catalog from PLK\'s payload mirror; GitHub download from Payload Manager+ (ItsBlurf); fan device facts from drakmor\'s fan_target; HTTPS by curl and Mbed TLS with Mozilla\'s CA list. Full credits are in NOTICE.md.') }))));
    let drawn = false, input, atStart, dnsCheck, dnsLast;
    async function tick() {
      let s;
      try { s = await get('/api/settings/system'); } catch (e) { return; }
      const g = s.github_dns || { enabled: false, servers: [], last: '' };
      if (!dnsCheck) {
        dnsCheck = h('input', { type: 'checkbox', id: 'sx-gh-dns', checked: g.enabled });
        dnsLast = h('p', { class: 'sx-note', id: 'sx-gh-dns-last' });
        dnsCheck.addEventListener('change', async () => {
          try { BF.toast((await post('/api/settings/github-dns', { enabled: dnsCheck.checked ? 1 : 0 })).message); }
          catch (e) { dnsCheck.checked = !dnsCheck.checked; fail(e); }
        });
        put(dnsBox, h('h3', { text: t('Downloads') }),
          h('div', { class: 'sx-form' }, h('label', { for: 'sx-gh-dns' }, dnsCheck, ' ', t('GitHub-only DNS'))),
          h('p', { class: 'sx-note', text: t('For consoles whose DNS is set to 127.0.0.1. When the console cannot look up a GitHub download address, BFpilot asks {servers} for that address only. Every other name, and the rest of the console, keeps using the console\'s DNS. Off by default; nanoDNS or another DNS payload works too.', { servers: g.servers.join(' / ') }) }),
          dnsLast);
      }
      dnsLast.textContent = g.last ? t('Last lookup: {m}', { m: g.last }) : '';
      const f = s.fan;
      put(temps, h('dt', { text: t('CPU') }), h('dd', { text: s.temps.cpu >= 0 ? `${s.temps.cpu} °C` : '—' }),
        ...s.temps.soc.flatMap((v, i) => [h('dt', { text: t('SoC sensor {n}', { n: i }) }), h('dd', { text: `${v} °C` })]),
        h('dt', { text: t('Fan') }), h('dd', { text: f.duty_pct >= 0 ? `${f.duty_pct}%` : '—' }));
      const guard = { off: t('Off'), guarding: t('On (kept at {n} °C)', { n: f.saved_target }), stopped: t('Stopped'),
        conflict: t('Stopped: another tool changes it'), failed: t('Stopped: {m}', { m: f.message }) }[f.guard] || f.guard;
      const status = h('dl', { class: 'sx-kv', id: 'sx-fan-status' },
        h('dt', { text: t('Current target') }), h('dd', { text: f.supported ? `${f.target} °C` : t('unavailable') }),
        h('dt', { text: t('Console default') }), h('dd', { text: f.stock ? `${f.stock} °C` : '—' }),
        h('dt', { text: t('BFpilot control') }), h('dd', { text: guard }));
      if (!drawn) {
        drawn = true;
        input = h('input', { type: 'number', min: f.min, max: f.stock || 91, value: f.saved_target || Math.max(f.min, (f.stock || 91) - 10), 'aria-label': t('Target in °C') });
        atStart = h('input', { type: 'checkbox', id: 'sx-fan-start', checked: f.apply_at_start });
        put(fanBox, h('h3', { text: t('Fan target') }), status,
          h('p', { class: 'sx-note', text: t('The fan speeds up sooner when the target is lower. Allowed: {min}–{max} °C (never above the console default). The console resets the value when games start; while this is on, BFpilot sets it again.', { min: f.min, max: f.stock || '?' }) }),
          h('div', { class: 'sx-form' }, h('label', {}, t('Target °C '), input),
            button(t('Apply'), async () => {
              if (!confirm(t('Set the fan target to {n} °C?', { n: input.value }))) return;
              try { BF.toast((await post('/api/settings/fan', { target: input.value, enabled: 1, apply_at_start: atStart.checked ? 1 : 0 })).message); tick(); } catch (e) { fail(e); }
            }, 'primary'),
            button(t('Turn off'), async () => { try { BF.toast((await post('/api/settings/fan', { enabled: 0 })).message); tick(); } catch (e) { fail(e); } }),
            button(t('Restore default'), async () => { try { BF.toast((await post('/api/settings/fan/restore')).message); tick(); } catch (e) { fail(e); } })),
          h('div', { class: 'sx-form' }, h('label', { for: 'sx-fan-start' }, atStart, ' ', t('Apply when BFpilot starts'))));
        if (!f.supported) fanBox.append(h('p', { class: 'sx-warn', text: t('The fan device is not available on this console or firmware.') }));
      } else {
        fanBox.querySelector('#sx-fan-status').replaceWith(status);
      }
    }
    await tick();
    every(2000, tick);
  }

  /* ================================================================ frame */
  let current = '';
  let host = null;
  const renderers = { payloads: renderPayloads, packages: renderPackages, storage: renderStorage, settings: renderSettings };

  async function render(name) {
    if (name !== current || !host) return;
    stopTimers();
    try {
      await renderers[name](host);
    } catch (err) {
      put(host, h('div', { class: 'sx-panel' }, h('p', { class: 'sx-warn', text: err.message || String(err) })));
    }
  }

  function focusables() {
    return Array.from(host.querySelectorAll('button:not([disabled]),input:not([disabled]),select:not([disabled]),a[href]'))
      .filter(n => n.offsetParent !== null);
  }

  window.BFSections = {
    async show(name, root) {
      host = root;
      current = name;
      put(host, h('p', { class: 'sx-empty', text: t('Loading…') }));
      await render(name);
      const first = host.querySelector('.sx-tabs [aria-selected="true"]') || focusables()[0];
      if (first) first.focus({ preventScroll: true });
    },
    hide() {
      stopTimers();
      current = '';
    },
    /* D-pad: move focus through the controls of the open section. */
    move(delta) {
      const list = focusables();
      if (!list.length) return;
      const i = list.indexOf(document.activeElement);
      const next = list[Math.max(0, Math.min(list.length - 1, i < 0 ? 0 : i + delta))];
      next.focus();
      next.scrollIntoView({ block: 'nearest' });
    },
    /* R1: press the focused control. */
    activate() {
      const a = document.activeElement;
      if (a && host && host.contains(a) && (a.tagName === 'BUTTON' || a.type === 'checkbox')) a.click();
    }
  };
})();
