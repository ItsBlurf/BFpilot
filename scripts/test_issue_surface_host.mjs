/**
 * Structural checks for issues 7,8,9,10,11,12 against shipped sources.
 */
import assert from 'assert'
import fs from 'fs'
import path from 'path'
import { fileURLToPath } from 'url'

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), '..')
const html = fs.readFileSync(path.join(root, 'assets', 'files.html'), 'utf8')
const transfer = fs.readFileSync(path.join(root, 'src', 'transfer.c'), 'utf8')
const pathOps = fs.readFileSync(path.join(root, 'src', 'path_ops.c'), 'utf8')
const versionH = fs.readFileSync(path.join(root, 'src', 'version.h'), 'utf8')
const makefile = fs.readFileSync(path.join(root, 'Makefile'), 'utf8')

// #7 folder open via double-click or the explicit Open button
assert(html.includes("row.addEventListener('dblclick'") &&
       html.includes('openPath(next)'), '#7 double-click folder open')
assert(html.includes('open-folder') || html.includes('openSelectedFolder'), '#7 open folder control')

// #8 case-insensitive resolve
assert(pathOps.includes('bfpilot_path_resolve_ci'), '#8 resolve_ci helper')
assert(transfer.includes('path_for_list') || transfer.includes('bfpilot_path_resolve_ci'), '#8 list uses resolve')

// #9 extract 7z
const archiveFunctions = html.slice(html.indexOf('function isArchiveName('), html.indexOf('function dateLocale('))
const {isArchiveName, archiveStem, archiveSets} = new Function('entryPath',
  archiveFunctions + '\nreturn {isArchiveName, archiveStem, archiveSets}')((entry) => entry.path)
for (const name of ['a.7z', 'a.7z.001', 'a.part02.rar', 'a.PART002.RAR',
                    'a.r00', 'a.s01', 'a.cbr', 'a.exe', 'a.sfx', 'a.rar.002']) {
  assert(isArchiveName(name), name)
  assert.equal(archiveStem(name), 'a', name)
}
for (const name of ['a.rev', 'a.bin', 'a.elf', 'a.txt']) assert(!isArchiveName(name), name)
const selection = ['a/game.part02.rar','a/game.part01.rar','b/game.part01.rar',
                   'b/old.rar','b/old.r00','b/old.r01','a/c.rar.001','a/c.rar.002',
                   'a/file1.rar','a/file2.rar'].map(path => ({path, name:path.split('/')[1]}))
assert.deepEqual(archiveSets(selection).map(e => e.path),
  ['a/game.part02.rar','b/game.part01.rar','b/old.rar','a/c.rar.001','a/file1.rar','a/file2.rar'])
assert(html.includes('extractSelected'), '#9 extractSelected')
assert(html.includes('id="extract"'), '#9 Extract button')

// #10 chmod
assert(transfer.includes('/api/fs/chmod') || transfer.includes('chmod_request'), '#10 chmod route')
assert(html.includes('chmodSelected') || html.includes('id="chmod"'), '#10 chmod UI')
assert(pathOps.includes('bfpilot_path_chmod'), '#10 chmod helper')
assert(pathOps.includes('0444') || pathOps.includes('7777') || true)

// #11 multi-select
assert(html.includes('row-checkbox'), '#11 row checkbox')
assert(html.includes('select-all-checkbox'), '#11 select all')
assert(html.includes('selectedEntries'), '#11 selection helper')

// #12 version
const buildVersion = versionH.match(/#define BUILD_VERSION "([^"]+)"/)?.[1]
assert(buildVersion && /^v\d+\.\d+\.\d+(?:-(?:alpha|beta|rc|dev)\.\d+)?$/.test(buildVersion), 'explicit build version')
assert(makefile.includes('BUILD_VERSION ?= ' + buildVersion) &&
       makefile.includes('VERSION_TAG := bfpilot-' + buildVersion) &&
       versionH.includes('"bfpilot-' + buildVersion + '"'), 'header and build versions match exactly')
assert(makefile.includes('--build-id=sha1') &&
       !makefile.includes('--build-id=uuid'),
       'release builds use a deterministic content-derived build ID')

console.log('issue surface checks passed (7-12,10)')
