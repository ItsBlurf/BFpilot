// Host checks for the translations in assets/files.html.
// Run: node scripts/test_i18n_host.mjs
import { readdirSync, readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const html = readFileSync(join(root, 'assets', 'files.html'), 'utf8').replace(/\r/g, '');
const LANGS = ['de', 'fr', 'it'];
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

// run the real translateMessage() from the page
const engine = html.slice(html.indexOf('function T(s)'), html.indexOf('/* Which dictionary key does this value stand for?'));
const translator = (lang) => new Function('CUR_LANG', 'I18N', 'SERVER_TEXT', engine + '; return translateMessage;')(lang, I18N, SERVER_TEXT);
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
expectText('it', 'source changed during copy: /data/$& {a}', 'Origine modificata durante la copia: /data/$& {a}');

// coverage: every literal message the C sources hand to the UI has a translation
const C_STRING = '"(?:[^"\\\\]|\\\\.)*"';
const MESSAGE_CALLS = [
  `(?:serve_error|websrv_send_error_json)\\(\\s*[^,;]+,\\s*\\d+,\\s*(${C_STRING})`,
  `job_end\\(\\s*-1,\\s*(${C_STRING})`,
  `(?:job_set_error|job_set_current)\\(\\s*(${C_STRING})`,
  `write_status\\(\\s*"[a-z_]+",\\s*[^,"]+,\\s*(${C_STRING})`,
  `\\berror = (?:std::string\\()?(${C_STRING})`
];
const sourceDir = join(root, 'src');
let covered = 0;
for (const name of readdirSync(sourceDir).filter((file) => /\.(?:c|cpp|inc)$/.test(file))) {
  const text = readFileSync(join(sourceDir, name), 'utf8');
  for (const call of MESSAGE_CALLS) {
    for (const match of text.matchAll(new RegExp(call, 'g'))) {
      let message = JSON.parse(match[1]).replace('%s(%s)', 'write(%s)').replace(/%l{0,2}[udx]/g, '7').replace(/%[0-9.]*s/g, '/data/x');
      if (/[ (]$/.test(message)) message += '/data/x';
      if (!/[A-Za-z]{3}/.test(message)) continue;
      covered++;
      for (const lang of LANGS) {
        if (translate[lang](message) === message) fail(`${lang}: untranslated server message ${JSON.stringify(message)} (${name})`);
      }
    }
  }
}
if (covered < 200) fail(`only ${covered} server messages found in src/, the scan is broken`);

// --- coverage: every text the code passes to formatText()/toast() is translated ------
const code = html.slice(0, start) + html.slice(serverEnd);
for (const match of code.matchAll(/(?:formatText|toast)\(\s*('(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*")/g)) {
  const text = new Function(`return ${match[1]};`)();
  if (/[A-Za-z]{3}/.test(text) && !I18N[text]) fail(`untranslated code text ${JSON.stringify(text)}`);
}

// --- coverage: static page texts -----------------------------------------------------
const NOT_TRANSLATED = new Set(['BFpilot', 'Deutsch', 'English', 'Français', 'Italiano', 'SMB2', 'SMB3']);
const bodyStart = html.indexOf('<header class="top">');
const body = html.slice(bodyStart, html.indexOf('<script>', bodyStart));
const decode = (text) => text.replace(/&amp;/g, '&').replace(/\s+/g, ' ').trim();
for (const match of body.matchAll(/>([^<>{}]*[A-Za-z][^<>{}]*)</g)) {
  const text = decode(match[1]);
  if (text && !NOT_TRANSLATED.has(text) && /[A-Za-z]{3}/.test(text) && !I18N[text]) fail(`untranslated page text ${JSON.stringify(text)}`);
}
for (const match of body.matchAll(/(?:title|placeholder|aria-label)="([^"]+)"/g)) {
  const text = decode(match[1]);
  if (!NOT_TRANSLATED.has(text) && /[A-Za-z]{3}/.test(text) && !I18N[text]) fail(`untranslated attribute ${JSON.stringify(text)}`);
}

// --- engine pieces that must stay in place -------------------------------------------
for (const needle of ['function applyI18n(', 'function managedSource(', 'function translateMessage(',
  'function setLang(', "let CUR_LANG = readSavedLang() || 'en';"]) {
  if (!html.includes(needle)) fail(`missing ${needle}`);
}

if (failures.length) {
  console.error(`i18n host checks FAILED (${failures.length}):`);
  for (const message of failures) console.error('  ' + message);
  process.exit(1);
}
console.log(`i18n host checks passed (${Object.keys(I18N).length} entries, ${Object.keys(SERVER_TEXT).length} server messages, ${LANGS.join('/')})`);
