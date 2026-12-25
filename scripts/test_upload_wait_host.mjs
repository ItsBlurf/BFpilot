// The page keeps waiting for a large upload while the console says it is still being stored.
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
const page = readFileSync(new URL('../assets/files.html', import.meta.url), 'utf8')
const source = /async function recoverUpload\([\s\S]*?\n    }\n/.exec(page.replace(/\r\n/g, '\n'))[0]
async function run(answer, abort = () => false) {
  let now = 0
  const state = { get uploadAbort() { return abort(now) } }
  const wait = (fn, ms) => { if (ms === 400) { now += ms; queueMicrotask(fn) } return 0 }
  const read = async () => { const r = answer(now); if (!r) throw new Error('offline'); return { uploadId: 'a', size: 5, ...r } }
  const recover = new Function('state', 'readUploadReceipt', 'setTimeout', 'clearTimeout', 'Date', 'AbortController',
    source + 'return recoverUpload')(state, read, wait, () => {}, { now: () => now }, undefined)
  return [(await recover('a', 5)).state, now]
}
const pendingUntil = (ms, then) => now => ({ state: now < ms ? 'pending' : then })
assert.equal((await run(pendingUntil(90000, 'complete')))[0], 'complete')
assert.equal((await run(pendingUntil(31000, 'failed')))[0], 'failed')
let [result, waited] = await run(() => ({ state: 'pending' }))
assert.equal(result, 'unconfirmed'); assert(waited >= 300000 && waited < 301000)
;[result, waited] = await run(() => null)
assert.equal(result, 'unconfirmed'); assert(waited < 13000)
;[result, waited] = await run(() => ({ state: 'pending' }), now => now > 5000)
assert.equal(result, 'unconfirmed'); assert(waited < 18000)
console.log('upload wait checks passed')
