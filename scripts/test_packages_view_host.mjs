/** Packages: switching the view while packages are listed must draw the cards. */
import assert from 'assert'
import fs from 'fs'
import path from 'path'
import { fileURLToPath } from 'url'

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), '..')
const source = fs.readFileSync(path.join(root, 'assets/sections.js'), 'utf8').replace(/\r\n/g, '\n')
const start = source.indexOf('  async function renderPackages(root) {')
const body = source.slice(start, source.indexOf('\n  }\n', start) + 5)
assert(start > 0 && body.length > 1000, 'renderPackages found')

// The smallest page that renderPackages needs: nodes keep their children.
const node = (tag, props, ...kids) => ({ tag, ...props, kids: kids.flat().filter(Boolean), value: '', addEventListener() {}, focus() {} })
const put = (target, ...kids) => { target.kids = kids.flat().filter(Boolean); target.puts = (target.puts || 0) + 1 }
const packages = [
  { path: '/data/pkg/a.pkg', title: 'Alpha', state: 'older', size: 1 },
  { path: '/data/pkg/b.pkg', title: 'Beta', state: 'not_installed', size: 2 },
  { path: '/data/pkg/c.pkg', title: 'Gamma', state: 'same', size: 3 }
]
let answer = { scanning: true, packages, note: '', scanned_at: 0 }
let onview = null, grid = null
const errors = [], timers = []
const deps = {
  t: text => text, msg: text => text, when: String, size: String, note: text => node('p', { text }), warn: text => node('p', { warn: text }),
  empty: text => node('p', { empty: text }), badge: label => node('b', { label }), img: () => node('img'), tile: () => node('i'),
  card: (picture, title) => node('div', { card: title[0] }), row: () => node('div'), button: (label, click) => node('button', { click }),
  h: (tag, props, ...kids) => { const made = node(tag, props, ...kids); if (props && props.class === 'sx-cards') grid = made; return made },
  frame: (title, views, view, pick) => { onview = pick; return { page: node('div'), pane: node('div'), nav: { querySelector: () => ({ textContent: view }) }, select() {}, count() {} } },
  paneParts: pane => { const scroll = node('div'); put(pane, scroll); return scroll }, put,
  viewAlive: () => () => true, later: (ms, run) => timers.push(run), fail: e => errors.push(e), get: async () => answer, post: async () => ({}),
  BF: { toast: text => errors.push(new Error(text)), installPaths() {}, openInFiles() {} }, confirm: () => true, pk: { view: 'all' }
}
const settle = () => new Promise(done => setTimeout(done, 5))
const cards = () => grid.kids.map(kid => kid.card).filter(Boolean)

await new Function(...Object.keys(deps), body + '\nreturn renderPackages')(...Object.values(deps))(node('div'))
await settle()
assert.deepEqual(cards(), ['Alpha', 'Beta', 'Gamma'], 'the first view lists every package')

// Views change while the packages are already known.
for (const [view, expected] of [['update', ['Alpha']], ['not_installed', ['Beta']], ['same', ['Gamma']], ['all', ['Alpha', 'Beta', 'Gamma']]]) {
  onview(view)
  assert.deepEqual(cards(), expected, `view ${view} lists its packages`)
}

// A repeated answer with the same packages keeps the cards, so the controller keeps its place.
const before = grid.puts
timers.pop()()
await settle()
assert.equal(grid.puts, before, 'unchanged packages are not drawn again during a scan')
answer = { ...answer, scanning: false, packages: packages.slice(1) }
timers.pop()()
await settle()
assert.deepEqual(cards(), ['Beta', 'Gamma'], 'a changed list is drawn')
assert.deepEqual(errors, [], 'no errors')
console.log('packages view host checks passed')
