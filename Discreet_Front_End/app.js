// Brew screen in the style of the brewscale app. Polls /getValues like scripts.js
// and draws the extraction (weight, flow, pressure, temperature) of the current shot on a canvas.

const $ = (id) => document.getElementById(id);
const fmt = (v, d) => (v == null || isNaN(v) ? '--' : Number(v).toFixed(d));

// ---- Shot tracking -----------------------------------------------------------
// The firmware has no "shot running" flag: actime counts up during a shot and
// keeps its last value afterwards. A shot is running while actime moves; a new
// one starts when actime goes back down (or leaves 0).
const shot = { running: false, start: 0, lastActime: null, lastChange: 0, samples: [] };
let flow = 0;           // g/s, smoothed
let prevW = null, prevT = 0;

function trackShot(d, now) {
  const a = d.actime || 0;
  if (shot.lastActime === null) {   // first poll: an old shot's time is not a new shot
    shot.lastActime = a;
    return;
  }
  if (a !== shot.lastActime) {
    if (a > 0 && (!shot.running || a < shot.lastActime)) {   // shot started (or page opened mid-shot)
      shot.samples = [];
      shot.start = now - a * 1000;
      flow = 0;
    }
    shot.running = a > 0;
    shot.lastChange = now;
    shot.lastActime = a;
  } else if (shot.running && now - shot.lastChange > 1500) {
    shot.running = false;
  }
}

function trackFlow(w, now) {
  if (prevW !== null && now > prevT) {
    const inst = ((w - prevW) * 1000) / (now - prevT);
    flow = flow * 0.8 + Math.max(inst, 0) * 0.2;
  }
  prevW = w; prevT = now;
}

// ---- Rendering ---------------------------------------------------------------
function render(d) {
  const ble = d.scaleBattery !== undefined;        // battery/name only come from the Bluetooth scale
  const w = d.scaleOn ? d.weight : null;
  const target = d.profile && d.profileTarget != null ? d.profileTarget : d.targetweight;
  const weightStop = d.weightStop !== false;   // older firmware has no switch

  $('weight').textContent = fmt(w, 1);
  $('target').textContent = fmt(target, 0);
  $('progress').style.width = (w != null && target > 0 ? Math.min(Math.max(w / target, 0), 1) * 100 : 0) + '%';

  const hero = $('hero');
  const done = weightStop && !shot.running && w != null && target > 0 && w >= target && shot.samples.length > 0;
  hero.classList.toggle('running', shot.running);
  hero.classList.toggle('done', done);
  $('heroLabel').textContent = done ? 'NO ALVO'
    : shot.running && d.phase >= 0 ? `FASE ${d.phase + 1}/${d.phases} · ${d.phaseName || ''}` : 'PESO';

  $('time').textContent = d.actime ?? 0;
  $('time').parentElement.classList.toggle('accent', shot.running);
  $('flow').textContent = fmt(w != null ? flow : null, 1);
  $('pressure').textContent = fmt(d.pressure, 1);
  $('temp').textContent = fmt(d.temp, 0);

  // Top chips
  $('sourceDot').classList.toggle('on', !!d.scaleOn);
  $('sourceText').textContent = d.scaleOn ? ((ble && d.scaleName) || 'Balança') : 'Sem balança';
  const bat = $('batteryChip');
  bat.hidden = !ble;
  if (ble) {
    $('batteryText').textContent = d.scaleBattery + '%';
    $('batteryFill').setAttribute('width', Math.max(1, 12 * d.scaleBattery / 100));
    bat.classList.toggle('low', d.scaleBattery < 20);
  }

  $('targetRow').hidden = !weightStop;
  $('heroTarget').hidden = !weightStop;

  // Notice while there is no weight
  $('notice').hidden = !!d.scaleOn || d.bleScale === false;
  const scaleSearchDeferred = d.scaleWaitS !== undefined && !scaleSearchAsked;
  $('noticeSpinner').hidden = scaleSearchDeferred;
  $('scaleSearchBtn').hidden = !scaleSearchDeferred;
  $('noticeText').textContent = scaleSearchDeferred
    ? `A balança é procurada em ${Math.ceil(d.scaleWaitS / 60)} min.`
    : 'Procurando a balança… ligue-a (e desligue o Bluetooth do celular).';

  $('replayBanner').hidden = !d.replay;
  if (d.replay) $('replayText').textContent = `Replay armado: ${d.replay}`;

  const steam = d.steamMode;
  $('brewBtn').classList.toggle('selected', !steam);
  $('steamBtn').classList.toggle('selected', steam);

  // Recipe (a field being typed in is left alone)
  showField('setpoint', fmt(d.setpoint, 0));
  $('setpoint').disabled = steam;   // in steam mode it shows the steam temperature
  showField('pressuresetpoint', d.pressuresetpoint);
  showField('preinftime', d.preinftime);
  showField('prepressure', d.prepressure);
  showField('targetweight', Number.isInteger(+target) ? fmt(target, 0) : fmt(target, 1));
  showField('bloomtime', d.bloomtime);
  renderProfile(d);
}

// ---- Shot profile ------------------------------------------------------------
// The profiles are made in the profile editor (a page of its own); here only the
// one used for the next shot is picked. With a profile, the classic rows are hidden.
let profileNames = null;

async function loadProfiles() {
  try {
    const r = await (await fetch('/profiles', { cache: 'no-store' })).json();
    profileNames = r.names || [];
    const sel = $('profileSelect');
    sel.length = 1;
    for (const n of profileNames) sel.add(new Option(n, n));
    sel.value = r.active || '';
    if (r.error) console.warn('profiles.json:', r.error);
  } catch (err) {
    console.error('Profiles failed', err);
  }
}

function renderProfile(d) {
  const sel = $('profileSelect');
  const name = d.profile || '';
  // A profile saved in the editor after this page loaded: fetch the list again
  if (profileNames && name && !profileNames.includes(name)) { profileNames = null; loadProfiles(); }
  if (document.activeElement !== sel && !sel.dataset.sent) sel.value = name;
  sel.disabled = shot.running;
  for (const r of document.querySelectorAll('.row.classic')) r.hidden = !!name;
  $('profileInfo').hidden = !name;
  if (name) {
    $('profileInfoText').textContent = `${d.phases} fases · alvo ${fmt(d.profileTarget, 0)} g`
      + (d.profileTarget !== d.targetweight ? ' (do profile)' : '');
  }
}

$('profileSelect').addEventListener('change', async (e) => {
  const sel = e.target;
  sel.dataset.sent = '1';
  try {
    const r = await fetch('/selectProfile?name=' + encodeURIComponent(sel.value));
    if (!r.ok) alert('Não deu para usar este profile: ' + (await r.text()));
  } catch (err) {
    console.error('Select failed', err);
  } finally {
    setTimeout(() => delete sel.dataset.sent, 400);
  }
});

function showField(id, value) {
  const el = $(id);
  if (document.activeElement !== el && !el.dataset.sent) el.value = value;
}

// ---- Typed recipe values -----------------------------------------------------
// Sent on Enter or when the field loses focus; the machine clamps the value to its
// range and saves the recipe for the next boot a few seconds later.
for (const el of document.querySelectorAll('.row-input')) {
  let before = '';
  el.addEventListener('focus', () => { before = el.value; el.select(); });
  el.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') el.blur();
    if (e.key === 'Escape') { el.value = before; el.blur(); }
  });
  el.addEventListener('change', () => {
    const v = parseFloat(el.value.replace(',', '.'));
    if (isNaN(v)) { el.value = before; return; }
    // Keep showing the typed value until the next poll has the machine's
    el.dataset.sent = '1';
    fetch(`/adjust?var=${el.dataset.var}&val=${v}&abs=1`)
      .catch((err) => console.error('Adjust failed', err))
      .finally(() => setTimeout(() => delete el.dataset.sent, 400));
  });
}

// ---- Chart (shotchart.js) ------------------------------------------------------
const drawChart = (target) => drawExtraction($('chart'), shot.samples, target);

// ---- Polling -----------------------------------------------------------------
let lastTarget = 0;

async function poll() {
  try {
    const res = await fetch('/getValues', { cache: 'no-store' });
    const d = await res.json();
    const now = performance.now();
    trackShot(d, now);
    if (d.scaleOn) trackFlow(d.weight, now);
    if (shot.running) {
      shot.samples.push({ t: now - shot.start, g: d.scaleOn ? d.weight : null, f: flow, p: d.pressure, T: d.temp });
    }
    lastTarget = d.profile && d.profileTarget != null ? d.profileTarget : d.targetweight;
    render(d);
    drawChart(lastTarget);
  } catch (err) {
    console.error('Poll failed', err);
  } finally {
    setTimeout(poll, 250);
  }
}

let scaleSearchAsked = false;
function searchScale() {
  scaleSearchAsked = true;
  fetch('/scaleSearch', { method: 'POST' }).catch((err) => {
    scaleSearchAsked = false;
    console.error('Scale search failed', err);
  });
}

function cancelReplay() {
  $('replayCancelBtn').disabled = true;
  fetch('/replay?cancel=1', { cache: 'no-store' })
    .catch(err => console.error('Replay cancel failed', err))
    .finally(() => { $('replayCancelBtn').disabled = false; });
}

function adjust(variable, value) {
  fetch(`/adjust?var=${variable}&val=${value}`).catch((err) => console.error('Adjust failed', err));
}

// The machine has no clock: give it the phone's, so saved shots get a date.
fetch('/setTime?epoch=' + Math.floor(Date.now() / 1000)).catch(() => {});

window.addEventListener('resize', () => drawChart(lastTarget));
matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => drawChart(lastTarget));
loadProfiles();
poll();
