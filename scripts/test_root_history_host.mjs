/** Back at the root leaves BFpilot instead of revisiting older folders. */
import assert from 'assert'
import fs from 'fs'
import path from 'path'
import { fileURLToPath } from 'url'

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), '..')
const html = fs.readFileSync(path.join(root, 'assets/files.html'), 'utf8').replace(/\r\n/g, '\n')
const take = (name) => {
  const start = html.indexOf(`    function ${name}(`)
  assert(start >= 0, name)
  const end = html.indexOf('\n    }\n', start)
  return html.slice(start, end + 7)
}

/* Model browser session history: entries before BFpilot, then its own. */
function makeHistory() {
  const entries = [{ url: 'about:home', state: null }]
  let index = 0
  const pending = []
  const win = {
    location: { get hash() { const u = entries[index].url; return u.includes('#') ? u.slice(u.indexOf('#')) : '' } },
    history: {
      get state() { return entries[index].state },
      pushState(state, _t, hash) { entries.splice(index + 1); entries.push({ url: 'bf' + hash, state }); index++ },
      replaceState(state, _t, hash) { entries[index] = { url: 'bf' + hash, state } },
      go(delta) { pending.push(delta) },
      back() { pending.push(-1) }
    }
  }
  const flush = (onPop) => {
    while (pending.length) {
      index = Math.max(0, Math.min(entries.length - 1, index + pending.shift()))
      if (entries[index].state) onPop({ state: entries[index].state })
    }
  }
  return { win, flush, current: () => entries[index] }
}

const source = ['cleanPath', 'pathHistoryChain', 'writeHistoryPath', 'seedHistoryPath', 'rewindRootHistory']
  .map(take).join('\n')
const build = new Function('window', 'state', `${source}
  return { writeHistoryPath, seedHistoryPath, rewindRootHistory }`)

const model = makeHistory()
const state = { path: '/', historyReady: false, rewindingHistory: false }
const api = build(model.win, state)
const visit = (p, mode) => {
  state.path = p
  if (mode === 'chain') api.seedHistoryPath(p)
  else api.writeHistoryPath(p, mode === 'replace')
  api.rewindRootHistory()
}
const onPop = (event) => {
  if (state.rewindingHistory) {
    state.rewindingHistory = false
    if (state.path === '/') { api.writeHistoryPath('/', true); return }
  }
  state.path = event.state.bfpilotPath
}

model.win.history.pushState(null, '', '#/') // the app's first URL
visit('/', 'chain')
visit('/data', 'push'); visit('/data/test', 'push'); visit('/data/test/deep', 'push')
visit('/', 'chain') // breadcrumb jump to the root
model.flush(onPop)
assert.equal(state.path, '/', 'root stays shown after the rewind')
assert.equal(model.current().state.bfpilotIndex, 0, 'rewind lands on the first BFpilot entry')
model.win.history.back(); model.flush(onPop)
assert.equal(model.current().url, 'about:home', 'next Back leaves BFpilot')

/* Ordinary Back inside folders still walks the folder history. */
const m2 = makeHistory(); const s2 = { path: '/', historyReady: true, rewindingHistory: false }
const a2 = build(m2.win, s2)
m2.win.history.pushState(null, '', '#/')
s2.path = '/'; a2.seedHistoryPath('/')
for (const p of ['/data', '/data/test']) { s2.path = p; a2.writeHistoryPath(p, false) }
m2.win.history.back(); m2.flush((e) => { s2.path = e.state.bfpilotPath })
assert.equal(s2.path, '/data', 'Back inside a folder returns to its parent entry')

/* "Up" opens the parent folder even when the entry before is another folder. */
{
  const m = makeHistory()
  const s = { path: '/', historyReady: false, rewindingHistory: false }
  const opened = []
  const names = ['cleanPath', 'parentPath', 'historyPath', 'pathHistoryChain', 'writeHistoryPath', 'seedHistoryPath', 'navigateParent']
  const ui = new Function('window', 'state', 'openPath', 'pathNavigationBlocked', `${names.map(take).join('\n')}
    return { writeHistoryPath, seedHistoryPath, navigateParent }`)(m.win, s, path => opened.push(path), () => false)
  const go = (path, replace) => { s.path = path; ui.writeHistoryPath(path, replace) }
  const up = () => {
    opened.length = 0
    ui.navigateParent()
    m.flush(event => { s.path = event.state.bfpilotPath })
    if (opened.length) go(opened[0], false)
    return s.path
  }
  m.win.history.pushState(null, '', '#/')
  ui.seedHistoryPath('/')
  for (const path of ['/data', '/data/homebrew']) go(path, false)
  assert.equal(up(), '/data', 'Up goes back to the parent entry')
  assert.equal(opened.length, 0, 'Up uses the existing history entry')
  go('/mnt/usb0/pkg', false) // "Show in Files" from another section
  assert.equal(up(), '/mnt/usb0', 'Up after a jump opens the parent, not the folder before')
  go('/@ntfs-image/1/vol', false); go('/@ntfs-image/1/vol/sub', false)
  go('/data', true) // closing the volume replaces the entry
  assert.equal(up(), '/', 'Up after a replaced entry opens the parent')
}

/* Refresh reloads the open folder; a path typed but not opened is Go's job. */
const refreshHandler = /el\('refresh'\)\.addEventListener\('click', \(\) => \{([^}]*)\}\);/.exec(html)
assert(refreshHandler && /\breloadFolder\(\)/.test(refreshHandler[1]) && !/\brefresh\(\)/.test(refreshHandler[1]), 'Refresh reloads the open folder')
assert(html.includes("el('go').addEventListener('click', refresh);"), 'Go opens the typed path')
assert(/function reloadFolder\(\) \{\n\s+return loadDirectory\(state\.path,/.test(take('reloadFolder')), 'reloadFolder uses the open path')

console.log('root history host checks passed')
