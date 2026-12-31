// Adapted from strongt1me’s BFpilot translation tests (PR #24, MIT).
// Run: node scripts/test_i18n_host.mjs
import { readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const html = readFileSync(join(root, 'assets', 'languages.js'), 'utf8').replace(/\r/g, '');
const LANGS = ['de', 'fr', 'it', 'ar', 'fa'];
const failures = [];
const fail = (message) => failures.push(message);

// --- dictionary ---------------------------------------------------------------
const start = html.indexOf('const I18N = {');
const end = html.indexOf('\n    };', start) + 7;
if (start < 0 || end < 7) throw new Error('I18N dictionary not found');
const source = html.slice(start + 'const I18N = '.length, end - 1);

const seen = new Map();
for (const match of source.matchAll(/^\s*("(?:[^"\\]|\\.)*")\s*:/gm)) {
  seen.set(match[1], (seen.get(match[1]) || 0) + 1);
}
for (const [key, count] of seen) if (count > 1) fail(`duplicate key ${key} (${count}x)`);

const I18N = new Function(`return (${source});`)();
const placeholders = (text) => (text.match(/\{[A-Za-z0-9_]+\}/g) || []).sort().join(',');
const lineBreaks = (text) => (text.match(/\n/g) || []).length;
for (const [key, entry] of Object.entries(I18N)) {
  for (const lang of LANGS) {
    const value = entry[lang];
    if (typeof value !== 'string' || !value.trim()) { fail(`${lang}: empty translation for ${JSON.stringify(key)}`); continue; }
    if (placeholders(value) !== placeholders(key)) fail(`${lang}: placeholders differ in ${JSON.stringify(key)}`);
    if (lineBreaks(value) !== lineBreaks(key)) fail(`${lang}: line breaks differ in ${JSON.stringify(key)}`);
    // fragments are concatenated: a space at the edge of the source must survive
    if (/^\s/.test(key) && !/^\s/.test(value)) fail(`${lang}: leading space lost in ${JSON.stringify(key)}`);
    if (/\s$/.test(key) && !/\s$/.test(value)) fail(`${lang}: trailing space lost in ${JSON.stringify(key)}`);
  }
}

// --- messages of the PS5 side ---------------------------------------------------------
const serverStart = html.indexOf('const SERVER_TEXT = {');
const serverEnd = html.indexOf('\n    };', serverStart) + 7;
if (serverStart < 0) throw new Error('SERVER_TEXT dictionary not found');
const serverSource = html.slice(serverStart + 'const SERVER_TEXT = '.length, serverEnd - 1);
const SERVER_TEXT = new Function(`return (${serverSource});`)();
const serverSeen = new Set();
for (const match of serverSource.matchAll(/^\s*("(?:[^"\\]|\\.)*")\s*:/gm)) {
  if (serverSeen.has(match[1])) fail(`duplicate server message ${match[1]}`);
  serverSeen.add(match[1]);
}
for (const [key, entry] of Object.entries(SERVER_TEXT)) {
  for (const lang of LANGS) {
    if (typeof entry[lang] !== 'string' || !entry[lang].trim()) fail(`${lang}: empty server message ${JSON.stringify(key)}`);
    else if (placeholders(entry[lang]) !== placeholders(key)) fail(`${lang}: placeholders differ in ${JSON.stringify(key)}`);
  }
}

// Check the producer too. Several compound warnings were absent from the
// dictionaries even though all entries already in them translated correctly.
for (const file of ['autoload.c', 'https_fetch.c', 'ntfs_routes.c', 'packages.c', 'payloads.c',
                    'pkg_install.c', 'settings_system.c', 'transfer.c']) {
  const body = readFileSync(join(root, 'src', file), 'utf8');
  for (const [, text] of body.matchAll(/"([A-Za-z][^"\\%\r\n]*; [^"\\%\r\n]+)"/g)) {
    if (!SERVER_TEXT[text] && !I18N[text]) fail(file + ': missing warning ' + JSON.stringify(text));
  }
}

// Test the runtime export with real messages, including paths containing $ and braces.
const browser = {};
new Function('window', html)(browser);
const translator = lang => text => browser.BFTranslate(lang, text, true);
const translate = Object.fromEntries(['en', ...LANGS].map((lang) => [lang, translator(lang)]));
const expectText = (lang, text, want) => {
  const got = translate[lang](text);
  if (got !== want) fail(`${lang}: ${JSON.stringify(text)} -> ${JSON.stringify(got)}, expected ${JSON.stringify(want)}`);
};
expectText('en', 'mkdir: Permission denied', 'mkdir: Permission denied');
expectText('de', 'mkdir: Permission denied', 'Ordner erstellen: Zugriff verweigert');
expectText('de', 'write(/data/a (1): b.bin): No space left on device', 'Schreiben von /data/a (1): b.bin: Kein Speicherplatz mehr frei');
expectText('de', 'archive merge failed: Permission denied at /data/x; inspect retained staging and merge receipt',
  'Zusammenführen fehlgeschlagen: Zugriff verweigert (/data/x). Zwischenordner und Protokoll bleiben zur Prüfung erhalten.');
expectText('fr', 'not enough free space for upload: need 10 bytes, available 5 bytes',
  'Espace libre insuffisant pour le téléversement : 10 octets nécessaires, 5 octets disponibles');
for (const lang of LANGS) for (const raw of ['/data/homebrew/failed', 'game.pkg', 'HTTP 500', '', '/data/$& {a}/x: y']) expectText(lang, raw, raw);
expectText('de', 'Fan target set to 70 C', 'Lüfterziel auf 70 °C gesetzt');
expectText('de', 'Not enough free space: 1.5 GB more needed, 2.0 GB free', 'Nicht genug freier Platz: 1.5 GB fehlen, 2.0 GB frei');
expectText('de', 'Network error: no such name', 'Netzwerkfehler: Name nicht gefunden');
expectText('de', 'FTP move could not be confirmed. Check both locations before retrying.', 'Verschieben über FTP nicht bestätigt. Vor dem nächsten Versuch beide Orte prüfen.');
expectText('fr', 'FTP move could not be confirmed. Check both locations before retrying.', 'Déplacement FTP non confirmé. Vérifiez les deux emplacements avant de réessayer.');
expectText('it', 'file is locked by the server', 'Il server ha bloccato il file');
expectText('it', 'source changed during copy: /data/$& {a}', 'Origine modificata durante la copia: /data/$& {a}');

// Exercise every server pattern through the browser's translator. Paths
// can contain literal braces, dollar signs and non-ASCII characters.
for (const [key, entry] of Object.entries(SERVER_TEXT)) {
  if (!key.includes('{')) continue;
  const fill = (text) => text.replace(/\{([a-z]+)\}/g, (_, k) =>
    k === 'path' || k === 'abs' ? '/data/ملف $& {test}' : 'sample-' + k);
  for (const lang of LANGS) {
    const got = translate[lang](fill(key)).replace(/[\u2066\u2069]/g, '');
    const want = fill(entry[lang]);
    if (got !== want) fail(lang + ' runtime mismatch: ' + key + ' -> ' + got);
  }
}

// All labels in the initial template, Files and lazily loaded sections.
const page = readFileSync(join(root, 'assets', 'files.html'), 'utf8');
const code = page + readFileSync(join(root, 'assets', 'sections.js'), 'utf8');
const NOT_TRANSLATED = new Set(['BFpilot', 'SMB2', 'SMB3', 'GitHub', 'CPU', 'NTFS: ']);
for (const match of code.matchAll(/(?:formatText|\bt)\(\s*('(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*")/g)) {
  const text = new Function(`return ${match[1]};`)();
  if (/[A-Za-z]{3}/.test(text) && !NOT_TRANSLATED.has(text) && !I18N[text] && !SERVER_TEXT[text]) fail(`untranslated code text ${JSON.stringify(text)}`);
}

// --- coverage: static page texts -----------------------------------------------------
const bodyStart = page.indexOf('<header class="top">');
const body = page.slice(bodyStart, page.indexOf('<script>', bodyStart));
const decode = (text) => text.replace(/&amp;/g, '&').replace(/\s+/g, ' ').trim();
for (const match of body.matchAll(/>([^<>{}]*[A-Za-z][^<>{}]*)</g)) {
  const text = decode(match[1]);
  if (text && /[A-Za-z]{3}/.test(text) && !NOT_TRANSLATED.has(text) && !I18N[text] && !SERVER_TEXT[text]) fail(`untranslated page text ${JSON.stringify(text)}`);
}
for (const match of body.matchAll(/(?:title|placeholder|aria-label)="([^"]+)"/g)) {
  const text = decode(match[1]);
  if (/[A-Za-z]{3}/.test(text) && !NOT_TRANSLATED.has(text) && !I18N[text] && !SERVER_TEXT[text]) fail(`untranslated attribute ${JSON.stringify(text)}`);
}

if (failures.length) {
  console.error(`i18n host checks FAILED (${failures.length}):`);
  for (const message of failures) console.error('  ' + message);
  process.exit(1);
}
console.log(`i18n host checks passed (${Object.keys(I18N).length} entries, ${Object.keys(SERVER_TEXT).length} server messages, ${LANGS.join('/')})`);
