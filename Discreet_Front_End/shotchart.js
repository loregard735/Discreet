const css = (v) => getComputedStyle(document.documentElement).getPropertyValue(v).trim();

const GRID_STEPS = 4;
const GRAMS_STEP = 20;        // left axis top: a multiple of this, so each grid step is round
const RIGHT_MIN_TOP = 12;     // bar / g/s
const TEMP_MIN_SPAN_C = 6;

function drawExtraction(canvas, samples, targetGrams) {
  const dpr = window.devicePixelRatio || 1;
  const W = canvas.clientWidth, H = canvas.clientHeight;
  if (canvas.width !== W * dpr) { canvas.width = W * dpr; canvas.height = H * dpr; }
  const g = canvas.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, W, H);

  const weighed = samples.filter((p) => p.g != null);
  const hasWeight = weighed.length > 0;
  const temps = samples.map((p) => p.T).filter((v) => v != null && !isNaN(v));

  const L = hasWeight ? 30 : 8, R = 28, B = 18, w = W - L - R, h = H - B;
  const tMax = Math.max(30, Math.ceil((samples.length ? samples[samples.length - 1].t : 0) / 10000) * 10);
  const gMax = Math.ceil((Math.max(18, targetGrams || 0, ...weighed.map((p) => p.g)) * 1.1) / GRAMS_STEP) * GRAMS_STEP;
  const rMax = Math.ceil(Math.max(RIGHT_MIN_TOP, ...samples.map((p) => Math.max(p.f || 0, p.p || 0))) / GRID_STEPS) * GRID_STEPS;
  const X = (t) => L + (t / 1000 / tMax) * w;
  const Yg = (v) => h - (Math.max(v, 0) / gMax) * h;
  const Yr = (v) => h - (Math.min(Math.max(v, 0), rMax) / rMax) * h;

  const primary = css('--primary'), tertiary = css('--tertiary');
  const pressureColor = css('--chart-pressure'), tempColor = css('--chart-temp');
  g.font = '10px system-ui, sans-serif';
  g.fillStyle = css('--on-surface-variant');
  g.strokeStyle = css('--outline-variant');
  g.lineWidth = 1;
  for (let i = 0; i <= GRID_STEPS; i++) {
    const y = (h * i) / GRID_STEPS;
    g.globalAlpha = 0.6;
    g.beginPath(); g.moveTo(L, y + 0.5); g.lineTo(L + w, y + 0.5); g.stroke();
    g.globalAlpha = 1;
    g.textAlign = 'left';
    if (hasWeight) g.fillText(Math.round((gMax * (GRID_STEPS - i)) / GRID_STEPS), 0, Math.max(y + 3, 9));
    g.fillText(String((rMax * (GRID_STEPS - i)) / GRID_STEPS), L + w + 4, Math.max(y + 3, 9));
  }
  const tick = tMax > 120 ? 30 : 10;
  g.textAlign = 'center';
  for (let t = 0; t <= tMax; t += tick) g.fillText(t + 's', L + (t / tMax) * w, H - 4);

  if (hasWeight && targetGrams > 0) {
    g.save();
    g.strokeStyle = primary; g.globalAlpha = 0.55; g.lineWidth = 1.5; g.setLineDash([10, 8]);
    g.beginPath(); g.moveTo(L, Yg(targetGrams)); g.lineTo(L + w, Yg(targetGrams)); g.stroke();
    g.restore();
  }
  if (samples.length < 2) return;

  const traceWithGaps = (value, Y) => {
    g.beginPath();
    let pen = false;
    for (const p of samples) {
      const v = value(p);
      if (v == null || isNaN(v)) { pen = false; continue; }
      if (pen) g.lineTo(X(p.t), Y(v)); else g.moveTo(X(p.t), Y(v));
      pen = true;
    }
  };

  let labels = [];
  if (temps.length > 1) {
    const lo = Math.min(...temps), hi = Math.max(...temps);
    const pad = Math.max(1.5, (TEMP_MIN_SPAN_C - (hi - lo)) / 2);
    const YT = (v) => 4 + (h - 8) * (1 - (v - (lo - pad)) / (hi - lo + 2 * pad));
    g.save();
    g.strokeStyle = tempColor; g.fillStyle = tempColor;
    g.globalAlpha = 0.5; g.lineWidth = 1; g.setLineDash([4, 4]);
    const marks = hi - lo >= 0.3 ? [[hi, 'máx', -4], [lo, 'mín', 11]] : [[hi, '', -4]];
    for (const [v] of marks) {
      g.beginPath(); g.moveTo(L, YT(v) + 0.5); g.lineTo(L + w, YT(v) + 0.5); g.stroke();
    }
    g.setLineDash([]); g.globalAlpha = 1; g.lineWidth = 2; g.lineJoin = 'round';
    traceWithGaps((p) => p.T, YT); g.stroke();
    g.restore();
    labels = marks.map(([v, name, dy]) => [`${name} ${v.toFixed(1)} °C`.trim(), YT(v) + dy]);
  }

  // Weight: filled area + line
  if (weighed.length > 1) {
    g.beginPath(); g.moveTo(X(weighed[0].t), h);
    weighed.forEach((p) => g.lineTo(X(p.t), Yg(p.g)));
    g.lineTo(X(weighed[weighed.length - 1].t), h); g.closePath();
    g.fillStyle = primary; g.globalAlpha = 0.18; g.fill(); g.globalAlpha = 1;
    traceWithGaps((p) => p.g, Yg);
    g.strokeStyle = primary; g.lineWidth = 2.5; g.lineJoin = 'round'; g.stroke();
  }

  traceWithGaps((p) => p.p, Yr);
  g.strokeStyle = pressureColor; g.lineWidth = 2; g.lineJoin = 'round'; g.stroke();

  // Flow: dashed
  if (hasWeight) {
    g.save();
    traceWithGaps((p) => (p.g == null ? null : p.f), Yr);
    g.strokeStyle = tertiary; g.lineWidth = 2; g.setLineDash([8, 6]); g.stroke();
    g.restore();
  }

  g.textAlign = 'right';
  for (const [text, y] of labels) {
    const tw = g.measureText(text).width;
    g.fillStyle = css('--surface-low');
    g.fillRect(L + w - tw - 7, y - 9, tw + 6, 12);
    g.fillStyle = tempColor;
    g.fillText(text, L + w - 4, y);
  }
}
