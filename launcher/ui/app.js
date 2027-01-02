// The launcher's screens. The Rust side is reached through window.__TAURI__ (tauri.conf.json withGlobalTauri).
const T = window.__TAURI__ || null;
const invoke = T ? T.core.invoke : null;
const $ = (id) => document.getElementById(id);
// Linux (decision 0071): DLSS upscaling and FSR with its frame generation work there too (decision 0073); what is
// still Windows only is marked .win-only (style.css). Shortcut, saves and folder words follow the system. Nothing
// changes on Windows.
// The system comes from the Rust side (main.rs, window.__YW4_OS = the system it was built for): a Linux launcher is
// on Linux. The user agent is only a fallback for the screens opened in a plain browser (npm run dev): on a Steam
// Deck the 1.6.0 launcher's user agent had no "Linux" in it, so it took itself for Windows and kept naming folders
// "...\YW4 Recomp" (issue #22).
const DETECTED_LINUX = window.__YW4_OS ? window.__YW4_OS === 'linux'
  : /Linux/.test(navigator.userAgent) && !/Windows|Android/.test(navigator.userAgent);
// The player's override (Options, Install to: "Override"), kept in this launcher's own storage: 'linux' or
// 'windows', none = the detected system (owner, 2026-11-21: a way out should the detection ever be wrong)
const OS_KEY = 'yw4-os-override';
function storedOs() {
  try { const v = localStorage.getItem(OS_KEY); return v === 'linux' || v === 'windows' ? v : null; } catch (e) { return null; }
}
let LINUX = storedOs() ? storedOs() === 'linux' : DETECTED_LINUX;
let SAVES_PLACE = 'AppData';
// the words and looks that follow the system: at start, and again when the override changes
function applyOs() {
  document.documentElement.classList.toggle('os-linux', LINUX);
  SAVES_PLACE = LINUX ? 'your home folder' : 'AppData';
  document.querySelectorAll('.saves-place').forEach((b) => { b.textContent = LINUX ? 'In your home folder' : 'In AppData'; });
  const menu = LINUX ? 'App menu entry' : 'Start menu entry';
  document.querySelectorAll('.startmenu-name').forEach((b) => { b.textContent = menu; });
  $('set-startmenu').setAttribute('aria-label', menu);
}
applyOs();
// the slideshow counts what's left: only at start (a later switch to Windows shows them again after a restart)
if (LINUX) document.querySelectorAll('#hero .slide.win-only').forEach((img) => img.remove());
// the focus ring only after keyboard use (style.css body.pointer): a click hides it, a key brings it back. It starts
// hidden: a popup open at start (the welcome) focuses its first control, which drew a box round its checkbox before
// anything was pressed (owner, 2026-11-19)
document.body.classList.add('pointer');
document.addEventListener('pointerdown', () => document.body.classList.add('pointer'), true);
// only keys that move or press a control: Shift, Ctrl, Alt and letters must not draw a ring (owner, 2026-12-13)
const NAV_KEYS = new Set(['Tab', 'ArrowUp', 'ArrowDown', 'ArrowLeft', 'ArrowRight', 'Enter', ' ', 'Home', 'End']);
document.addEventListener('keydown', (e) => {
  if (NAV_KEYS.has(e.key)) document.body.classList.remove('pointer');
}, true);

// ---- screens: one shown at a time; the setup ones light up their step in the top bar
const STEPS = ['files', 'check', 'options', 'build', 'play'];

// A build in progress keeps its page: no other page opens until it ends or Cancel stops it, and the top bar's Help and
// Settings are off meanwhile. A player who opened Settings during an update and pressed Back found no way back to the
// build's progress (2026-11-20).
let buildRunning = false;
function setBuildRunning(on) {
  buildRunning = on;
  for (const [id, name] of [['help-btn', 'Help'], ['top-settings', 'Settings']]) {
    $(id).disabled = on;
    $(id).title = on ? `${name} opens when the build ends` : name;
  }
}

function show(name) {
  if (buildRunning && name !== 'build') return;
  for (const s of document.querySelectorAll('.screen')) s.hidden = s.dataset.screen !== name;
  const step = STEPS.indexOf(name);
  $('steps-bar').hidden = step < 0;
  document.querySelectorAll('#steps-bar li').forEach((li, i) => {
    li.className = i < step ? 'done' : i === step ? 'now' : '';
  });
}
document.querySelectorAll('[data-go]').forEach((b) => b.addEventListener('click', () => show(b.dataset.go)));

// ---- top bar (the launcher's own title bar: Windows' is off), status bar
$('github').addEventListener('click', () => invoke && invoke('open_project_page'));

// Help (the top bar's ?): from any screen; Back returns to it. A build keeps running underneath.
let helpFrom = 'home';
const currentScreen = () => (document.querySelector('.screen:not([hidden])') || {}).dataset?.screen || 'home';
$('help-btn').addEventListener('click', async () => {
  if (currentScreen() === 'help') return;
  helpFrom = currentScreen();
  show('help');
  $('help-logs').disabled = !(typeof inst !== 'undefined' && inst);  // the logs live in the game folder
  let lic = false;
  try { lic = invoke ? await invoke('licences_folder', { open: false }) : false; } catch (e) { /* none */ }
  $('help-licences').hidden = !lic;  // a launcher built from the repo has none next to it
});
$('help-back').addEventListener('click', () => show(helpFrom));
$('help-logs').addEventListener('click', () => invoke('open_folder', { install: inst.install, which: 'logs', saves: inst.saves }));
$('help-licences').addEventListener('click', () => invoke('licences_folder', { open: true }));
document.querySelectorAll('[data-link]').forEach((b) => b.addEventListener('click', () => invoke('open_link', { which: b.dataset.link })));
// the top bar's gear: the Settings page; before a build its short form (showSettingsLite: theme, updates, support).
// It was disabled until a build, so a launcher that couldn't build never reached Check now (owner, 2026-11-19).
$('top-settings').addEventListener('click', () => showSettings());
function syncSettingsButton() {  // inst is the built install's state, null before a build
  const gear = $('top-settings');
  gear.disabled = buildRunning;
  gear.title = buildRunning ? 'Settings opens when the build ends' : 'Settings';
}
// Locate an installed game (a folder built earlier, or moved): the folder picker, the folder checked and kept as this
// launcher's install (locate_installed_game), then its Ready screen. Any button with data-locate does this.
async function locateGame() {
  let found;
  try { found = await invoke('locate_installed_game', {}); } catch (e) {
    if (!/No folder chosen/.test(String(e))) popup('No game found there', String(e));
    return;
  }
  inst = found;
  syncSettingsButton();
  showReady();
}
document.querySelectorAll('[data-locate]').forEach((b) => b.addEventListener('click', locateGame));

if (T && T.window) {
  const win = T.window.getCurrentWindow();
  $('win-min').addEventListener('click', () => win.minimize());
  $('win-close').addEventListener('click', () => win.close());
  // no maximise (owner, 2026-11-05: the launcher never fills the screen; tauri.conf.json caps its size too)
}
(async () => {
  if (!invoke) return;
  try { $('launcher-version').textContent = 'Launcher ' + await invoke('launcher_version'); } catch (e) { console.error(e); }
})();

// ---- placeholder for what isn't built yet
const soon = $('soon');
$('soon-ok').addEventListener('click', () => soon.close());
// the small message popup: a title and one line
function popup(title, text) {
  soon.querySelector('h2').textContent = title;
  soon.querySelector('p').textContent = text;
  soon.showModal();
}

// ---- Home
$('start').addEventListener('click', () => show('files'));

// the hero: a slide every 6 s with its feature line; dots pick one; hovering pauses; no auto-play when Windows
// asks for less motion
(() => {
  const slides = [...document.querySelectorAll('#hero .slide')];
  const dots = slides.map((s, i) => {
    const b = document.createElement('button');
    b.type = 'button';
    b.setAttribute('aria-label', s.dataset.caption);
    b.addEventListener('click', () => go(i));
    return b;
  });
  $('hero-dots').append(...dots);
  let now = 0;
  function go(i) {
    now = (i + slides.length) % slides.length;
    slides.forEach((s, k) => s.classList.toggle('on', k === now));
    dots.forEach((d, k) => d.setAttribute('aria-current', String(k === now)));
    $('hero-cap').textContent = slides[now].dataset.caption;
  }
  go(0);
  if (matchMedia('(prefers-reduced-motion: reduce)').matches) return;
  let paused = false;
  $('hero').addEventListener('mouseenter', () => { paused = true; });
  $('hero').addEventListener('mouseleave', () => { paused = false; });
  setInterval(() => { if (!paused && !$('hero').closest('.screen').hidden) go(now + 1); }, 6000);
})();

// ---- 1 · Game files
// What each kind of dump needs: required fields first. `pick`: what the picker chooses.
const FIELDS = {
  files: [
    { id: 'base', label: 'Base game', note: 'NSP or XCI, any version', pick: 'file', required: true },
    { id: 'update', label: 'Update 2.2.0', note: "NSP · not needed if your XCI has it", pick: 'nsp' },
    { id: 'keys', label: 'Keys folder', note: 'Holds prod.keys', pick: 'folder', required: true },
    { id: 'dlc', label: 'DLC folder', note: 'Optional', pick: 'folder' },
  ],
  folders: [
    { id: 'exefs', label: 'ExeFS folder', note: 'Has main and sdk', pick: 'folder', required: true },
    { id: 'romfs', label: 'RomFS folder', note: 'Update applied', pick: 'folder', required: true },
    { id: 'dlc', label: 'DLC folder', note: 'Optional', pick: 'folder' },
    { id: 'keys', label: 'Keys folder', note: 'Optional · for the 4++ Upgrade Pack', pick: 'folder' },
  ],
};
const NOTES = {
  files: 'An NSP also needs title.keys in the keys folder.',
  folders: 'These folders are copied, not changed.',
};
const chosen = { files: {}, folders: {} };  // what the player picked, per mode (kept when switching back and forth)
let mode = 'files';
let rebuildFlow = false;  // these steps were opened by Settings' Rebuild, for an install that already has a game
$('files-back').addEventListener('click', () => { if (rebuildFlow) showSettings(); else show('home'); });
// A rebuild of an install with all its game files: a third choice on Game files, chosen first. With it the originals
// aren't needed and the build skips unpacking; with another, the usual fields, and the build extracts or copies again.
let foundFiles = false, useFound = true, freshFiles = false;
let foundFrom = null;  // using them for a build in another folder: that folder has none, so they're copied from here
const usingFound = () => rebuildFlow && foundFiles && useFound;
function renderFound() {
  $('mode-found').hidden = !(rebuildFlow && foundFiles);
  document.querySelectorAll('.mode').forEach((m) => m.setAttribute('aria-checked',
    String(m.dataset.mode === 'found' ? usingFound() : !usingFound() && m.dataset.mode === mode)));
  $('fields').hidden = usingFound();
  $('found-note').hidden = !usingFound();
  updateCheck();
}

function renderFields() {
  const box = $('fields');
  box.textContent = '';
  for (const f of FIELDS[mode]) {
    const row = document.createElement('div');
    row.className = 'field';
    const label = document.createElement('label');
    label.htmlFor = 'f-' + f.id;
    label.innerHTML = '<b></b><small></small>';
    label.querySelector('b').textContent = f.label;
    label.querySelector('small').textContent = f.note;
    const input = document.createElement('input');
    input.id = 'f-' + f.id;
    input.readOnly = true;
    input.value = chosen[mode][f.id] || '';
    input.placeholder = f.required ? 'Not chosen' : 'None';
    const browse = document.createElement('button');
    browse.type = 'button';
    browse.className = 'btn';
    browse.textContent = 'Browse';
    browse.addEventListener('click', () => pick(f));
    row.append(label, input, browse);
    box.append(row);
  }
  $('files-note').textContent = NOTES[mode];
  updateCheck();
}

async function pick(f) {
  if (!T || !T.dialog) return;
  const opts = { title: f.label, multiple: false, directory: f.pick === 'folder' };
  if (f.pick === 'file') opts.filters = [{ name: 'NSP or XCI', extensions: ['nsp', 'xci'] }];
  if (f.pick === 'nsp') opts.filters = [{ name: 'NSP', extensions: ['nsp'] }];
  const path = await T.dialog.open(opts);
  if (typeof path === 'string' && path) {
    chosen[mode][f.id] = path;
    renderFields();
  }
}

// "Check my files": a dashed slot with "N left" until the required rows are chosen, then the gold button with an
// arrow. The note says what's missing; clicking early marks the missing rows.
const ARROW = '<svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.8" ' +
  'stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M5 12h14M13 6l6 6-6 6"/></svg>';
const missingFields = () => (usingFound() ? [] : FIELDS[mode].filter((f) => f.required && !chosen[mode][f.id]));

function updateCheck() {
  const missing = missingFields();
  const btn = $('check');
  btn.classList.toggle('not-ready', missing.length > 0);
  btn.innerHTML = 'Check my files ' + (missing.length
    ? '<span class="left-badge">' + missing.length + ' left</span>'
    : ARROW);
  btn.setAttribute('aria-label', missing.length ? `Check my files (${missing.length} left)` : 'Check my files');
  $('files-note').textContent = missing.length
    ? 'Choose the ' + missing.map((f) => f.label.toLowerCase()).join(' and the ') + '.'
    : usingFound() ? '' : NOTES[mode];
}

function markMissing() {
  const ids = new Set(missingFields().map((f) => 'f-' + f.id));
  document.querySelectorAll('#fields .field').forEach((row) => {
    row.classList.toggle('missing', ids.has(row.querySelector('input').id));
  });
}

document.querySelectorAll('.mode').forEach((b) => b.addEventListener('click', () => {
  useFound = b.dataset.mode === 'found';
  if (!useFound) mode = b.dataset.mode;  // "mode" stays NSP or folders: what the install's paths are
  renderFields();
  renderFound();
}));
$('check').addEventListener('click', () => {
  if (missingFields().length) { markMissing(); return; }
  show('check');
  runCheck();
});

// ---- 2 · Check: the quick checks (Rust: check.rs); the exact version check runs as the build's first step
const MARKS = {
  ok: '<path d="M5 12.5l4.5 4.5L19 7"/>',
  warn: '<path d="M12 7v6M12 17v.01"/>',
  bad: '<path d="M7 7l10 10M17 7L7 17"/>',
};
let checkBad = 0;

function resultRow(state, label, detail) {
  const li = document.createElement('li');
  const mark = document.createElement('span');
  mark.className = 'mark ' + state;
  if (MARKS[state]) {
    mark.innerHTML = '<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="3" ' +
      'stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">' + MARKS[state] + '</svg>';
  }
  const b = document.createElement('b');
  b.textContent = label;
  const d = document.createElement('span');
  d.className = 'detail';
  d.textContent = detail;
  li.append(mark, b, d);
  return li;
}

function setContinue(bad) {
  checkBad = bad;
  const btn = $('continue');
  btn.classList.toggle('not-ready', bad > 0);
  btn.innerHTML = 'Continue ' + (bad ? `<span class="left-badge">${bad} to fix</span>` : ARROW);
}

async function runCheck() {
  const list = $('results');
  list.textContent = '';
  const labels = mode === 'files' ? ['Base game', 'Update', 'Keys', 'DLC', 'Version'] : ['ExeFS', 'RomFS', 'DLC', 'Version'];
  for (const l of labels) list.append(resultRow('wait', l, 'Checking…'));
  $('check-title').textContent = 'Checking your files…';
  $('check-lead').textContent = 'A few seconds. Nothing is changed.';
  $('check-note').textContent = '';
  setContinue(1);
  let rows = [];
  try {
    rows = usingFound()
      ? [{ label: 'Game files', state: 'ok', detail: 'From your last build, the exact size of 2.2.0' },
        { label: 'Version', state: 'ok', detail: "Checked exactly while building (the game code's hash)" }]
      : await invoke('check_game', { req: { mode, paths: chosen[mode] } });
  } catch (e) {
    rows = [{ label: 'Check', state: 'bad', detail: String(e) }];
  }
  list.textContent = '';
  for (const r of rows) list.append(resultRow(r.state, r.label, r.detail));
  const bad = rows.filter((r) => r.state === 'bad').length;
  $('check-title').textContent = bad ? 'Something needs fixing' : 'All set';
  $('check-lead').textContent = bad ? 'Go back and fix the rows marked with a cross.' : 'Your files are ready to build.';
  $('check-note').textContent = bad ? '' : 'Takes about 10–15 minutes.';
  setContinue(bad);
}

$('continue').addEventListener('click', () => {
  if (checkBad) return;
  optionsFromPlay = false;
  show('options');
  loadOptions();
});

// ---- 3 · Options: downloads (by the graphics card), where the game goes, saves, shortcuts
const GB = 1024 ** 3;
const RECLAIM_MIN_BYTES = 0.05 * GB;  // under ~50 MB left to free: treat as already freed
// the folder offered first: C:\Games\YW4 Recomp, or on Linux ~/Games/YW4 Recomp once the home folder is known
let homeDir = null;
const defaultInstall = () => LINUX ? (homeDir ? homeDir.replace(/\/$/, '') + '/Games/YW4 Recomp' : '') : 'C:\\Games\\YW4 Recomp';
const options = {
  fsr: true, dlss: false, xess: true, freeUp: false, desktop: true, startMenu: false,
  install: defaultInstall(), saves: 'install',
};
if (T && T.path) T.path.homeDir().then((h) => {
  homeDir = h;
  if (!options.install) { options.install = defaultInstall(); renderSummary(); }
}).catch(() => {});
let rtx = false;
let spaceFree = null;
// A download brings everything but the compiler, which the first build fetches (decision 0052): 182 MB, 737 MB
// unpacked. A launcher built from the repo uses the repo's compiler.
let bundled = false;
if (invoke) invoke('builder_bundled').then((b) => { bundled = b; renderSwitches(); renderSummary(); });
// What the install folder takes: the copied RomFS (8.5 GB) + ExeFS, the tools (1.5 GB) and build files (0.7 GB),
// the game itself, and the downloads (target.toml [extracted], measured sizes: FSR 240 MB, DLSS + Streamline 325 MB)
// Linux: the compiler and glslang are 63 MB, 385 MB unpacked (decision 0083)
// Linux (decision 0073): DLSS is NVIDIA's library alone (no Streamline: upscaling only); FSR is AMD's SDK source, built
// on the PC in about a minute
// Intel XeSS (decision 0089): Intel's SDK archive, 77 MB, Windows only
const downloadMB = () => (bundled ? (LINUX ? 63 : 182) : 0) + (options.fsr ? (LINUX ? 200 : 240) : 0) + (options.dlss ? (LINUX ? 60 : 325) : 0)
  + (options.xess && !LINUX ? 77 : 0);
const diskNeeded = () => (usingFound() && options.install === inst.install ? 0 : 8.5 * GB) + 2.4 * GB + (bundled ? (LINUX ? 385 : 737) * 1024 ** 2 : 0) + downloadMB() * 1024 ** 2;

const SWITCHES = [
  { key: 'fsr', title: 'AMD FSR', note: () => `Upscaling and frame generation, any graphics card · about ${LINUX ? 200 : 240} MB` },
  { key: 'dlss', title: 'NVIDIA DLSS', note: () => !rtx ? 'Needs an NVIDIA RTX graphics card'
    : LINUX ? 'Upscaling · about 60 MB' : 'Upscaling, frame generation, Reflex · about 325 MB', needsRtx: true },
  { key: 'xess', title: 'Intel XeSS', note: () => 'Upscaling, any graphics card, sharpest on Intel Arc · about 77 MB',
    windowsOnly: true },
  { key: 'freeUp', title: 'Free up space after building', note: () => `Deletes the tools and build files (${bundled ? '2 GB' : '1.3 GB'}). Updates then download them and rebuild` },
  { key: 'desktop', title: 'Desktop shortcut', note: () => 'Opens the launcher' },
  { key: 'startMenu', get title() { return LINUX ? 'App menu entry' : 'Start menu entry'; }, note: () => 'Opens the launcher' },
];

// Install to: the system the launcher detected, and Override for when it is wrong (issue #22: a Steam Deck taken for
// Windows got "...\YW4 Recomp"). The other system's folder rules and words apply at once, no restart: the folder is
// joined again with its separator ("/home/deck/Downloads\YW4 Recomp" becomes ".../Downloads/YW4 Recomp").
const osName = (linux) => linux ? 'Linux' : 'Windows';
function renderOsLine() {
  const set = storedOs() !== null;
  $('os-line-text').innerHTML = `System: <b>${osName(LINUX)}</b> · ${set ? 'set by you' : 'detected'}`;
  $('os-override').textContent = set ? 'Use detected' : 'Override';
  $('os-override').title = set ? `Back to ${osName(DETECTED_LINUX)}, the detected system` : `Use ${osName(!LINUX)} folder names instead`;
}
$('os-override').addEventListener('click', () => {
  const wasDefault = !options.install || options.install === defaultInstall();
  const to = storedOs() !== null ? null : (LINUX ? 'windows' : 'linux');
  try { if (to) localStorage.setItem(OS_KEY, to); else localStorage.removeItem(OS_KEY); } catch (e) { /* this run only */ }
  LINUX = to ? to === 'linux' : DETECTED_LINUX;
  applyOs();
  if (wasDefault) options.install = defaultInstall();
  else if (/[\\/]+YW4 Recomp$/i.test(options.install)) {
    options.install = options.install.replace(/[\\/]+YW4 Recomp$/i, '') + (LINUX ? '/' : '\\') + 'YW4 Recomp';
  }
  renderOsLine();
  renderSwitches();
  refreshSpace();
});

function renderSwitches() {
  const box = $('switches');
  box.textContent = '';
  for (const s of SWITCHES) {
    if (s.windowsOnly && LINUX) continue;  // Intel ships XeSS for Windows only
    const off = s.needsRtx && !rtx;
    const row = document.createElement('div');
    row.className = 'switch-row' + (off ? ' off-limits' : '');
    const text = document.createElement('span');
    text.innerHTML = '<b></b><small></small>';
    text.querySelector('b').textContent = s.title;
    text.querySelector('small').textContent = s.note();
    const t = document.createElement('button');
    t.type = 'button';
    t.className = 'toggle';
    t.setAttribute('role', 'switch');
    t.setAttribute('aria-label', s.title);
    t.setAttribute('aria-checked', String(!off && options[s.key]));
    t.disabled = off;
    t.addEventListener('click', () => { options[s.key] = !options[s.key]; renderSwitches(); renderSummary(); });
    row.append(text, t);
    box.append(row);
  }
}

// sizes for people: GB from 1 GB up, MB below (a DLC file is ~0.1 MB, an NSP several GB)
const gb = (b) => b >= GB ? (b / GB).toFixed(b >= 100 * GB ? 0 : 1) + ' GB'
  : Math.max(0.1, b / 1024 ** 2).toFixed(b >= 10 * 1024 ** 2 ? 0 : 1) + ' MB';

function renderSummary() {
  $('install-dir').value = options.install;
  $('sum-download').textContent = downloadMB() ? `About ${downloadMB()} MB` : 'Nothing';
  $('sum-disk').textContent = 'About ' + gb(diskNeeded());
  const line = $('space-line');
  const short = spaceFree !== null && spaceFree.free < diskNeeded();
  line.classList.toggle('short', short);
  line.textContent = spaceFree === null ? 'Checking free space…'
    : `${gb(spaceFree.free)} free on ${spaceFree.drive}` + (short ? ' · not enough' : '');
  const btn = $('build-go');
  btn.classList.toggle('not-ready', short);
  btn.innerHTML = 'Build my game ' + (short ? '<span class="left-badge">not enough space</span>' : ARROW);
  $('options-note').textContent = short ? 'Choose a folder on a drive with more space.' : '';
}

async function refreshSpace() {
  spaceFree = null;
  renderSummary();
  try { spaceFree = invoke ? await invoke('disk_space', { path: options.install }) : null; } catch (e) { spaceFree = null; }
  renderSummary();
}

let optionsLoaded = false;
async function loadOptions() {
  renderOsLine();
  renderSwitches();
  refreshSpace();
  if (optionsLoaded) return;
  optionsLoaded = true;
  let names = [];
  try { names = invoke ? await invoke('gpu_names') : []; } catch (e) { names = []; }
  const nvidia = names.find((n) => /nvidia/i.test(n));
  rtx = !!(nvidia && /rtx/i.test(nvidia));
  // on by default on an RTX card; a rebuild keeps what this install chose
  options.dlss = rebuildFlow && inst.dlss !== undefined ? inst.dlss && rtx : rtx;
  $('gpu-name').innerHTML = names.length
    ? 'Your graphics card: <b></b>' : 'No graphics card found';
  if (names.length) $('gpu-name').querySelector('b').textContent = nvidia || names[0];
  renderSwitches();
  renderSummary();
}

$('install-change').addEventListener('click', async () => {
  if (!T || !T.dialog) return;
  const dir = await T.dialog.open({ title: 'Install to', directory: true });
  if (typeof dir === 'string' && dir) {
    // Linux's separator is /: a '\\YW4 Recomp' there made one folder called "Games\YW4 Recomp" (review 2026-11-19)
    const SEP = LINUX ? '/' : '\\';
    let next = /YW4 Recomp$/i.test(dir) ? dir : dir.replace(/[\\/]+$/, '') + SEP + 'YW4 Recomp';
    if (rebuildFlow || optionsFromPlay) {  // this install has a game already
      // one spelling per folder for comparing: no slash at the end; on Windows every slash a \ and case ignored
      const key = (p) => { p = p.replace(/[\\/]+$/, ''); return LINUX ? p : p.replace(/\//g, '\\').toLowerCase(); };
      const old = key(inst.install);
      if (key(dir) === old) next = inst.install;  // its own folder again: no new folder inside it
      else if ((key(next) + SEP).startsWith(old + SEP)) {
        popup('Choose another folder', 'That is inside your game folder. Deleting the old copy would delete the new one too.');
        return;
      } else if (key(next) !== old && !await confirmNewFolder(next)) return;
    }
    options.install = next;
    refreshSpace();
  }
});
// A rebuild into another folder leaves the old copy behind: say how big it is, that it is theirs to delete, and
// that what they'd want to keep is in there.
async function confirmNewFolder(next) {
  let u = { game: 0, saves: 0, shots: 0, mods: 0 };
  try { u = await invoke('uninstall_info', { install: inst.install, saves: inst.saves }); } catch (e) { /* no size then */ }
  const inFolder = inst.saves === 'install', total = u.game + u.shots + u.mods + (inFolder ? u.saves : 0);
  $('newfolder-text').textContent = `The game is built again in ${next}. The old copy stays in ${inst.install} and keeps taking up ${gb(total)}: delete that folder yourself when the new one works.`;
  $('newfolder-keep').textContent = inFolder
    ? 'Your saves, settings, screenshots and mods are in the old folder and the new copy starts without them. Copy them across before you delete it.'
    : `Your screenshots and mods are in the old folder. Copy them across before you delete it. Your saves are safe in ${SAVES_PLACE}.`;
  const dlg = $('newfolder-dlg');
  dlg.showModal();
  return new Promise((done) => {
    const answer = (yes) => () => { dlg.close(); done(yes); };
    $('newfolder-no').onclick = answer(false);
    $('newfolder-yes').onclick = answer(true);
    dlg.oncancel = () => done(false);  // Escape
  });
}
// Linux: a game folder whose name has a \ (launchers before 1.5.0 made "...\YW4 Recomp", issue #22) breaks the
// build's tools one by one. Asked at the launcher's start and before each build: moved to the folders its name meant
// (slashfix.rs). Returns the folder to use: the new one, or the same one after Not now or a move that can't be done
// (the game code's own links around it then still try). Asked on every system: the Rust side knows the real one and
// answers nothing on Windows, so a wrong guess here can't hide the fix (issue #22).
async function fixSlashFolder(install) {
  if (!invoke || !install) return install;
  let to = null;
  try { to = await invoke('install_slash_fix', { install }); } catch (e) { return install; }
  if (!to) return install;
  $('slashfix-to').textContent = to;
  const dlg = $('slashfix-dlg');
  dlg.showModal();
  const yes = await new Promise((done) => {
    const answer = (v) => () => { dlg.close(); done(v); };
    $('slashfix-no').onclick = answer(false);
    $('slashfix-yes').onclick = answer(true);
    dlg.oncancel = () => done(false);  // Escape
  });
  if (!yes) return install;
  let moved;
  try { moved = await invoke('move_install_folder', { install }); } catch (e) {
    popup('Could not move the folder', String(e));
    return install;
  }
  if (options.install === install) options.install = moved;
  if (inst && inst.install === install) {
    // the launcher's state was pointed at the new folder on disk; the shortcuts take their icon from there
    try { const s = await invoke('load_state'); if (s) inst = s; else inst.install = moved; } catch (e) { inst.install = moved; }
    if (inst.desktop || inst.startMenu) { try { await invoke('make_shortcuts', { state: inst }); } catch (e) { /* kept as they were */ } }
  }
  return moved;
}
document.querySelectorAll('.radio[data-saves]').forEach((b) => b.addEventListener('click', () => {
  options.saves = b.dataset.saves;
  document.querySelectorAll('.radio[data-saves]').forEach((r) => r.setAttribute('aria-checked', String(r === b)));
}));
$('build-go').addEventListener('click', () => {
  if (spaceFree && spaceFree.free < diskNeeded()) return;
  show('build');
  freshFiles = rebuildFlow && foundFiles && !useFound;
  foundFrom = usingFound() && options.install !== inst.install ? inst.install : null;
  startBuild(optionsFromPlay || rebuildFlow ? 'rebuild' : 'first');
  rebuildFlow = false;
});

// ---- 4 · Build: the steps come from the game code (tools.yw4.build_install, decision 0054): its "@steps" list
// (id, label, measured seconds, and where each progress step sits inside it: [from, to, text, unit]), then
// "@step" and "@progress" lines. Each step's share of the bar is its seconds. The launcher adds only its DLC copy.
// what a downloaded file is, for the line under the bar
function downloadName(file) {
  if (/^SDL/i.test(file)) return 'SDL';
  if (/FidelityFX/i.test(file)) return 'AMD FSR';
  if (/streamline/i.test(file)) return 'NVIDIA Streamline';
  return 'NVIDIA DLSS';
}
// a progress step's place: "<step>:<what>" first (the translator's two halves), then "<step>"
function findPart(p) {
  for (const key of [`${p.step}:${p.what}`, p.step]) {
    for (const s of build.steps) {
      const part = s.parts && s.parts[key];
      if (part) return { step: s, key, from: part[0], to: part[1], text: part[2] || s.label, unit: part[3] || '' };
    }
  }
  return null;
}
function nowText(p, part) {
  if (p.step === 'download') return `Downloading ${downloadName(p.what)} · ${gb(p.done)} of ${gb(p.total)}`;
  const files = /^(\d+)\/(\d+)$/.exec(p.what);
  if (part.unit === 'bytes+files' && files) return `${part.text} · ${(+files[1]).toLocaleString()} of ${(+files[2]).toLocaleString()} files`;
  if (p.total <= 1) return part.text;
  return part.unit.startsWith('bytes') ? `${part.text} · ${gb(p.done)} of ${gb(p.total)}`
    : `${part.text} · ${p.done.toLocaleString()} of ${p.total.toLocaleString()}`;
}
let build = null;

function renderBuildSteps() {
  const list = $('build-steps');
  list.textContent = '';
  for (const s of build.steps) {
    const li = document.createElement('li');
    li.className = s.state === 'start' ? 'now' : s.state === 'done' ? 'done' : '';
    const state = s.state === 'done' ? 'ok' : s.state === 'failed' ? 'bad' : s.state === 'start' ? 'wait' : 'todo';
    const mark = resultRow(state, '', '').firstChild;  // the same marks as screen 2
    const label = document.createElement('span');
    label.textContent = s.label;
    li.append(mark, label);
    list.append(li);
  }
}

function renderBuildBar() {
  const total = build.steps.reduce((a, s) => a + s.weight, 0);
  const done = build.steps.reduce((a, s) => a + s.weight * s.frac, 0);
  const pct = total ? Math.min(100, Math.floor((100 * done) / total)) : 0;
  $('build-pct').textContent = pct + '%';
  $('build-fill').style.width = pct + '%';
  $('build-bar').setAttribute('aria-valuenow', String(pct));
  // Time left, step by step: the part that is running at its own measured speed (once it has moved 5%), the rest of
  // that step and the steps after it at their measured times. A whole-build average was too hopeful: the early
  // steps are quick, compiling is slow.
  const started = build.steps.some((s) => s.state);
  if (!started || done >= total) { $('build-eta').textContent = ''; return; }
  let left = 0;
  for (const s of build.steps) {
    if (s.state === 'done' || s.frac >= 1) continue;
    const m = s.mark;
    if (s.state === 'start' && m && s.frac - m.f > 0.05 * (m.end - m.f)) {
      const rate = (s.frac - m.f) / ((Date.now() - m.t) / 1000);
      left += (m.end - s.frac) / rate + s.weight * (1 - m.end);
    } else {
      left += s.weight * (1 - s.frac);
    }
  }
  const mins = Math.round(left / 60);
  $('build-eta').textContent = left < 45 ? 'Almost done' : mins <= 1 ? 'About a minute left' : `About ${mins} minutes left`;
}

// the game's version in the status bar (from its build stamp)
function setGameVersion(info) {
  $('game-version').textContent = info && info.version ? info.version.replace(/\s*\(.*$/, '') : 'YW4 Recomp';
}

function logLine(line) {
  const log = $('build-log');
  log.textContent += line + '\n';
  if (log.textContent.length > 60000) log.textContent = log.textContent.slice(-40000);
  log.scrollTop = log.scrollHeight;
}

// kind: 'first' (setup), 'update' (a game update's rebuild) or 'rebuild' (other downloads); "Build again" keeps it
async function startBuild(kind = build ? build.kind : 'first') {
  build = { steps: [], started: Date.now(), kind };  // the list arrives with the build's first line
  show('build');
  setBuildRunning(true);
  $('build-title').textContent = kind === 'first' ? 'Building your game' : kind === 'rebuild' ? 'Rebuilding your game' : 'Updating your game';
  $('build-lead').textContent = kind === 'first' ? 'This happens once. You can minimise this window.'
    : 'Your saves stay as they are. You can minimise this window.';
  $('build-now').textContent = '';
  $('build-eta').textContent = '';
  $('build-note').textContent = '';
  $('build-next').hidden = true;
  $('build-cancel').hidden = false;
  $('build-log').textContent = '';
  filesStop();
  $('log-toggle').hidden = false;
  $('build-back').hidden = true;
  renderBuildSteps();
  renderBuildBar();
  if (kind === 'first') await newestGameCode();
  options.install = await fixSlashFolder(options.install);
  const S = LINUX ? '/' : '\\';  // the system's separator (a \ on Linux is part of a folder's name)
  const paths = foundFrom ? { exefs: `${foundFrom}${S}data${S}exefs`, romfs: `${foundFrom}${S}data${S}romfs`, dlc: `${foundFrom}${S}data${S}dlc` } : chosen[mode];
  const plan = { mode: foundFrom ? 'folders' : mode, paths, install: options.install, fsr: options.fsr, dlss: options.dlss && rtx, xess: options.xess && !LINUX, saves: options.saves, fresh: freshFiles };
  try {
    await invoke('start_build', { plan });
  } catch (e) {
    buildFinished({ ok: false, message: String(e) });
  }
}

// A first build uses the newest game code. The installer carries the code of its own release day, so a game update
// out since then is downloaded first, into the install's builder\game, and the build takes the newest code there
// (update.rs game_code). Without it a new player built the old version, then got the update on the Play screen
// and built again (2026-11-13). No GitHub, or a failed download: the build goes on with the code it has.
async function newestGameCode() {
  const now = $('build-now'), cancel = $('build-cancel');
  cancel.hidden = true;  // a few seconds; stopping here wouldn't stop the build that follows
  now.textContent = 'Checking for a newer game version…';
  try {
    const u = await invoke('check_updates', { install: options.install, built: '', fresh: true });
    if (u && u.game) {
      now.textContent = `Downloading game update ${u.game.version} (${gb(u.game.size)})…`;
      await invoke('download_game_update', { install: options.install, version: u.game.version, url: u.game.url,
        sha256: u.game.sha256, notes: u.game.notes });
      logLine(`game update ${u.game.version} downloaded: this build uses it`);
    }
  } catch (e) {
    logLine(`no game update this time (${e}): building the version this launcher carries`);
  }
  now.textContent = '';
  cancel.hidden = false;
}

// ---- The files compiling now (owner's design A2, 2026-11-20): the game code's @file lines (tools/yw4/progress.py)
// while the build compiles. Four rows that keep their place: a file keeps its row until it is done, shows a check for
// a moment, and the longest-running file not shown takes the row. Each row: the file, its bar, the time so far and the
// estimated % (time over its usual time, 99% until it is done; gold past its usual time). The head: how many compile
// at once and files done; the foot: how many more compile and how many wait for free memory (recomp/build.py's
// budget). Game code before 2.0.2 sends no such lines: the panel never shows.
const FILE_ROWS = 4, DONE_MS = 600;
const compiling = { running: new Map(), slots: [], total: 0, done: 0, wait: 0, timer: 0 };
function filesStop() {
  clearInterval(compiling.timer);
  compiling.timer = 0;
  compiling.running.clear();
  compiling.slots = [];
  $('files-now').hidden = true;
}
function filesEvent(p) {
  const now = Date.now();
  if (p.kind === 'count') {
    filesStop();
    compiling.total = p.n, compiling.done = 0, compiling.wait = 0;
    compiling.slots = Array.from({ length: FILE_ROWS }, () => null);
    compiling.timer = setInterval(filesDraw, 250);
    $('files-now').hidden = false;
  } else if (p.kind === 'start') {
    compiling.running.set(p.key, { name: p.name, usual: p.seconds, began: now });
  } else if (p.kind === 'done') {
    const f = compiling.running.get(p.key);
    compiling.running.delete(p.key);
    compiling.done += 1;
    const s = compiling.slots.find((x) => x && x.file === f);
    if (s) s.doneAt = now;
  } else if (p.kind === 'wait') {
    compiling.wait = p.n;
  }
}
function mmss(s) { return `${Math.floor(s / 60)}:${String(Math.floor(s % 60)).padStart(2, '0')}`; }
function filesDraw() {
  const now = Date.now();
  compiling.slots = compiling.slots.map((s) => (s && s.doneAt && now - s.doneAt > DONE_MS ? null : s));
  const shown = new Set(compiling.slots.filter(Boolean).map((s) => s.file));
  const waiting = [...compiling.running.values()].filter((f) => !shown.has(f)).sort((a, b) => a.began - b.began);
  compiling.slots = compiling.slots.map((s) => s || (waiting.length ? { file: waiting.shift() } : null));
  const rows = compiling.slots.map((s) => {
    const row = document.createElement('div');
    row.className = 'file-slot';
    const name = document.createElement('span'), track = document.createElement('span'), fill = document.createElement('span');
    const time = document.createElement('span'), pc = document.createElement('span');
    name.className = 'name', track.className = 'track', fill.className = 'fill', time.className = 'time', pc.className = 'pc';
    track.append(fill);
    row.append(name, track, time, pc);
    if (!s) { row.classList.add('empty'); return row; }
    const t = ((s.doneAt || now) - s.file.began) / 1000;
    const p = s.doneAt ? 100 : s.file.usual > 0 ? Math.min(99, Math.floor((100 * t) / s.file.usual)) : 0;
    if (s.doneAt) row.classList.add('done');
    else if (s.file.usual > 0 && t > s.file.usual) row.classList.add('slow');
    name.textContent = s.file.name;
    fill.style.width = p + '%';
    time.textContent = mmss(t);
    pc.textContent = s.doneAt ? '✓' : p + '%';
    row.title = s.doneAt ? `${s.file.name}: done in ${mmss(t)}`
      : row.classList.contains('slow') ? `${s.file.name}: taking longer than usual` : `${s.file.name}: usually about ${mmss(s.file.usual)}`;
    return row;
  });
  $('files-slots').replaceChildren(...rows);
  $('files-at-once').textContent = `${compiling.running.size} at once`;
  $('files-done').textContent = `${compiling.done.toLocaleString()} of ${compiling.total.toLocaleString()} files`;
  const more = compiling.running.size - compiling.slots.filter((s) => s && !s.doneAt).length;
  $('files-more').textContent = more > 0 ? `+ ${more} more compiling` : '';
  $('files-wait').textContent = compiling.wait ? `${compiling.wait} waiting for free memory` : '';
}

function buildFinished({ ok, message }) {
  setBuildRunning(false);
  filesStop();
  $('build-cancel').hidden = true;
  const next = $('build-next');
  next.hidden = false;
  if (ok) {
    freshFiles = false;
    foundFrom = null;
    for (const s of build.steps) { s.frac = 1; s.state = 'done'; }
    renderBuildSteps();
    renderBuildBar();
    afterBuild();
    invoke('install_info', { install: options.install }).then(setGameVersion).catch(() => {});
    $('build-title').textContent = 'Your game is ready';
    const mins = Math.max(1, Math.round((Date.now() - build.started) / 60000));
    $('build-lead').textContent = `Built in ${mins} minute${mins === 1 ? '' : 's'}.`;
    $('build-now').textContent = '';
    next.innerHTML = 'Continue ' + ARROW;
    next.dataset.action = 'play';
  } else {
    const stopped = message === 'cancelled';
    $('build-title').textContent = stopped ? 'Stopped' : 'The build stopped';
    // the last line of the error, short; the whole of it is in the details
    const last = message.split('\n').map((l) => l.trim()).filter(Boolean).pop() || 'Unknown error';
    $('build-lead').textContent = stopped ? 'Finished steps are kept.' : (last.length > 140 ? last.slice(0, 137) + '…' : last);
    $('build-now').textContent = '';
    next.innerHTML = 'Build again ' + ARROW;
    next.dataset.action = 'again';
    $('build-back').hidden = false;
    // the details open on a failure; refused before it began (the game is open) there are none to show
    const log = $('build-log'), hasLog = Boolean(log.textContent);
    $('log-toggle').hidden = !hasLog;
    if (!hasLog) log.hidden = true;
    else if (!stopped && log.hidden) $('log-toggle').click();
  }
}

if (T && T.event) {
  T.event.listen('build-steps', ({ payload }) => {
    if (!build) return;
    build.steps = payload.map((s) => ({ id: s.id, label: s.label, weight: s.seconds, parts: s.parts, state: '', frac: 0 }));
    renderBuildSteps();
    renderBuildBar();
  });
  T.event.listen('build-step', ({ payload }) => {
    const s = build && build.steps.find((x) => x.id === payload.id);
    if (!s) return;
    s.state = payload.state;
    if (payload.state === 'done') s.frac = 1;
    if (payload.id === 'compile' && payload.state !== 'start') filesStop();  // the files panel is the compile step's
    renderBuildSteps();
    renderBuildBar();
  });
  T.event.listen('build-progress', ({ payload }) => {
    if (!build) return;
    const part = findPart(payload);
    if (!part) return;
    const s = part.step;
    // each part of a step is timed on its own (downloads and compiling go at very different speeds)
    if (!s.mark || s.mark.key !== part.key) s.mark = { key: part.key, t: Date.now(), f: Math.max(s.frac, part.from), end: part.to };
    const f = payload.total ? payload.done / payload.total : 0;
    s.frac = Math.max(s.frac, part.from + (part.to - part.from) * f);
    $('build-now').textContent = nowText(payload, part);
    renderBuildBar();
  });
  T.event.listen('build-file', ({ payload }) => filesEvent(payload));
  T.event.listen('build-log', ({ payload }) => logLine(payload));
  T.event.listen('build-done', ({ payload }) => buildFinished(payload));
}

$('log-toggle').addEventListener('click', () => {
  const log = $('build-log');
  log.hidden = !log.hidden;
  // the details open: the files panel folds to its head and foot (style.css .build-left.details), the log has the files
  document.querySelector('.build-left').classList.toggle('details', !log.hidden);
  $('log-toggle').textContent = log.hidden ? 'Show details' : 'Hide details';
  $('log-toggle').setAttribute('aria-expanded', String(!log.hidden));
});
const stopDialog = $('stop');
$('build-cancel').addEventListener('click', () => stopDialog.showModal());
$('stop-no').addEventListener('click', () => stopDialog.close());
$('stop-yes').addEventListener('click', () => { stopDialog.close(); invoke && invoke('cancel_build'); });
// a stopped build: back to where its choices can change. Setup: Options (and its own Back to Check and Game files).
// A rebuild or update: Settings, as the game built before is still there.
$('build-back').addEventListener('click', () => {
  if (build && build.kind === 'first') { show('options'); loadOptions(); } else showSettings();
});
$('build-next').addEventListener('click', () => {
  if ($('build-next').dataset.action === 'again') startBuild();
  else showReady();
});

// After a successful build: the launcher remembers the install, makes the shortcuts, frees space if chosen
async function afterBuild() {
  inst = { install: options.install, mode, paths: { ...chosen[mode] }, saves: options.saves, fsr: options.fsr,
    dlss: options.dlss && rtx, xess: options.xess && !LINUX, freeUp: options.freeUp, desktop: options.desktop,
    startMenu: options.startMenu, originalsOffered: inst && inst.install === options.install ? !!inst.originalsOffered : false,
    onPlay: (inst && inst.onPlay) || 'hide', mods: !(inst && inst.mods === false), showLog: !!(inst && inst.showLog),
    controlsHint: !(inst && inst.controlsHint === false), cheats: !(inst && inst.cheats === false), disabledMods: (inst && inst.disabledMods) || [], icon: inst && inst.icon,
    straightToGame: !!(inst && inst.straightToGame), checkUpdates: !(inst && inst.checkUpdates === false) };  // Settings' choices stay
  syncSettingsButton();
  try { await invoke('save_state', { state: inst }); } catch (e) { logLine('could not remember the install: ' + e); }
  // the icon the build just made: a first build has none cached, and Ready's install_info (DLC checks) is slow, so
  // the sidebar showed no icon for a moment (load_state fills it in cheaply from work\icon)
  if (!inst.icon) {
    try { const s = await invoke('load_state'); if (s && s.icon) inst.icon = s.icon; } catch (_) {}
  }
  if (options.desktop || options.startMenu) {
    try { await invoke('make_shortcuts', { state: inst }); } catch (e) { logLine(String(e)); }
  }
  if (options.freeUp) {
    try { await invoke('free_space', { install: inst.install }); } catch (e) { logLine(String(e)); }
  }
}

// ---- 5 · Ready (style F): the game in the sidebar; a band with play stats and tabs (Overview, Screenshots,
// Mods, DLC). Every picture is the player's own: the icon from their files, their screenshots.
let inst = null;  // the launcher's state of the install (Rust: ready.rs, %AppData%\YW4 Recomp\launcher.json)

// What's new: written for each release (the launcher ships with the notes of the version it builds)
const NEWS = {
  version: '1.8.0',
  items: ['Saves tab: your Diary slots and the Autosave, with name, play time and date', 'Import a save: drop a zip or a save folder in, or pick an emulator save found on this PC', 'Export one slot or everything to a zip', 'PS4 saves are converted while importing (experimental)'],
};

function showNews(version, items) {
  $('news-title').textContent = `What's new in ${version}`;
  $('news-list').replaceChildren(...items.map(chip));
}

// A release's notes (markdown) as short lines: each bullet's bold lead ("**Better settings.** More words" ->
// "Better settings"), else the bullet itself; at most five.
function newsItems(md) {
  const out = [];
  for (const raw of md.split(/\r?\n/)) {
    const m = /^\s*[-*]\s+(.*)$/.exec(raw);
    if (!m) continue;
    const bold = /^\*\*(.+?)\*\*/.exec(m[1]);
    out.push((bold ? bold[1] : m[1]).replace(/\*\*|`/g, '').replace(/[.:]\s*$/, '').trim());
  }
  return out.filter(Boolean).slice(0, 5);
}

function chip(text) {
  const li = document.createElement('li');
  li.textContent = text;
  return li;
}

function lastPlayed(secs) {
  if (!secs) return 'Never';
  const d = new Date(secs * 1000), today = new Date();
  const days = Math.round((new Date(today.toDateString()) - new Date(d.toDateString())) / 864e5);
  if (days === 0) return 'Today';
  if (days === 1) return 'Yesterday';
  if (days < 7) return `${days} days ago`;
  return d.toLocaleDateString(undefined, { day: 'numeric', month: 'short', year: today.getFullYear() === d.getFullYear() ? undefined : 'numeric' });
}
const playTime = (s) => s < 3600 ? `${Math.round(s / 60)} min` : `${(s / 3600).toFixed(s < 36000 ? 1 : 0)} h`;

function shotButton(path) {
  const b = document.createElement('button');
  b.type = 'button';
  b.className = 'shot';
  b.title = 'Open';
  const img = document.createElement('img');
  img.loading = 'lazy';
  img.alt = 'Screenshot';
  img.src = T.core.convertFileSrc(path);
  b.append(img);
  b.addEventListener('click', () => invoke('open_shot', { install: inst.install, path }));
  return b;
}

function showTab(name) {
  document.querySelectorAll('.tabs [data-tab]').forEach((t) => t.setAttribute('aria-selected', String(t.dataset.tab === name)));
  document.querySelectorAll('.ready [data-panel]').forEach((p) => { p.hidden = p.dataset.panel !== name; });
  if (name === 'saves') loadSaves();
}
document.querySelectorAll('.ready [data-tab]').forEach((b) => b.addEventListener('click', () => showTab(b.dataset.tab)));

// A mod's name as shown: its folder name without the download site's "_" + 5 hex digits, "_" as spaces, each word
// capitalised. The folder name stays the mod's identity (the switch, the disabled list, the game's load order).
function modLabel(folder) {
  return folder.replace(/_[0-9a-f]{5}$/, '').replace(/_/g, ' ').replace(/(^| )([a-z])/g, (_, a, b) => a + b.toUpperCase());
}

// Groups of mods that clash now: the mods that replace one same file (info.modOverlaps, every mod on or off), while
// two or more of them are on. The later mod's file wins in the game, so the others' change does nothing. A set
// known to work together (o.ok) is no clash while only its mods are on. The player sees groups, never file names.
function modClashes(info, disabledList) {
  const off = new Set((disabledList || []).map((s) => s.toLowerCase()));
  const isOn = (m) => !off.has(m.toLowerCase());
  const seen = new Set();
  const groups = [];
  for (const o of info.modOverlaps || []) {
    const on = o.mods.filter(isOn), key = o.mods.join('\n');
    if (on.length < 2 || seen.has(key)) continue;
    if (o.ok.length && on.every((m) => o.ok.includes(m))) continue;
    seen.add(key);
    groups.push(o.mods);
  }
  // a group inside a bigger one says nothing new: keeping one on in the bigger group settles it too
  return groups.filter((g) => !groups.some((h) => h !== g && h.length > g.length && g.every((m) => h.includes(m))));
}

function modsSummary(totalMods, disabledList) {
  const disabledSet = new Set((disabledList || []).map((s) => s.toLowerCase()));
  const enabled = totalMods.filter((m) => !disabledSet.has(m.toLowerCase()));
  if (!totalMods.length) return 'None';
  if (!disabledSet.size) return totalMods.length === 1 ? modLabel(totalMods[0]) : `${totalMods.length} mods`;
  return `${enabled.length} of ${totalMods.length} active`;
}

const WARN_ICON = (size, width) => `<svg width="${size}" height="${size}" viewBox="0 0 24 24" fill="none" stroke="currentColor" ` +
  `stroke-width="${width}" stroke-linejoin="round" aria-hidden="true"><path d="M12 3l10 18H2z"/>` +
  '<path d="M12 10v4M12 17.5h.01" stroke-linecap="round"/></svg>';

let modsInfo = null;     // the last install_info: the Mods tab is redrawn from it on every switch, without a new scan
let modsFixed = false;   // a switch settled the last clash since the last scan: the green line shows
let modBusy = false;     // one switch at a time: each answer is the whole disabled list

// One mod's row with its switch, for the list ('list') or a clash group ('clash').
// use: in a clash group, 'used' (the game uses this mod's copy) or 'unused' (another one's); else nothing.
function modRow(m, on, where, clashes, use) {
  const li = document.createElement('li');
  li.className = 'mod-row';
  if (!on) li.classList.add('disabled');
  const label = document.createElement('span');
  label.className = 'mod-name';
  const name = document.createElement('b');
  name.textContent = modLabel(m);
  name.title = m;  // the folder, to find it in the mods folder
  label.append(name);
  if (clashes) {
    const tag = document.createElement('span');
    tag.className = 'clash-tag';
    tag.innerHTML = WARN_ICON(11, 2.8) + 'Clashes';
    label.append(tag);
  }
  if (use) {
    const tag = document.createElement('span');
    tag.className = use === 'used' ? 'use-tag used' : 'use-tag';
    tag.innerHTML = use === 'used'
      ? '<svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="3.5" ' +
        'stroke-linecap="round" aria-hidden="true"><path d="M4 12l5 5L20 6"/></svg>Used'
      : 'Not used';
    label.append(tag);
  }
  const toggle = document.createElement('button');
  toggle.className = 'toggle';
  toggle.type = 'button';
  toggle.setAttribute('role', 'switch');
  toggle.setAttribute('aria-label', modLabel(m));
  toggle.setAttribute('aria-checked', String(on));
  toggle.dataset.mod = m;
  toggle.dataset.where = where;
  toggle.addEventListener('click', () => toggleMod(m, !on, toggle));
  li.append(label, toggle);
  return li;
}

async function toggleMod(m, next, toggle) {
  if (modBusy) return;
  modBusy = true;
  const before = modClashes(modsInfo, inst && inst.disabledMods).length;
  toggle.setAttribute('aria-checked', String(next));  // the knob slides now; the tab is redrawn once it has
  try {
    const [updated] = await Promise.all([invoke('set_mod_enabled', { modName: m, enabled: next }),
      new Promise((r) => setTimeout(r, 160))]);
    if (inst) inst.disabledMods = updated;
    modsInfo.disabledMods = updated;
    const after = modClashes(modsInfo, updated).length;
    modsFixed = !after && (before > 0 || modsFixed);
  } catch (e) {
    popup('Mod toggle failed', String(e));
  } finally {
    modBusy = false;
  }
  const where = toggle.dataset.where;
  renderMods();
  // the redraw replaced the switch: the keyboard stays on the same mod (in the list if its group is gone)
  const again = [...document.querySelectorAll('[data-panel="mods"] .toggle')].filter((t) => t.dataset.mod === m);
  const focus = again.find((t) => t.dataset.where === where) || again[0];
  if (focus) focus.focus();
}

// the Mods tab, its tab button and its sidebar row, from modsInfo and the switches' state
function renderMods() {
  const info = modsInfo, disabledList = (inst && inst.disabledMods) || info.disabledMods || [];
  const disabled = new Set(disabledList.map((s) => s.toLowerCase()));
  const isOn = (m) => !disabled.has(m.toLowerCase());
  const groups = modClashes(info, disabledList);
  const clashing = new Set(groups.flat().filter(isOn));

  $('mod-clash').hidden = !groups.length;
  $('mod-clash-title').textContent = groups.length === 1 ? '1 group of mods clash' : `${groups.length} groups of mods clash`;
  $('mod-clash-groups').replaceChildren(...groups.map((g) => {
    const ul = document.createElement('ul');
    ul.className = 'clash-group';
    // the group's mods are in load order (the game's: folder names byte by byte): the last one on is the one used
    const used = g.filter(isOn).pop();
    ul.append(...g.map((m) => modRow(m, isOn(m), 'clash', false, isOn(m) ? (m === used ? 'used' : 'unused') : null)));
    return ul;
  }));
  const fixed = $('mod-fixed'), showFixed = modsFixed && !groups.length;
  if (showFixed !== !!fixed.firstChild) {  // filled only when it changes, so a screen reader hears it once
    fixed.innerHTML = showFixed ? '<svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" ' +
      'stroke-width="3" stroke-linecap="round" aria-hidden="true"><path d="M4 12l5 5L20 6"/></svg>All your mods work together.' : '';
  }

  const mods = $('mod-list');
  mods.textContent = '';
  $('mod-list-label').hidden = !info.mods.length;
  if (info.mods.length) {
    mods.append(...info.mods.map((m) => modRow(m, isOn(m), 'list', clashing.has(m))));
  } else {
    const li = chip('None. Put mods in mods/contents/ (as individual mod folders or the game ID folder).');
    li.className = 'none';
    mods.append(li);
  }

  // seen from the other tabs too: a dot on the Mods tab, and the sidebar row says so
  $('tab-mods-dot').hidden = !groups.length;
  if (groups.length) $('tab-mods').setAttribute('aria-label', 'Mods, some clash');
  else $('tab-mods').removeAttribute('aria-label');
  const row = $('row-mods');
  row.parentElement.classList.toggle('warn', !!groups.length);
  if (groups.length) row.innerHTML = WARN_ICON(14, 2.4) + 'Some clash';
  else row.textContent = modsSummary(info.mods, disabledList);
}

// the Mods and DLC tabs and their sidebar rows, from install_info (also after their Refresh buttons)
function renderModsDlc(info) {
  const currentDisabled = (info && info.disabledMods) || (inst && inst.disabledMods) || [];
  if (inst) inst.disabledMods = currentDisabled;
  modsInfo = info;
  modsFixed = false;  // a new scan: "fixed" is only said about a clash this list showed
  renderMods();
  const dlcs = $('dlc-list');
  dlcs.textContent = '';
  const needsKeys = info.dlcList.some((d) => d.needsKeys);
  $('dlc-keys-box').hidden = !needsKeys;
  for (const d of info.dlcList) {
    const li = document.createElement('li');
    li.className = 'dlc-row';
    const name = document.createElement('b');
    name.textContent = d.index === null ? d.file : d.index === 100 ? 'Yo-kai Watch 4++ Upgrade' : `Add-on ${d.index}`;
    if (d.index !== null) {
      const id = document.createElement('code');
      id.textContent = d.id;
      li.append(name, id);
    } else {
      li.append(name);
    }
    const state = document.createElement('span');
    if (d.index === null) {
      li.classList.add('left-out');
      state.textContent = 'Not recognised';
      const why = document.createElement('small');
      why.textContent = d.reason || 'The game leaves it out';
      li.append(state, why);
    } else {
      state.textContent = d.needsKeys ? 'Needs prod.keys to unpack' : 'Checked';
      li.append(state);
    }
    dlcs.append(li);
  }
  if (!info.dlcList.length) { const li = chip('None. Put DLC NSPs in the DLC folder.'); li.className = 'none'; dlcs.append(li); }
  const out = info.dlcList.length - info.dlc;
  const outText = out ? `${out} not recognised` : '';
  $('row-dlc').textContent = needsKeys ? 'Needs prod.keys'
    : info.dlc ? (out ? `${info.dlc} checked · ${outText}` : `${info.dlc} checked`) : outText || 'None';
}
$('dlc-keys-btn').addEventListener('click', async () => {
  if (!T || !T.dialog) return;
  const path = await T.dialog.open({ title: 'prod.keys', multiple: false, filters: [{ name: 'prod.keys', extensions: ['keys'] }] });
  if (typeof path !== 'string' || !path) return;
  $('dlc-keys-input').value = path;
  $('dlc-keys-btn').disabled = true;
  try {
    renderModsDlc(await invoke('set_dlc_keys', { install: inst.install, path }));
  } catch (e) {
    popup('DLC keys', String(e));
  } finally {
    $('dlc-keys-btn').disabled = false;
  }
});
document.querySelectorAll('[data-refresh]').forEach((b) => b.addEventListener('click', async () => {
  b.disabled = true;
  b.classList.remove('spinning');
  void b.offsetWidth;  // restart the turn on a quick second click
  b.classList.add('spinning');
  const turn = new Promise((r) => setTimeout(r, 450));
  try { renderModsDlc(await invoke('install_info', { install: inst.install })); } finally {
    await turn;
    b.classList.remove('spinning');
    b.disabled = false;
  }
}));

function updateBand(src, isBlurred) {
  const band = $('band-img');
  if (!src) {
    band.hidden = true;
    band.classList.remove('loaded');
    return;
  }
  const prevSrc = band.getAttribute('src');
  band.classList.toggle('blurred', !!isBlurred);
  band.hidden = false;
  if (prevSrc !== src) {
    band.classList.remove('loaded');
    band.onload = () => { band.classList.add('loaded'); };
    band.onerror = () => { band.classList.remove('loaded'); band.hidden = true; };
    band.src = src;
    if (band.complete && band.naturalWidth) {
      requestAnimationFrame(() => band.classList.add('loaded'));
    }
  } else {
    band.classList.add('loaded');
  }
}

async function showReady() {
  const cachedIcon = (inst && inst.icon) || localStorage.getItem('yw4_icon_' + (inst && inst.install));
  if (cachedIcon) {
    // the picture loaded before the screen shows (at most a quarter second), or it pops in a moment after
    const src = T.core.convertFileSrc(cachedIcon);
    const img = $('game-icon');
    img.hidden = false;
    if (img.src !== src) {
      img.src = src;
      await Promise.race([img.decode().catch(() => {}), new Promise((r) => setTimeout(r, 250))]);
    }
    updateBand(src, true);
  }
  show('ready');
  if (!$('stat-last').textContent) $('stat-last').textContent = '--';
  if (!$('stat-time').textContent) $('stat-time').textContent = '--';
  if (!$('stat-shots').textContent) $('stat-shots').textContent = '--';
  const info = await invoke('install_info', { install: inst.install });
  const icon = info.icon ? T.core.convertFileSrc(info.icon) : '';
  if (info.icon) {
    try { localStorage.setItem('yw4_icon_' + inst.install, info.icon); } catch (_) {}
    if (inst) inst.icon = info.icon;
  }
  $('game-icon').hidden = !icon;
  if (icon && $('game-icon').src !== icon) $('game-icon').src = icon;
  // the band: the newest screenshot; before there is one, the icon blurred into colour
  const pic = info.shots[0] ? T.core.convertFileSrc(info.shots[0]) : icon;
  updateBand(pic, !info.shots[0]);

  $('stat-last').textContent = lastPlayed(info.lastPlayed);
  $('stat-time').textContent = playTime(info.playSecs);
  $('stat-shots').textContent = String(info.shotCount);
  const v = (info.version.match(/YW4 Recomp (\S+)/) || [])[1];
  $('built-line').textContent = v ? `Built and checked · ${v}` : 'Built and checked';
  setGameVersion(info);
  showUpdates(info);

  showNews(NEWS.version, NEWS.items);
  // a game update built from a download: its own release's notes, not the launcher's list (2026-11-13: game 1.0.2
  // built, the box still said "What's new in 1.0.0")
  invoke('game_news', { install: inst.install }).then((n) => {
    const items = n && v && n[0] === v ? newsItems(n[1]) : [];
    if (items.length) showNews(n[0], items);
  }).catch(() => {});

  // screenshots: four on the overview, the newest ones on their tab; none yet: how to take one
  $('recent').hidden = !info.shots.length;
  $('no-shots').hidden = !!info.shots.length;
  $('see-all').textContent = `See all ${info.shotCount}`;
  $('recent-grid').replaceChildren(...info.shots.slice(0, 8).map(shotButton));  // a narrow window shows 4 (CSS)
  $('shot-grid').replaceChildren(...info.shots.map(shotButton));
  $('shots-line').textContent = !info.shotCount ? 'None yet. Press F12 in the game.'
    : info.shotCount > info.shots.length ? `The newest ${info.shots.length} of ${info.shotCount}. Press F12 in the game for more.`
    : 'Press F12 in the game for more.';

  renderModsDlc(info);

  reclaimable = info.reclaimable;
  const nothingToFree = reclaimable <= RECLAIM_MIN_BYTES;  // nothing left to free: the row shows the space used instead
  $('row-free').textContent = nothingToFree ? gb(info.used) : gb(reclaimable);
  $('row-free-label').textContent = nothingToFree ? 'Space used' : 'Free up space';
  $('free-btn').disabled = reclaimable <= RECLAIM_MIN_BYTES;
  $('offer').hidden = !!inst.originalsOffered;
}
let reclaimable = 0;
// the game closed: new play time, maybe new screenshots
if (T && T.event) T.event.listen('played', () => { if (inst && !document.querySelector('[data-screen="ready"]').hidden) showReady(); });
// a theme chosen in the game comes back here when it closes (game-theme: its settings.ini's YW4_THEME)
// dark mode switched in the game comes back the same way (game-dark: its settings.ini's YW4_DARK)
if (T && T.event) T.event.listen('game-dark', ({ payload }) => { if (!!payload !== darkOn()) setDark(!!payload); });
if (T && T.event) T.event.listen('game-theme', async ({ payload }) => {
  await refreshThemes();
  const i = THEMES.findIndex((t) => t.id === payload);
  if (i >= 0 && (THEMES[themeAt] || {}).id !== payload) await applyTheme(i);
});

// the game crashed or stopped (it ended with an exit code other than 0): offer to report it (report_crash)
let crash = null;
if (T && T.event) T.event.listen('game-crashed', ({ payload }) => {
  crash = payload;
  const dlg = $('crash-dlg');
  if (!dlg.open) dlg.showModal();
  $('crash-yes').focus();
});
$('crash-no').addEventListener('click', () => $('crash-dlg').close());
$('crash-yes').addEventListener('click', () => { $('crash-dlg').close(); openReport(crash); });

// ---- Report a bug: the game overlay's form (gamemenu.c) as a popup. Page 1 what's wrong, what happened, how often;
// page 2 what to attach, Save only or Send to GitHub (save_report: a zip in reports\, GitHub's form filled in);
// page 3 Report saved. From a crash it comes with Game closed picked and that play's log.
const REPORT_KINDS = ['Graphics', 'Slow or stutters', 'Sound', 'Controls', 'Game got stuck', 'Game closed', 'Build or launcher', 'Other'];
const REPORT_OFTENS = ['Every time', 'Sometimes', 'Once'];
const report = { page: 1, kind: '', often: '', crash: null, zip: '', sent: false };

function reportPicks(box, list, key) {
  box.textContent = '';
  for (const name of list) {
    const b = document.createElement('button');
    b.type = 'button';
    b.className = 'pick';
    b.textContent = name;
    b.setAttribute('aria-pressed', String(report[key] === name));
    b.addEventListener('click', () => {
      report[key] = report[key] === name ? '' : name;
      for (const o of box.children) o.setAttribute('aria-pressed', String(report[key] === o.textContent));
      if (key === 'kind') $('report-build').checked = report.kind === 'Build or launcher';
    });
    box.append(b);
  }
}

function reportForm() {
  return { kind: report.kind, often: report.often, text: $('report-text').value.trim(), log: $('report-log').checked,
    save: $('report-save').checked, buildLog: $('report-build').checked,
    crashLog: report.crash ? report.crash.log || null : null, crashCode: report.crash ? report.crash.code : null };
}

function reportPage(n) {
  report.page = n;
  for (const i of [1, 2, 3]) $('report-p' + i).hidden = i !== n;
  $('report-step').textContent = n < 3 ? `${n} of 2` : '';
  $('report-title').firstChild.textContent = n < 3 ? 'Report a bug' : 'Report saved';
  $('report-back').textContent = n === 1 ? 'Cancel' : n === 2 ? 'Back' : 'Show the zip';
  $('report-alt').hidden = n === 1;
  $('report-gap1').hidden = n === 3;  // pages 1-2: the back button alone on the left; page 3: Show the zip and Open GitHub
  $('report-gap3').hidden = n !== 3;
  $('report-alt').textContent = n === 2 ? 'Save only' : report.sent ? 'Open GitHub again' : 'Open GitHub';
  $('report-go').textContent = n === 1 ? 'Next' : n === 2 ? 'Send to GitHub' : 'Done';
}

function openReport(fromCrash) {
  report.kind = fromCrash ? 'Game closed' : '';
  report.often = '';
  report.crash = fromCrash || null;
  report.zip = '';
  report.sent = false;
  $('report-text').value = '';
  $('report-log').checked = true;
  $('report-save').checked = true;
  $('report-build').checked = false;
  $('report-log-label').textContent = fromCrash ? "This play's log and settings" : 'Game log and settings';
  reportPicks($('report-kinds'), REPORT_KINDS, 'kind');
  reportPicks($('report-oftens'), REPORT_OFTENS, 'often');
  reportPage(1);
  $('report-dlg').showModal();
  $('report-text').focus();
}

async function reportSave(send) {
  try {
    report.zip = await invoke('save_report', { install: inst.install, saves: inst.saves || 'install', form: reportForm(), send });
    report.sent = send;
    $('report-zip').textContent = 'reports\\' + report.zip.split(/[\\/]/).pop();
    $('report-sent').textContent = send ? 'GitHub opened in your browser with your answers filled in.'
      : 'Open GitHub to post it, or share the zip another way.';
    reportPage(3);
  } catch (e) { $('report-dlg').close(); popup('Something went wrong', String(e)); }
}

$('report-back').addEventListener('click', () => {
  if (report.page === 1) $('report-dlg').close();
  else if (report.page === 2) reportPage(1);
  else invoke('show_report', { install: inst.install, zip: report.zip }).catch((e) => popup('Something went wrong', String(e)));
});
$('report-alt').addEventListener('click', () => {
  if (report.page === 2) reportSave(false);
  else { invoke('open_report_github', { install: inst.install, form: reportForm() }); report.sent = true; reportPage(3); }
});
$('report-go').addEventListener('click', () => {
  if (report.page === 1) reportPage(2);
  else if (report.page === 2) reportSave(true);
  else $('report-dlg').close();
});
$('help-report').addEventListener('click', () => { if (inst) openReport(null); });
$('help-reports').addEventListener('click', () => { if (inst) invoke('open_folder', { install: inst.install, which: 'reports', saves: inst.saves }); });

$('play').addEventListener('click', async () => {
  if (!$('dlc-keys-box').hidden) {
    showTab('dlc');
    popup('Yo-kai Watch 4++ Upgrade needs prod.keys', 'The Yo-kai Watch 4++ Upgrade needs prod.keys once to unpack its files. Choose your prod.keys on the DLC tab.');
    return;
  }
  try {
    await invoke('play', { install: inst.install, mods: inst.mods !== false, showLog: !!inst.showLog, onPlay: inst.onPlay || 'hide',
      controlsHint: inst.controlsHint !== false, cheats: inst.cheats !== false, theme: THEMES[themeAt] ? THEMES[themeAt].id : 'recomp', dark: darkOn(), disabledMods: (inst && inst.disabledMods) || [] });
    $('stat-last').textContent = 'Today';
  } catch (e) { popup('Something went wrong', String(e)); }
});
$('news-more').addEventListener('click', () => invoke('open_project_page'));
document.querySelectorAll('[data-open]').forEach((b) => b.addEventListener('click', () =>
  invoke('open_folder', { install: inst.install, which: b.dataset.open, saves: inst.saves })));


// Settings' "Open straight into the game" (owner, 2026-11-18): the window starts hidden (main.rs); the Ready screen
// is made behind it and the game starts, and the window shows when the game closes (play's "hide", where the update
// popup then offers what was found). An update found within 3 s goes to the game's corner card (YW4_UPDATE_NOTICE),
// so an offline PC isn't kept waiting. Anything in the way (no build, the DLC's keys): the window, as usual.
async function straightToGame() {
  const win = T && T.window ? T.window.getCurrentWindow() : null;
  try {
    await showReady();
    const info = await invoke('install_info', { install: inst.install });
    if (!info.version || !$('dlc-keys-box').hidden) throw new Error('not ready to play');
    let u = null;
    try {
      u = await Promise.race([invoke('check_updates', { install: inst.install, built: info.version || '', github: autoUpdates() }),
        new Promise((r) => setTimeout(() => r(null), 3000))]);
    } catch (_) { /* no notice */ }
    const say = [];
    // the game first, then the launcher (owner, 2026-11-18; the popup after the game offers the launcher first)
    if (u && (u.game || u.rebuild)) say.push('Game ' + (u.game ? u.game.version : u.rebuild));
    if (u && u.launcher) say.push((say.length ? 'launcher ' : 'Launcher ') + u.launcher.version);
    await invoke('play', { install: inst.install, mods: inst.mods !== false, showLog: !!inst.showLog, onPlay: 'hide',
      controlsHint: inst.controlsHint !== false, cheats: inst.cheats !== false, theme: THEMES[themeAt] ? THEMES[themeAt].id : 'recomp', dark: darkOn(),
      disabledMods: (inst && inst.disabledMods) || [], updateNotice: say.join(' and ') });
    $('stat-last').textContent = 'Today';
  } catch (e) {
    console.error(e);
    if (win) { try { await win.show(); await win.setFocus(); } catch (_) {} }
  }
}

// ---- Settings (the top bar's gear): every change is saved at once (launcher.json); moving the saves asks first
const onScreen = (name) => !document.querySelector(`.screen[data-screen="${name}"]`).hidden;
function setToggle(id, on) { (typeof id === 'string' ? $(id) : id).setAttribute('aria-checked', String(!!on)); }
// Settings' Check for updates (owner, 2026-11-24): off, nothing asks GitHub by itself; Check now still does
const autoUpdates = () => !(inst && inst.checkUpdates === false);
// the game version a build made, from install_info's `yw4 --version` line ("YW4 Recomp 2.2.1 (...)")
const builtVersion = (info) => ((info && info.version || '').match(/YW4 Recomp (\S+)/) || [])[1] || '';
async function saveInst() {
  try { await invoke('save_state', { state: inst }); } catch (e) { popup('Settings', 'Could not save: ' + e); }
}
// ---- Settings is one page (owner, 2026-11-24, design "D3"): a search box, a chip per group, the groups below.
// settingsFilter shows a row when it matches the search (its text and data-kw), sits in the chosen chip's group
// (a search looks in every group), and before a build (lite) only the rows marked data-lite: what works with no
// game. data-only-lite rows (Find my game) show only then. A heading with nothing under it hides.
let settingsLite = false;
let setChip = 'all';
let liteFrom = 'home';  // the screen Settings was opened from before a build: Back returns there (a first build keeps running)
function settingsFilter() {
  const q = $('set-search').value.trim().toLowerCase();
  const words = q.split(/\s+/).filter(Boolean);
  let n = 0;
  document.querySelectorAll('#settings-scroll .set-group').forEach((g) => {
    const head = g.querySelector('.set-gh').textContent;
    const inChip = words.length > 0 || setChip === 'all' || g.dataset.group === setChip;
    let sub = null, subAny = false, groupAny = false, last = null;
    const endSub = () => { if (sub) sub.hidden = !subAny; };
    for (const el of g.querySelector('.set-panel').children) {
      if (el.classList.contains('set-sub')) { endSub(); sub = el; subAny = false; continue; }
      el.classList.remove('last');
      let shown = inChip && (settingsLite ? el.hasAttribute('data-lite') : !el.hasAttribute('data-only-lite'));
      if (shown && words.length) {
        const hay = `${head} ${sub ? sub.textContent : ''} ${el.textContent} ${el.dataset.kw || ''}`.toLowerCase();
        shown = words.every((w) => hay.includes(w));
      }
      el.hidden = !shown;
      if (shown) { subAny = groupAny = true; last = el; n++; }
    }
    endSub();
    if (last) last.classList.add('last');  // no line under the last row shown
    g.hidden = !groupAny;
  });
  $('set-count').hidden = !words.length || !n;
  $('set-count').textContent = n === 1 ? '1 setting matches' : `${n} settings match`;
  $('set-none').hidden = !words.length || n > 0;
  $('set-search-clear').hidden = !q;
  $('set-search-key').hidden = !!q;
  $('set-chips').classList.toggle('dim', !!words.length);
  document.querySelectorAll('#set-chips [data-chip]').forEach((c) => c.setAttribute('aria-pressed', String(c.dataset.chip === setChip)));
}
function resetSettingsFilter() {
  $('set-search').value = '';
  setChip = 'all';
  $('settings-scroll').scrollTop = 0;
  settingsFilter();
}
$('set-search').addEventListener('input', () => { $('settings-scroll').scrollTop = 0; settingsFilter(); });
$('set-search').addEventListener('keydown', (e) => {
  if (e.key === 'Escape' && $('set-search').value) { e.preventDefault(); e.stopPropagation(); $('set-search').value = ''; settingsFilter(); }
});
$('set-search-clear').addEventListener('click', () => { $('set-search').value = ''; settingsFilter(); $('set-search').focus(); });
document.querySelectorAll('#set-chips [data-chip]').forEach((c) => c.addEventListener('click', () => {
  setChip = c.dataset.chip;
  $('set-search').value = '';
  $('settings-scroll').scrollTop = 0;
  settingsFilter();
}));
document.querySelectorAll('#set-none [data-try]').forEach((b) => b.addEventListener('click', () => {
  $('set-search').value = b.dataset.try;
  settingsFilter();
}));
// Ctrl F: the search box, while Settings shows
document.addEventListener('keydown', (e) => {
  if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'f' && onScreen('settings')) {
    e.preventDefault();
    $('set-search').focus();
    $('set-search').select();
  }
});

function showSettingsLite() {
  const now = document.querySelector('.screen:not([hidden])');
  if (now && now.dataset.screen !== 'settings') liteFrom = now.dataset.screen;
  const fresh = !onScreen('settings');
  settingsLite = true;
  show('settings');
  $('set-rebuild-now').hidden = true;
  $('set-uninstall').hidden = true;
  if (fresh) resetSettingsFilter(); else settingsFilter();
  $('set-versions').textContent = $('launcher-version').textContent;
  $('set-update-line').textContent = 'Checked when the launcher starts';
  $('set-check').dataset.offer = '';
  $('set-check').textContent = 'Check now';
}

async function showSettings() {
  if (!inst) { showSettingsLite(); return; }
  const fresh = !onScreen('settings') || settingsLite;  // opened, not just redrawn after a change
  settingsLite = false;
  $('set-rebuild-now').hidden = false;
  $('set-uninstall').hidden = false;
  rebuildFlow = false;
  freshFiles = false;
  foundFrom = null;
  renderFound();
  show('settings');
  if (fresh) resetSettingsFilter(); else settingsFilter();
  $('set-install').textContent = inst.install;
  $('set-install').title = inst.install;  // one line, cut off when long: the whole of it on hover
  document.querySelectorAll('[data-move]').forEach((b) => b.setAttribute('aria-checked', String(b.dataset.move === inst.saves)));
  setToggle('set-freeup', inst.freeUp);
  document.querySelectorAll('[data-onplay]').forEach((b) =>
    b.setAttribute('aria-checked', String(b.dataset.onplay === (inst.onPlay || 'hide'))));
  setToggle('set-mods', inst.mods !== false);
  setToggle('set-showlog', !!inst.showLog);
  setToggle('set-hint', inst.controlsHint !== false);
  setToggle('set-straight', !!inst.straightToGame);
  setToggle('set-cheats', inst.cheats !== false);
  try { setToggle('set-full', await invoke('game_full_screen', { install: inst.install, saves: inst.saves })); } catch (e) { /* off */ }
  setToggle('set-desktop', inst.desktop);
  setToggle('set-startmenu', inst.startMenu);
  // an install from before the XeSS switch (no xess field) was built with it on Windows
  const dl = [inst.fsr && 'AMD FSR', inst.dlss && 'NVIDIA DLSS', inst.xess !== false && !LINUX && 'Intel XeSS'].filter(Boolean);
  $('set-downloads').textContent = !dl.length ? 'No upscaler downloads'
    : dl.length === 1 ? dl[0] : dl.slice(0, -1).join(', ') + ' and ' + dl[dl.length - 1];
  setToggle('set-checkupd', autoUpdates());
  const info = await invoke('install_info', { install: inst.install });
  // the built game's own version (`yw4 --version`), not the Play screen's text: Settings can open first
  $('set-versions').textContent = `Launcher ${$('launcher-version').textContent.replace('Launcher ', '')} · Game ${builtVersion(info) || 'not built yet'}`;
  reclaimable = info.reclaimable;
  $('set-free-size').textContent = reclaimable > RECLAIM_MIN_BYTES ? `${gb(reclaimable)} the game doesn't need to run` : 'Already freed up';
  $('set-free').disabled = reclaimable <= RECLAIM_MIN_BYTES;
  // the version row: Update when a newer game is out (owner, 2026-11-24), Check now otherwise
  const check = $('set-check');
  check.dataset.offer = '';
  check.textContent = 'Check now';
  $('set-update-line').textContent = autoUpdates() ? 'Checked when the launcher starts' : 'Only when you check';
  let u = null;
  try { u = await invoke('check_updates', { install: inst.install, built: info.version || '', github: autoUpdates() }); } catch (e) { /* as is */ }
  if (u && u.game && onScreen('settings')) {
    check.dataset.offer = '1';
    check.textContent = 'Update';
    $('set-update-line').textContent = `Game ${u.game.version} is out`;
  }
}
$('settings-back').addEventListener('click', () => { if (inst) showReady(); else show(liteFrom); });

// Settings › Cheats › Manage: the game's own cheat lines in its settings.ini (ready.rs game_cheats), so the launcher
// and the game's Cheats page change the same thing; locked while the game runs (it rewrites the file as it plays)
// Which cheats there are comes from the game itself, so a game update can bring one.
let cheatsLocked = false;
async function showCheats() {
  show('cheats');
  let st = { running: false, list: { text: '', boxes: [], newer: false } };
  try { st = await invoke('game_cheats', { install: inst.install, saves: inst.saves }); } catch (e) { /* none to show */ }
  cheatsLocked = st.running;
  // the boxes in the game's order, one left, one right
  const cols = [...document.querySelectorAll('#cheats-boxes .settings-col')];
  cols.forEach((c) => c.replaceChildren());
  st.list.boxes.forEach((b, i) => {
    const box = document.createElement('section'), h = document.createElement('h2');
    box.className = 'card', h.textContent = b.title;
    box.append(h);
    if (b.picture) box.append(cheatPicture(b.picture, 'cheats-banner'));
    if (b.text) box.append(Object.assign(document.createElement('p'), { className: 'cheats-text', textContent: b.text }));
    box.append(...b.cheats.map((c) => cheatRow(c, st.running)));
    cols[i % 2].append(box);
  });
  $('cheats-text').textContent = st.list.newer ? 'This game has cheats that only a newer launcher can show. Update the launcher.' : st.list.text;
  $('cheats-text').hidden = !$('cheats-text').textContent;
  $('cheats-note').textContent = st.running ? 'The game is running: close it to change these'
    : inst.cheats === false ? 'The Cheats page is off in Settings: no cheat works until it is on' : '';
}
// A picture the game's list carries (ready.rs cheat_picture); only looks, the words beside it say the same
const cheatPicture = (src, cls) => Object.assign(document.createElement('img'), { src, className: cls, alt: '', draggable: false });
// Choices with pictures: a picture button for each, under the words. A number: a slider. Else off and one way on: a switch; up to four choices: a button for each; more: a list
function cheatRow(c, locked) {
  const row = document.createElement('div'), words = document.createElement('span');
  const name = document.createElement('b'), text = document.createElement('small');
  row.className = 'switch-row';
  if (c.picture) row.append(cheatPicture(c.picture, 'cheat-icon'));
  name.textContent = c.name, text.textContent = c.text;
  words.append(name, text);
  if (c.note) words.append(Object.assign(document.createElement('small'), { textContent: c.note }));
  if (!c.known) {  // something a later game brought
    row.classList.add('off-limits');
    words.append(Object.assign(document.createElement('small'), { textContent: 'Update the launcher to change this here.' }));
    row.append(words);
    return row;
  }
  const set = async (value) => {
    try { await invoke('set_game_cheat', { install: inst.install, saves: inst.saves, key: c.key, value }); c.value = value; draw(); }
    catch (e) { popup('Cheats', String(e)); showCheats(); }
  };
  const button = (role, label, cls) => {
    const b = document.createElement('button');
    b.type = 'button', b.disabled = locked, b.className = cls;
    b.setAttribute('role', role), b.setAttribute('aria-label', label);
    return b;
  };
  let draw, control;
  if (c.kind === 'slider') {
    const said = document.createElement('output'), range = document.createElement('input');
    const names = new Map(c.values.map(([v, label]) => [Number(v), label]));
    const show = (v) => { said.textContent = names.get(v) ?? c.before + v + c.after; range.setAttribute('aria-valuetext', said.textContent); };
    control = document.createElement('span'), control.className = 'cheat-slider';
    range.type = 'range', range.min = c.from, range.max = c.to, range.step = c.step, range.disabled = locked;
    range.setAttribute('aria-label', c.name);
    draw = () => { range.value = c.value; show(Number(c.value)); };
    range.addEventListener('input', () => show(Number(range.value)));
    range.addEventListener('change', () => set(range.value));  // once let go, not at every step
    control.append(range, said);
  } else if (c.values.some((v) => v[2])) {
    control = document.createElement('div');
    control.className = 'cheat-pictures', control.setAttribute('role', 'radiogroup'), control.setAttribute('aria-label', c.name);
    control.append(...c.values.map(([value, label, picture]) => {
      const b = button('radio', label, '');
      b.append(...(picture ? [cheatPicture(picture, '')] : []), label);
      b.addEventListener('click', () => set(value));
      return b;
    }));
    draw = () => [...control.children].forEach((b, i) => b.setAttribute('aria-checked', String(c.values[i][0] === c.value)));
    row.classList.add('tall');
  } else if (c.values.length === 2) {
    control = button('switch', c.name, 'toggle');
    draw = () => setToggle(control, c.value !== c.values[0][0]);
    control.addEventListener('click', () => set(c.values[c.value === c.values[0][0] ? 1 : 0][0]));
  } else if (c.values.length > 4) {
    control = document.createElement('select');
    control.className = 'cheat-list', control.disabled = locked, control.setAttribute('aria-label', c.name);
    control.append(...c.values.map(([value, label]) => new Option(label, value)));
    draw = () => { control.value = c.value; };
    control.addEventListener('change', () => set(control.value));
  } else {
    control = document.createElement('div');
    control.className = 'seg', control.setAttribute('role', 'radiogroup'), control.setAttribute('aria-label', c.name);
    control.append(...c.values.map(([value, label]) => {
      const b = button('radio', label, '');
      b.textContent = label;
      b.addEventListener('click', () => set(value));
      return b;
    }));
    draw = () => [...control.children].forEach((b, i) => b.setAttribute('aria-checked', String(c.values[i][0] === c.value)));
  }
  draw();
  row.append(words, control);
  return row;
}
$('set-cheats-manage').addEventListener('click', () => showCheats());
$('cheats-back').addEventListener('click', () => showSettings());
// A game started some other way (a shortcut, or before the launcher opened) sends no "played": while the page shows,
// it looks every 2 s and locks or unlocks to match (the write itself is refused while the game runs either way)
setInterval(async () => {
  if (!invoke || currentScreen() !== 'cheats') return;
  let st;
  try { st = await invoke('game_cheats', { install: inst.install, saves: inst.saves }); } catch (e) { return; }
  if (st.running !== cheatsLocked) showCheats();
}, 2000);

// Uninstall: the popup lists what goes (sizes from the install); kept by default: saves and screenshots
const unDlg = $('uninstall-dlg');
const sizeNote = (b) => (b > 0 ? `(${gb(b)})` : '(empty)');  // always shown: "empty" says it was looked at
$('set-uninstall').addEventListener('click', async () => {
  const u = await invoke('uninstall_info', { install: inst.install, saves: inst.saves });
  $('uninstall-text').textContent = `Deletes the game files and the build (${gb(u.game)}) from ${inst.install}.`;
  $('un-saves-size').textContent = sizeNote(u.saves);
  $('un-shots-size').textContent = sizeNote(u.shots);
  $('un-mods-size').textContent = sizeNote(u.mods);
  $('un-launcher-row').hidden = !u.launcher;  // the portable zip has no uninstaller: delete its folder by hand
  $('un-launcher').checked = u.launcher;
  $('un-yes').disabled = false;
  unDlg.showModal();
  $('un-no').focus();
});
$('un-no').addEventListener('click', () => unDlg.close());
$('un-yes').addEventListener('click', async () => {
  $('un-yes').disabled = true;
  try {
    await invoke('uninstall', { install: inst.install, saves: inst.saves, keepSaves: $('un-saves').checked,
      keepShots: $('un-shots').checked, keepMods: $('un-mods').checked, launcher: $('un-launcher').checked });
  } catch (e) {
    unDlg.close();
    popup("Couldn't uninstall", String(e));
    return;
  }
  unDlg.close();  // (with "Remove the launcher too" the launcher has closed by now)
  inst = null;
  syncSettingsButton();
  setGameVersion(null);
  $('game-version').textContent = 'YW4 Recomp · not built yet';
  show('home');
});
$('set-open-install').addEventListener('click', () => invoke('open_folder', { install: inst.install, which: 'install', saves: inst.saves }));
$('set-free').addEventListener('click', () => $('free-btn').click());  // the same popup as the Play screen's
$('set-rebuild').addEventListener('click', () => openRebuildOptions());
// Rebuild (owner): the setup's steps from Game files on, filled in with this install's choices. Nothing happens until
// "Build my game"; Back on Game files returns here.
$('set-rebuild-now').addEventListener('click', async () => {
  rebuildFlow = true;
  optionsFromPlay = false;
  useFound = true;
  try { foundFiles = await invoke('extracted_files', { install: inst.install }); } catch (e) { foundFiles = false; }
  choicesFromInstall();
  renderFound();
  show('files');
});
$('set-freeup').addEventListener('click', async () => { inst.freeUp = !inst.freeUp; setToggle('set-freeup', inst.freeUp); await saveInst(); });
document.querySelectorAll('[data-onplay]').forEach((b) => b.addEventListener('click', async () => {
  inst.onPlay = b.dataset.onplay;
  document.querySelectorAll('[data-onplay]').forEach((x) => x.setAttribute('aria-checked', String(x === b)));
  await saveInst();
}));
$('set-mods').addEventListener('click', async () => { inst.mods = inst.mods === false; setToggle('set-mods', inst.mods); await saveInst(); });
$('set-showlog').addEventListener('click', async () => { inst.showLog = !inst.showLog; setToggle('set-showlog', inst.showLog); await saveInst(); });
$('set-hint').addEventListener('click', async () => { inst.controlsHint = inst.controlsHint === false; setToggle('set-hint', inst.controlsHint); await saveInst(); });
$('set-checkupd').addEventListener('click', async () => {
  inst.checkUpdates = !autoUpdates();
  setToggle('set-checkupd', inst.checkUpdates);
  if (!$('set-check').dataset.offer)
    $('set-update-line').textContent = inst.checkUpdates ? 'Checked when the launcher starts' : 'Only when you check';
  await saveInst();
});
$('set-straight').addEventListener('click', async () => { inst.straightToGame = !inst.straightToGame; setToggle('set-straight', inst.straightToGame); await saveInst(); });
// the game's Cheats page (on by default); off starts the game with YW4_CHEATS=0: the page hidden, every cheat off
$('set-cheats').addEventListener('click', async () => { inst.cheats = inst.cheats === false; setToggle('set-cheats', inst.cheats); await saveInst(); });
$('set-full').addEventListener('click', async () => {
  const full = $('set-full').getAttribute('aria-checked') !== 'true';
  try {
    await invoke('set_game_full_screen', { install: inst.install, saves: inst.saves, full });
    setToggle('set-full', full);
  } catch (e) { popup('Full screen', String(e)); }
});
for (const [id, key] of [['set-desktop', 'desktop'], ['set-startmenu', 'startMenu']]) {
  $(id).addEventListener('click', async () => {
    inst[key] = !inst[key];
    setToggle(id, inst[key]);
    await saveInst();
    try { await invoke('make_shortcuts', { state: inst }); } catch (e) { popup('Shortcuts', String(e)); }
  });
}
// moving the saves: a popup first, then the move (the launcher refuses while the game runs or if saves are there)
const moveDlg = $('move-dlg');
document.querySelectorAll('[data-move]').forEach((b) => b.addEventListener('click', () => {
  if (b.dataset.move === inst.saves) return;
  moveDlg.dataset.to = b.dataset.move;
  $('move-text').textContent = b.dataset.move === 'appdata'
    ? `Your saves and settings move to ${SAVES_PLACE}. They stay there if the game folder is deleted.`
    : 'Your saves and settings move into the game folder, next to the game.';
  moveDlg.showModal();
}));
$('move-no').addEventListener('click', () => moveDlg.close());
$('move-yes').addEventListener('click', async () => {
  moveDlg.close();
  try {
    await invoke('move_saves', { install: inst.install, to: moveDlg.dataset.to });
    inst.saves = moveDlg.dataset.to;
    await saveInst();
  } catch (e) { popup("Saves weren't moved", String(e)); }
  showSettings();
});
// Check now: GitHub asked again (not the hour-old answer); what it finds opens the update popup
$('set-check').addEventListener('click', async () => {
  const btn = $('set-check');
  if (inst && btn.dataset.offer) {  // Update: the update popup, its change log and its Update
    laterFor.clear();
    showUpdates(await invoke('install_info', { install: inst.install }), true);
    return;
  }
  btn.disabled = true;
  btn.textContent = 'Checking…';
  if (!inst) {  // before a build: the launcher only (the first build takes the newest game code itself)
    let u = null;
    try { u = await invoke('check_updates', { install: options.install || '', built: '', fresh: true }); } catch (e) { /* below */ }
    btn.disabled = false;
    btn.textContent = 'Check now';
    if (!u) return;
    laterFor.clear();
    updatesFor = null;
    if (u.launcher && offerLauncher(u.launcher)) return;
    $('set-update-line').textContent = u.offline ? "Couldn't reach GitHub. Try again later." : 'This launcher is up to date';
    return;
  }
  const info = await invoke('install_info', { install: inst.install });
  let u = null;
  try { u = await invoke('check_updates', { install: inst.install, built: info.version || '', fresh: true }); } catch (e) { /* below */ }
  btn.disabled = false;
  btn.textContent = 'Check now';
  if (!u) return;
  laterFor.clear();  // asked for: offer again what "Later" put off
  if (u.rebuild || u.game || u.launcher) { showUpdates(info, true); return; }
  $('set-update-line').textContent = u.offline ? "Couldn't reach GitHub. Try again later." : 'Everything is up to date';
});
// Game from a file (no GitHub): a game zip, or the folder it unpacks to. Installed like a download; a built install
// then gets the rebuild question (showUpdates), a new one the first build takes the code from.
async function gameFromFile(folder) {
  if (!T || !T.dialog) return;
  const path = await T.dialog.open(folder ? { title: 'Game folder', directory: true }
    : { title: 'Game update zip', multiple: false, filters: [{ name: 'Game update zip', extensions: ['zip'] }] });
  if (typeof path !== 'string' || !path) return;
  const install = inst ? inst.install : options.install;
  if (!install) { popup('Update game from file', 'Choose the install folder first.'); return; }
  const line = $('set-update-line');
  line.textContent = 'Installing the game file…';
  try {
    const version = await invoke('install_game_file', { install, path });
    line.textContent = `Game ${version} is installed from a file`;
    if (inst) {
      showUpdates(await invoke('install_info', { install: inst.install }));
    } else {
      popup('Game installed', `Game ${version} is installed. The first build uses it.`);
    }
  } catch (e) {
    line.textContent = 'The game file was not installed';
    popup("Game file wasn't installed", String(e));
  }
}
$('set-file-zip').addEventListener('click', () => gameFromFile(false));
// Options is reached from setup (after Check) or, to rebuild with other downloads, from the Play screen (the
// Settings page will open it): Back returns where it came from
let optionsFromPlay = false;
$('options-back').addEventListener('click', () => {
  if (optionsFromPlay) { optionsFromPlay = false; showSettings(); } else show('check');
});
// the remembered choices of this install, back in the setup's state (for a rebuild and for a game update)
function choicesFromInstall() {
  mode = inst.mode;
  Object.assign(chosen[mode], inst.paths);
  Object.assign(options, { install: inst.install, saves: inst.saves, fsr: inst.fsr, freeUp: inst.freeUp,
    desktop: inst.desktop, startMenu: inst.startMenu });
  if (inst.dlss !== undefined) options.dlss = inst.dlss;
  options.xess = inst.xess !== false;  // installs from before the switch had it
  renderFields();
}
function openRebuildOptions() {  // for the Settings page's "Rebuild with other downloads"
  optionsFromPlay = true;
  choicesFromInstall();
  show('options');
  loadOptions();
}

// ---- updates (decision 0054): a popup when the Play screen opens, one offer at a time: a downloaded game update
// waiting for its rebuild first (work the player started), then a newer launcher (installed by the launcher on Update,
// or by the player from its page when its release has no installer), then a game update on GitHub. The launcher
// before the game (owner, 2026-11-18): a game update can need a newer launcher, which only its zip says, so offered
// first it failed after its download each time and the launcher behind it was never offered.
// "Later" doesn't ask again until the launcher is started again, and goes on to the next offer.
const updateDlg = $('update-dlg');
const laterFor = new Set();  // offers put off in this run
let updatesFor = null;  // the install info of the last check, for the next offer after "Later"
let updatesManual = false;  // ... and whether that check was asked for
$('update-later').addEventListener('click', () => {
  laterFor.add(updateDlg.dataset.offer);
  updateDlg.close();
  if (updatesFor) showUpdates(updatesFor, updatesManual);
});
// a release's change log (its GitHub description, Markdown): "-" / "*" lines as a list, "#" lines as headings, the
// rest as paragraphs; plain text only (nothing from GitHub becomes HTML)
function renderNotes(md) {
  const body = $('update-notes-body');
  body.textContent = '';
  let list = null;
  for (const raw of (md || '').split(/\r?\n/)) {
    const line = raw.trim();
    if (!line) { list = null; continue; }
    const item = /^[-*]\s+(.*)$/.exec(line);
    if (item) {
      if (!list) { list = document.createElement('ul'); body.append(list); }
      const li = document.createElement('li');
      li.textContent = item[1].replace(/\*\*|`/g, '');
      list.append(li);
      continue;
    }
    list = null;
    const head = /^#+\s+(.*)$/.exec(line);
    const el = document.createElement(head ? 'h4' : 'p');
    el.textContent = (head ? head[1] : line).replace(/\*\*|`/g, '');
    body.append(el);
  }
  $('update-notes').hidden = !body.childNodes.length;
}
function askUpdate(key, title, text, action, run, notes) {  // 0: put off with "Later" in this run, not shown
  if (laterFor.has(key)) return false;
  updateDlg.dataset.offer = key;
  $('update-title').textContent = title;
  $('update-text').textContent = text;
  renderNotes(notes);
  const btn = $('update-btn');
  btn.textContent = action;
  btn.disabled = false;
  $('update-later').disabled = false;
  btn.onclick = run;
  if (!updateDlg.open) updateDlg.showModal();
  btn.focus();  // Enter takes the update
  return true;
}
// A newer launcher in the update popup (the Play screen's offers, and the home screen's before a build): true when it
// is shown, false when "Later" put it off in this run.
function offerLauncher(l) {
  if (l.sha256 && !l.portable && !LINUX) {
    // the release has its installer: downloaded, checked and started here; the launcher closes and comes back new
    return askUpdate('launcher ' + l.version, `Launcher ${l.version}`,
      `A new launcher is out: ${gb(l.size)} to download. The launcher closes, installs it and opens again; your game and saves stay.`,
      'Update', async () => {
        const btn = $('update-btn');
        btn.disabled = true;
        $('update-later').disabled = true;
        btn.textContent = 'Downloading…';
        try {
          await invoke('download_launcher_update', { version: l.version, url: l.url, sha256: l.sha256 });
          btn.textContent = 'Installing…';
          await invoke('run_launcher_update');
        } catch (e) {
          updateDlg.close();
          popup('Launcher update', String(e));
        }
      }, l.notes);
  }
  // the AppImage, the portable launcher, or a release without its installer: its page, by hand (on Linux the
  // portable text had been shown: an AppImage has no uninstaller either, 2026-11-19)
  const text = LINUX
    ? `A new launcher is out. Download YW4-Recomp-Launcher-${l.version}-x86_64.AppImage, make it executable and use it instead of this one; your game and saves stay.`
    : l.portable
      ? `A new launcher is out. Download YW4-Recomp-Launcher-${l.version}-portable.zip and unpack it over this folder; your game and saves stay.`
      : 'A new launcher is out. Download it and install it over this one; your game and saves stay.';
  return askUpdate('launcher ' + l.version, `Launcher ${l.version}`, text, 'Download', () => {
    updateDlg.close();
    invoke('open_release_page', { url: l.page });
  }, l.notes);
}

// Before a build there is no Play screen to offer updates on, and Settings (its Check now) is locked, so a newer
// launcher was never offered (owner, 2026-11-19): a launcher that can't build (a Linux one on Bazzite) stayed stuck.
// The home screen asks GitHub for the launcher alone; the game's newest code comes with the first build
// (newestGameCode). Null: none newer, no GitHub, or a launcher run from the repo.
async function newerLauncher() {
  try {
    const u = await invoke('check_updates', { install: options.install || '', built: '' });
    return (u && u.launcher) || null;
  } catch (e) { return null; }
}

// manual: asked for (Check now, Settings' Update), so GitHub is asked even with Check for updates off
async function showUpdates(info, manual) {
  let u = null;
  try {
    u = await invoke('check_updates', { install: inst.install, built: info.version || '', github: !!manual || autoUpdates() });
  } catch (e) { return; }
  updatesFor = info;
  updatesManual = !!manual;
  // an older version chosen from a file (owner, 2026-11-24): built like an update, and the popup says it is older
  const older = u.rebuild_older ? ` This is older than the game you play now (${builtVersion(info)}). Update in Settings goes back to the newest.` : '';
  if (u.rebuild && askUpdate('rebuild ' + u.rebuild, u.rebuild_older ? `Game ${u.rebuild} is installed` : `Game update ${u.rebuild} is ready`,
      'Rebuild the game to play it. It takes about 5 minutes; your saves stay as they are.' + older, 'Rebuild', async () => {
        updateDlg.close();
        choicesFromInstall();
        await loadOptions();
        show('build');
        startBuild('update');
      }, u.rebuild_notes)) return;
  if (u.launcher && offerLauncher(u.launcher)) return;
  if (u.game) {
    askUpdate('game ' + u.game.version, `Game update ${u.game.version}`,
      `A new version of the game is out: ${gb(u.game.size)} to download, then a rebuild of about 5 minutes.`, 'Update', async () => {
        const btn = $('update-btn');
        btn.disabled = true;
        $('update-later').disabled = true;
        btn.textContent = 'Downloading…';
        try {
          await invoke('download_game_update', { install: inst.install, version: u.game.version, url: u.game.url,
            sha256: u.game.sha256, notes: u.game.notes });
        } catch (e) {
          updateDlg.close();
          popup('Game update', String(e));
          return;
        }
        showUpdates(info, manual);  // now the rebuild question, in the same popup
      }, u.game.notes);
  }
}

const freeDlg = $('free');
$('free-btn').addEventListener('click', () => {
  $('free-title').textContent = `Free up ${gb(reclaimable)}?`;
  $('free-yes').textContent = `Free up ${gb(reclaimable)}`;
  freeDlg.showModal();
});
$('free-no').addEventListener('click', () => freeDlg.close());
$('free-yes').addEventListener('click', async () => {
  freeDlg.close();
  await invoke('free_space', { install: inst.install });
  if (onScreen('settings')) showSettings(); else showReady();
});

// the one-time offer: delete the player's originals (never the keys)
const origDlg = $('originals-dlg');
async function markOffered() {
  inst.originalsOffered = true;
  $('offer').hidden = true;
  try { await invoke('save_state', { state: inst }); } catch (e) { /* asked again next time */ }
}
$('offer-keep').addEventListener('click', markOffered);
$('offer-delete').addEventListener('click', async () => {
  const files = await invoke('originals', { state: inst });
  const list = $('originals-list');
  list.textContent = '';
  let total = 0;
  for (const f of files) { list.append(chip(`${f.path} · ${gb(f.size)}`)); total += f.size; }
  $('originals-yes').textContent = `Delete ${gb(total)}`;
  origDlg.showModal();
});
$('originals-no').addEventListener('click', () => origDlg.close());
$('originals-yes').addEventListener('click', async () => {
  origDlg.close();
  // offered again after a failure, so the player can retry
  try { await invoke('delete_originals', { state: inst }); markOffered(); } catch (e) { popup('Something went wrong', String(e)); }
});
renderFields();

// ---- the welcome popup, on launch until "Don't show this again" is ticked (remembered in this window's storage;
// moves to the launcher's settings file once it has one)
const welcome = $('welcome');
const HIDE = 'yw4.welcome.hidden';
const closeWelcome = () => {
  try { if ($('welcome-hide').checked) localStorage.setItem(HIDE, '1'); } catch (e) { /* not remembered */ }
  welcome.close();
};
$('welcome-close').addEventListener('click', closeWelcome);

// ---- start: a test switch can open a given screen without the popup (YW4_LAUNCHER_SCREEN, for screenshots)
(async () => {
  let screen = null;
  try { screen = invoke ? await invoke('start_screen') : null; } catch (e) { /* none */ }
  if (screen === 'check' || screen === 'build') {
    // tests: paths from YW4_LAUNCHER_PATHS (mode;id=path;...; "install=" sets the install folder), then run that screen
    const spec = (invoke ? await invoke('test_paths') : null) || '';
    const [m, ...pairs] = spec.split(';');
    if (m === 'files' || m === 'folders') mode = m;
    for (const p of pairs) {
      const i = p.indexOf('=');
      if (i <= 0) continue;
      if (p.slice(0, i) === 'install') options.install = p.slice(i + 1);
      else chosen[mode][p.slice(0, i)] = p.slice(i + 1);
    }
    document.querySelectorAll('.mode').forEach((b) => b.setAttribute('aria-checked', String(b.dataset.mode === mode)));
    renderFields();
    if (screen === 'check') { show('check'); runCheck(); return; }
    await loadOptions();  // the graphics card decides DLSS
    show('build');
    startBuild('first');
    return;
  }
  if (screen === 'files-ready') {  // screenshots of the ready state: example paths, nothing real is read
    Object.assign(chosen.files, { base: 'D:\\Switch\\Yo-kai Watch 4++ [BASE].nsp',
      update: 'D:\\Switch\\Yo-kai Watch 4++ 2.2.0 [UPD].nsp', keys: 'D:\\Switch\\keys' });
    renderFields();
    screen = 'files';
  }
  if (screen === 'options') { show('options'); loadOptions(); return; }
  if (screen === 'settings' || screen === 'cheats') {  // screenshots of Settings and Settings › Cheats › Manage
    try { inst = invoke ? await invoke('load_state') : null; } catch (e) { inst = null; }
    if (inst) {
      if (screen === 'cheats') await showCheats();
      else await showSettings();
      return;
    }
  }
  if (screen && screen !== 'ready') { show(screen); return; }
  // a built install: straight to Play (the welcome popup is for the first run)
  try { inst = invoke ? await invoke('load_state') : null; } catch (e) { inst = null; }
  syncSettingsButton();
  if (inst && inst.straightToGame) { await straightToGame(); return; }
  if (inst) { await fixSlashFolder(inst.install); showReady(); return; }
  show('home');
  // no game built yet: a newer launcher is asked for now (in the background, the welcome isn't held up) and offered
  // once the welcome is closed, not on top of it; not while a build runs (its Update would close the launcher)
  const launcherOffer = newerLauncher();
  const offerAfterWelcome = async () => {
    const l = await launcherOffer;
    if (!l || inst || updateDlg.open || onScreen('build')) return;
    updatesFor = null;  // "Later" ends here: no Play screen offers behind it
    offerLauncher(l);
  };
  let hidden = false;
  try { hidden = localStorage.getItem(HIDE) === '1'; } catch (e) { /* storage unavailable: show it */ }
  if (!hidden) {
    welcome.addEventListener('close', offerAfterWelcome, { once: true });
    welcome.showModal();
  } else offerAfterWelcome();
})();


// ---- Saves tab (saves.rs): the Diary slots, import from a zip / a folder / an emulator, export to a zip.
// Nothing keeps a backup: Import asks before it replaces anything, and Export is how a player keeps a copy.
let svInfo = null;                       // saves_list: slots, the Autosave, whether the game runs
const sv = { found: [], insp: null, set: 0, target: 1, pending: null };
const svEl = (tag, cls, text) => { const e = document.createElement(tag); if (cls) e.className = cls; if (text != null) e.textContent = text; return e; };
const svArgs = () => ({ install: inst.install, saves: inst.saves || 'install' });

function svSlotRow(s) {
  const li = svEl('li', 'sv-row' + (s.used ? '' : ' sv-empty'));
  li.append(svEl('span', 'sv-n', String(s.n)));
  const info = svEl('span', 'sv-info');
  const b = svEl('b', null, s.name);
  if (s.last) b.append(svEl('span', 'use-tag used', 'Last played'));
  info.append(b);
  if (s.line) info.append(svEl('small', null, s.line));
  li.append(info);
  if (s.used) {
    const acts = svEl('span', 'sv-acts');
    const x = svEl('button', 'btn small', 'Export');
    x.type = 'button'; x.setAttribute('aria-label', 'Export slot ' + s.n);
    x.addEventListener('click', () => svExport(s.n));
    const del = svEl('button', 'btn small sv-del', 'Delete');
    del.type = 'button'; del.setAttribute('aria-label', 'Delete slot ' + s.n);
    del.disabled = !!(svInfo && svInfo.running);
    del.addEventListener('click', () => svDelete(s));
    acts.append(x, del); li.append(acts);
  }
  return li;
}

async function loadSaves(done) {
  if (!inst || !invoke) return;
  let info;
  try { info = await invoke('saves_list', svArgs()); } catch (e) { popup('Saves', String(e)); return; }
  svInfo = info;
  $('sv-done').textContent = done || '';
  $('sv-running').hidden = !info.running;
  $('sv-import').disabled = info.running;
  const slots = $('sv-slots');
  slots.replaceChildren(...info.slots.map(svSlotRow));
  const ab = $('sv-auto-block'), au = $('sv-auto');
  ab.hidden = !info.autosave;
  au.replaceChildren();
  if (info.autosave) {
    const a = info.autosave;
    const li = svEl('li', 'sv-row sv-auto');
    li.append(svEl('span', 'sv-n', 'A'));
    const i = svEl('span', 'sv-info');
    i.append(svEl('b', null, a.name + ' \u00b7 slot ' + a.owner + "'s game"));
    if (a.line) i.append(svEl('small', null, a.line));
    li.append(i);
    const acts = svEl('span', 'sv-acts');
    const x = svEl('button', 'btn small', 'Export');
    x.type = 'button'; x.setAttribute('aria-label', 'Export the Autosave with slot ' + a.owner);
    x.addEventListener('click', () => svExport(a.owner));
    acts.append(x); li.append(acts); au.append(li);
  }
}
window.addEventListener('focus', () => { const p = document.querySelector('[data-panel="saves"]'); if (p && !p.hidden) loadSaves($('sv-done').textContent); });

async function svExport(slot) {
  try {
    const p = await invoke('saves_export', { ...svArgs(), slot: slot || null });
    if (p) $('sv-done').textContent = 'Exported to ' + p;
  } catch (e) { popup('Export', String(e)); }
}
$('sv-export-all').addEventListener('click', () => svExport(null));

function svError(text, canBack) {
  $('sv-err-text').textContent = text;
  $('sv-err-title').textContent = canBack ? "Can't import this" : 'The import stopped';
  $('sv-err-back').hidden = !canBack;
  $('sv-err-dlg').showModal();
}
$('sv-err-ok').addEventListener('click', () => { $('sv-err-dlg').close(); invoke('saves_cleanup'); });
$('sv-err-back').addEventListener('click', () => { $('sv-err-dlg').close(); $('sv-src-dlg').showModal(); });

// step 1: drop or choose a save (saves_inspect tells what it is), or one found in an emulator on this PC
$('sv-import').addEventListener('click', async () => {
  if (!svInfo || svInfo.running) return;
  try { sv.found = await invoke('saves_find_emulators'); } catch (e) { sv.found = []; }
  $('sv-found-box').hidden = !sv.found.length;
  $('sv-found').replaceChildren(...sv.found.map((f) => {
    const b = svEl('button', 'sv-found'); b.type = 'button';
    b.append(svEl('b', null, f.label), svEl('small', null, f.line));
    b.addEventListener('click', () => svTake(f.path));
    return b;
  }));
  $('sv-src-dlg').showModal();
});
$('sv-src-no').addEventListener('click', () => { $('sv-src-dlg').close(); invoke('saves_cleanup'); });
for (const kind of ['file', 'folder']) {
  $('sv-choose-' + kind).addEventListener('click', async () => {
    const path = await invoke('saves_choose', { kind });
    if (path) svTake(path);
  });
}

async function svTake(path) {
  if (sv.busy) return;
  sv.busy = true;
  $('sv-drop').classList.add('busy');
  try {
    sv.insp = await invoke('saves_inspect', { path });
  } catch (e) { $('sv-src-dlg').close(); svError(String(e), true); return; } finally {
    sv.busy = false;
    $('sv-drop').classList.remove('busy');
  }
  $('sv-src-dlg').close();
  sv.set = 0;
  const free = svInfo.slots.find((s) => !s.used);
  sv.target = free ? free.n : 1;
  $('sv-auto-on').checked = false; $('sv-sys-on').checked = false;
  svPick();
}

// Files dropped on the window: Tauri gives their paths (the page's own drop event has none). Anywhere on the window
// counts while the import popup is open.
if (T && T.webview) {
  T.webview.getCurrentWebview().onDragDropEvent(({ payload: p }) => {
    const on = $('sv-src-dlg').open;
    $('sv-drop').classList.toggle('over', on && (p.type === 'enter' || p.type === 'over'));
    if (on && p.type === 'drop' && p.paths.length) svTake(p.paths[0]);
  });
}

// step 2: which slot, and what else to replace
function svPick() {
  const insp = sv.insp, set = insp.sets[sv.set];
  $('sv-prev-n').textContent = (set.name[0] || '?').toUpperCase();
  $('sv-prev-name').textContent = set.name;
  $('sv-prev-line').textContent = set.line + ' \u00b7 ' + insp.from + (set.ps4 ? ' \u00b7 PS4 save, converted on import' : '');
  const which = $('sv-which');
  $('sv-which-box').hidden = insp.sets.length < 2;
  which.replaceChildren(...insp.sets.map((x) => {
    const b = svEl('button', 'pick', x.n + ' \u00b7 ' + x.name); b.type = 'button';
    b.setAttribute('aria-pressed', String(x.index === sv.set));
    b.addEventListener('click', () => { sv.set = x.index; $('sv-auto-on').checked = false; svPick(); });
    return b;
  }));
  $('sv-target').replaceChildren(...svInfo.slots.map((s) => {
    const b = svEl('button', 'pick', s.n + ' \u00b7 ' + s.name); b.type = 'button';
    b.setAttribute('aria-pressed', String(s.n === sv.target));
    b.addEventListener('click', () => { sv.target = s.n; svPick(); });
    return b;
  }));
  const hasAuto = insp.autosave === sv.set, hasSys = insp.system && !set.ps4;  // system data is the console's: never from a PS4
  $('sv-auto-row').hidden = !hasAuto; $('sv-sys-row').hidden = !hasSys;
  if (!hasAuto) $('sv-auto-on').checked = false;
  $('sv-auto-note').textContent = svInfo.autosave ? "now slot " + svInfo.autosave.owner + "'s" : 'none yet';
  $('sv-also-box').hidden = !hasAuto && !hasSys;
  if (!$('sv-pick-dlg').open) $('sv-pick-dlg').showModal();
}
$('sv-pick-back').addEventListener('click', () => { $('sv-pick-dlg').close(); $('sv-src-dlg').showModal(); });
$('sv-pick-go').addEventListener('click', () => {
  const insp = sv.insp, set = insp.sets[sv.set], slot = svInfo.slots[sv.target - 1];
  const auto = !$('sv-auto-row').hidden && $('sv-auto-on').checked, sys = !$('sv-sys-row').hidden && $('sv-sys-on').checked;
  sv.pending = { auto, sys };
  const loses = [];
  if (auto && svInfo.autosave) loses.push('The Autosave (now slot ' + svInfo.autosave.owner + "'s) is replaced.");
  if (sys && svInfo.system) loses.push('System data is replaced.');
  if (!slot.used && !loses.length) { svRun(); return; }
  $('sv-pick-dlg').close();
  $('sv-replace-title').textContent = slot.used ? 'Replace slot ' + sv.target + '?' : 'Replace saved data?';
  document.querySelector('.sv-swap').hidden = !slot.used;
  $('sv-old-name').textContent = slot.name; $('sv-old-line').textContent = slot.line;
  $('sv-new-name').textContent = set.name; $('sv-new-line').textContent = set.line;
  $('sv-replace-also').textContent = loses.join(' ');
  $('sv-replace-also').hidden = !loses.length;
  $('sv-replace-dlg').showModal();
});
$('sv-replace-no').addEventListener('click', () => { $('sv-replace-dlg').close(); $('sv-pick-dlg').showModal(); });
$('sv-replace-yes').addEventListener('click', () => { $('sv-replace-dlg').close(); svRun(); });

async function svRun() {
  const { auto, sys } = sv.pending;
  $('sv-pick-dlg').close();
  let msg;
  try {
    msg = await invoke('saves_import', { ...svArgs(), source: sv.insp.source, set: sv.set, target: sv.target, autosave: auto, system: sys });
  } catch (e) { svError(String(e), false); return; }
  await loadSaves(msg);
}

// Delete a slot: a confirm first, nothing is kept (the Autosave stays, as in the game)
let svDel = null;
function svDelete(s) {
  svDel = s;
  $('sv-del-title').textContent = 'Delete slot ' + s.n + '?';
  $('sv-del-text').textContent = s.name + ', ' + s.line.split(' \u00b7 ')[0] + ". This can't be undone. Export it first to keep a copy.";
  const a = svInfo.autosave && svInfo.autosave.owner === s.n;
  $('sv-del-auto').textContent = a ? "The Autosave (this slot's game) is kept." : '';
  $('sv-del-auto').hidden = !a;
  $('sv-del-dlg').showModal();
}
$('sv-del-no').addEventListener('click', () => $('sv-del-dlg').close());
$('sv-del-yes').addEventListener('click', async () => {
  $('sv-del-dlg').close();
  let msg;
  try { msg = await invoke('saves_delete', { ...svArgs(), slot: svDel.n }); } catch (e) { popup('Delete', String(e)); return; }
  await loadSaves(msg);
});
