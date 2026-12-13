// Saved extractions (written by the firmware, ShotLog.h): /shots/index.csv lists
// them, /shots/<id>.json holds one. #<id> in the URL opens that shot.

const $ = (id) => document.getElementById(id);
const fmt = (v, d) => (v == null || v === '' || isNaN(v) ? '--' : Number(v).toFixed(d));

function when(epoch, id) {
  if (!epoch || epoch === '0') return `Extração #${id}`;
  const d = new Date(epoch * 1000);
  const day = d.toLocaleDateString('pt-BR', { day: '2-digit', month: '2-digit', year: '2-digit' });
  const time = d.toLocaleTimeString('pt-BR', { hour: '2-digit', minute: '2-digit' });
  return `${day} · ${time}`;
}

function notice(text) {
  $('notice').hidden = !text;
  $('noticeText').textContent = text || '';
}

// ---- List --------------------------------------------------------------------
let shots = [];

async function loadList() {
  try {
    const res = await fetch('/shots/index.csv', { cache: 'no-store' });
    if (!res.ok) throw new Error(res.status);
    const lines = (await res.text()).trim().split('\n');
    const cols = lines.shift().split(',');
    shots = lines
      .map((l) => Object.fromEntries(l.split(',').map((v, i) => [cols[i], v])))
      .filter((s) => s.id)
      .reverse();
  } catch {
    shots = [];
  }
}

function renderList() {
  $('title').textContent = 'Histórico';
  $('back').href = '/';
  $('detail').hidden = true;
  const list = $('list');
  list.hidden = false;
  list.innerHTML = '';
  notice(shots.length ? '' : 'Nenhuma extração salva ainda. Elas aparecem aqui quando a alavanca é desligada.');
  for (const s of shots) {
    const a = document.createElement('a');
    a.className = 'shot';
    a.href = '#' + s.id;
    const w = s.weight === '' ? '--' : fmt(s.weight, 1);
    a.innerHTML = `
      <div class="shot-weight">${w}<span class="unit">g</span></div>
      <div class="shot-meta">
        <div class="shot-when"></div>
        <div class="shot-sub">${fmt(s.duration, 0)} s · ${fmt(s.peakPressure, 1)} bar máx · alvo ${fmt(s.target, 0)} g</div>
      </div>
      <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M9 5l7 7-7 7" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"/></svg>`;
    a.querySelector('.shot-when').textContent = when(Number(s.epoch), s.id);
    list.appendChild(a);
  }
}

// ---- One shot ----------------------------------------------------------------
let current = null;

function toChartSamples(shot) {
  // [t s, w g|null, p, T, pump] -> {t ms, g, f}; flow smoothed as on the live screen
  const out = [];
  let flow = 0, prev = null;
  for (const [t, w] of shot.samples) {
    if (w == null) continue;
    if (prev) {
      const dt = t - prev.t;
      if (dt > 0) flow = flow * 0.8 + Math.max((w - prev.w) / dt, 0) * 0.2;
    }
    prev = { t, w };
    out.push({ t: t * 1000, g: w, f: flow });
  }
  return out;
}

async function renderDetail(id) {
  $('list').hidden = true;
  $('back').href = '#';
  $('title').textContent = 'Extração';
  try {
    const res = await fetch(`/shots/${id}.json`, { cache: 'no-store' });
    if (!res.ok) throw new Error(res.status);
    current = await res.json();
  } catch {
    notice(`Não consegui abrir a extração #${id}.`);
    return;
  }
  notice('');
  const s = current, r = s.recipe;
  const stop = s.pumpStop || s.duration;
  const temps = s.samples.map((x) => x[3]).filter((x) => x != null);

  $('dDate').textContent = when(s.epoch, s.id).toUpperCase();
  $('dWeight').textContent = fmt(s.weight, 1);
  $('dTarget').textContent = fmt(r.targetWeight, 0);
  $('dTime').textContent = fmt(stop, 0);
  $('dFlow').textContent = s.weight != null && stop > 0 ? fmt(s.weight / stop, 1) : '--';
  $('dPressure').textContent = fmt(s.peakPressure, 1);
  $('dTemp').textContent = temps.length ? fmt(temps.reduce((a, b) => a + b, 0) / temps.length, 0) : '--';

  const rows = [
    ['Temperatura', `${fmt(r.brewTemp, 0)} °C`],
    ['Pressão', `${r.pressure} bar`],
    ['Pré-infusão', `${r.preinfusion} s a ${r.prePressure} bar`],
    ['Bloom', `${r.bloom} s`],
    ['Peso alvo', `${fmt(r.targetWeight, 0)} g (corta ${fmt(r.weightOffset, 0)} g antes)`],
    ['Duração total', `${fmt(s.duration, 1)} s`],
  ];
  $('dRecipe').innerHTML = rows
    .map(([k, v]) => `<div class="row row-ro"><span class="row-label">${k}</span><span class="row-value">${v}</span></div>`)
    .join('');

  $('detail').hidden = false;
  draw();
}

function draw() {
  if (current && !$('detail').hidden) drawExtraction($('chart'), toChartSamples(current), current.recipe.targetWeight);
}

// ---- Routing -----------------------------------------------------------------
async function route() {
  const id = location.hash.slice(1);
  if (id) renderDetail(id);
  else { current = null; renderList(); }
}

window.addEventListener('hashchange', route);
window.addEventListener('resize', draw);
matchMedia('(prefers-color-scheme: dark)').addEventListener('change', draw);
fetch('/setTime?epoch=' + Math.floor(Date.now() / 1000)).catch(() => {});
loadList().then(route);
