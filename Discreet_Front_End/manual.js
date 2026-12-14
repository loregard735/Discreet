// Manual ("analog") pressure. The dial is an encoder: dragging turns it by as much
// as the finger moves along the arc, so touching it never jumps the pressure.
// The machine runs the shot at whatever the dial says (GET /manual?bar=).
const $ = (id) => document.getElementById(id);
const MAX = 9;
const CX = 160, CY = 170, R = 130;   // the arc in the SVG's viewBox

let bar = 0;              // dial position, bar
let lastLocal = 0;        // when the dial last moved here (the poll leaves it alone a while)
let running = false;

// ---- Dial drawing --------------------------------------------------------------
const angleOf = (v) => Math.PI * (1 - v / MAX);   // 0 bar on the left, 9 on the right
const pointOf = (v, r = R) => [CX + r * Math.cos(angleOf(v)), CY - r * Math.sin(angleOf(v))];

(function drawTicks() {
  const g = $('ticks');
  const ns = 'http://www.w3.org/2000/svg';
  for (let v = 0; v <= MAX; v += 0.5) {
    const major = Number.isInteger(v);
    const [x1, y1] = pointOf(v, R - 16);
    const [x2, y2] = pointOf(v, R - (major ? 26 : 21));
    const l = document.createElementNS(ns, 'line');
    l.setAttribute('x1', x1); l.setAttribute('y1', y1);
    l.setAttribute('x2', x2); l.setAttribute('y2', y2);
    l.setAttribute('class', major ? 'tick major' : 'tick');
    g.appendChild(l);
    if (major) {
      const [tx, ty] = pointOf(v, R - 38);
      const t = document.createElementNS(ns, 'text');
      t.setAttribute('x', tx); t.setAttribute('y', ty + 4);
      t.setAttribute('class', 'tick-label');
      t.textContent = v;
      g.appendChild(t);
    }
  }
})();

const fill = $('dialFill');
const fillLen = fill.getTotalLength();
fill.style.strokeDasharray = fillLen;

function drawDial() {
  const [x, y] = pointOf(bar);
  $('knob').setAttribute('cx', x);
  $('knob').setAttribute('cy', y);
  fill.style.strokeDashoffset = fillLen * (1 - bar / MAX);
  $('setValue').textContent = bar.toFixed(1);
  $('dial').setAttribute('aria-valuenow', bar.toFixed(1));
  $('dial').setAttribute('aria-valuetext', bar.toFixed(1) + ' bar');
}

function drawMeasured(p) {
  const [x, y] = pointOf(Math.min(Math.max(p, 0), MAX));
  $('measured').setAttribute('cx', x);
  $('measured').setAttribute('cy', y);
}

// ---- Setting the pressure -------------------------------------------------------
let sendTimer = null, lastSent = null;

function send() {
  sendTimer = null;
  const v = bar.toFixed(1);
  if (v === lastSent) return;
  lastSent = v;
  fetch('/manual?bar=' + v).catch((err) => console.error('Manual failed', err));
}

function setBar(v, now) {
  const before = bar;
  bar = Math.round(Math.min(Math.max(v, 0), MAX) * 10) / 10;
  lastLocal = performance.now();
  drawDial();
  // A tick in the hand at every half bar, like the detents of an encoder
  if (Math.floor(before * 2) !== Math.floor(bar * 2) && navigator.vibrate) navigator.vibrate(4);
  if (now) { clearTimeout(sendTimer); send(); }
  else if (!sendTimer) sendTimer = setTimeout(send, 80);   // at most ~12 a second while turning
}

// ---- Encoder input --------------------------------------------------------------
const dial = $('dial');
const svg = dial.querySelector('svg');
let drag = null;   // {id, angle, value}

// Angle of a pointer around the arc's centre, 0 (right) to π (left); below the
// centre it sticks to the nearer end.
function pointerAngle(e) {
  const r = svg.getBoundingClientRect();
  const x = (e.clientX - r.left) * 320 / r.width - CX;
  const y = CY - (e.clientY - r.top) * 190 / r.height;
  if (y < 0) return x >= 0 ? 0 : Math.PI;
  return Math.atan2(y, x);
}

dial.addEventListener('pointerdown', (e) => {
  drag = { id: e.pointerId, angle: pointerAngle(e), value: bar };
  dial.setPointerCapture(e.pointerId);
  dial.classList.add('turning');
  e.preventDefault();
});

dial.addEventListener('pointermove', (e) => {
  if (!drag || e.pointerId !== drag.id) return;
  const a = pointerAngle(e);
  // Turning right (clockwise) lowers the angle and raises the pressure
  drag.value += (drag.angle - a) / Math.PI * MAX;
  drag.value = Math.min(Math.max(drag.value, 0), MAX);
  drag.angle = a;
  setBar(drag.value);
});

function endDrag(e) {
  if (!drag || e.pointerId !== drag.id) return;
  drag = null;
  dial.classList.remove('turning');
  setBar(bar, true);
}
dial.addEventListener('pointerup', endDrag);
dial.addEventListener('pointercancel', endDrag);

dial.addEventListener('wheel', (e) => {
  e.preventDefault();
  setBar(bar + (e.deltaY < 0 ? 0.1 : -0.1));
}, { passive: false });

dial.addEventListener('keydown', (e) => {
  const step = { ArrowUp: 0.1, ArrowRight: 0.1, ArrowDown: -0.1, ArrowLeft: -0.1, PageUp: 1, PageDown: -1 }[e.key];
  if (e.key === 'Home') { setBar(0, true); e.preventDefault(); }
  else if (e.key === 'End') { setBar(MAX, true); e.preventDefault(); }
  else if (step) { setBar(bar + step); e.preventDefault(); }
});

// The +/- buttons repeat while held
for (const [id, step] of [['minus', -0.1], ['plus', 0.1]]) {
  const b = $(id);
  let t = null;
  const stop = () => { clearTimeout(t); clearInterval(t); t = null; };
  b.addEventListener('pointerdown', (e) => {
    e.preventDefault();
    setBar(bar + step, true);
    t = setTimeout(() => { t = setInterval(() => setBar(bar + step), 90); }, 400);
  });
  for (const ev of ['pointerup', 'pointerleave', 'pointercancel']) b.addEventListener(ev, stop);
}

// ---- Manual mode on/off ---------------------------------------------------------
$('manualOn').addEventListener('change', async (e) => {
  const want = e.target.checked;
  e.target.dataset.sent = '1';
  try {
    const r = await fetch(`/manual?on=${want ? 1 : 0}&bar=${bar.toFixed(1)}`);
    if (!r.ok) { alert('Não deu: ' + (await r.text())); e.target.checked = !want; }
  } catch (err) {
    console.error('Manual failed', err);
    e.target.checked = !want;
  } finally {
    setTimeout(() => delete e.target.dataset.sent, 400);
  }
});

// ---- Polling ----------------------------------------------------------------------
const fmt = (v, n) => (v == null || isNaN(v) ? '--' : Number(v).toFixed(n));
let first = true;

function render(d) {
  running = !!d.running;
  $('pressure').textContent = fmt(d.pressure, 1);
  $('weight').textContent = d.scaleOn ? fmt(d.weight, 1) : '--';
  $('time').textContent = fmt((d.shotMs || 0) / 1000, 1);
  drawMeasured(d.pressure || 0);

  const sw = $('manualOn');
  if (!sw.dataset.sent) sw.checked = !!d.manual;
  sw.disabled = d.shotMs > 0;   // on/off only between shots
  document.body.classList.toggle('manual-on', !!d.manual);

  // The machine's dial wins, unless it was just moved here
  if (first || (!drag && performance.now() - lastLocal > 800 && d.manualBar != null)) {
    bar = Math.round(d.manualBar * 10) / 10;
    lastSent = bar.toFixed(1);
    drawDial();
    first = false;
  }

  let text;
  if (!d.manual) text = d.shotMs > 0 ? 'Extração em andamento com a receita: o modo manual liga no próximo shot.'
                                    : 'Ligue o modo manual: a próxima extração segue o dial.';
  else if (d.running) text = 'Extraindo: a pressão segue o dial. Para no peso alvo (' + fmt(d.targetweight - d.weightoffset, 1) + ' g).';
  else if (d.shotMs > 0) text = 'Peso alvo atingido.';
  else text = 'Pronto: ligue a extração na máquina.';
  $('noticeText').textContent = text;
}

async function poll() {
  try {
    const d = await (await fetch('/getValues', { cache: 'no-store' })).json();
    render(d);
  } catch (err) {
    console.error('Poll failed', err);
  } finally {
    setTimeout(poll, 200);
  }
}

drawDial();
poll();
