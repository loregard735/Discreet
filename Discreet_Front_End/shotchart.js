// Extraction chart shared by app.html (live shot) and history.html (saved shots).
// drawExtraction(canvas, samples, targetGrams), samples: [{t: ms, g: grams, f: g/s}].
// Weight is a filled area on the left axis, flow a dashed line on the right axis,
// the target a dashed horizontal line; colors come from app.css.

const css = (v) => getComputedStyle(document.documentElement).getPropertyValue(v).trim();

function drawExtraction(c, s, target) {
  const dpr = window.devicePixelRatio || 1;
  const W = c.clientWidth, H = c.clientHeight;
  if (c.width !== W * dpr) { c.width = W * dpr; c.height = H * dpr; }
  const g = c.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, W, H);

  const L = 30, R = 28, B = 18, w = W - L - R, h = H - B;
  const tMax = Math.max(30, Math.ceil((s.length ? s[s.length - 1].t : 0) / 10000) * 10);
  // Multiples of 20 g and 4 g/s, so the 4 grid steps get round labels
  const gMax = Math.ceil((Math.max(18, target || 0, ...s.map((p) => p.g)) * 1.1) / 20) * 20;
  const fMax = Math.ceil((Math.max(3.6, ...s.map((p) => p.f)) * 1.1) / 4) * 4;
  const X = (t) => L + (t / 1000 / tMax) * w;
  const Yg = (v) => h - (Math.max(v, 0) / gMax) * h;
  const Yf = (v) => h - (Math.max(v, 0) / fMax) * h;

  const primary = css('--primary'), tertiary = css('--tertiary');
  g.font = '10px system-ui, sans-serif';
  g.fillStyle = css('--on-surface-variant');
  g.strokeStyle = css('--outline-variant');
  g.lineWidth = 1;
  for (let i = 0; i <= 4; i++) {
    const y = (h * i) / 4;
    g.globalAlpha = 0.6;
    g.beginPath(); g.moveTo(L, y + 0.5); g.lineTo(L + w, y + 0.5); g.stroke();
    g.globalAlpha = 1;
    g.textAlign = 'left';
    g.fillText(Math.round((gMax * (4 - i)) / 4), 0, Math.max(y + 3, 9));
    g.fillText(String((fMax * (4 - i)) / 4), L + w + 4, Math.max(y + 3, 9));
  }
  const tick = tMax > 120 ? 30 : 10;
  g.textAlign = 'center';
  for (let t = 0; t <= tMax; t += tick) g.fillText(t + 's', L + (t / tMax) * w, H - 4);

  if (target > 0) {   // target weight
    g.save();
    g.strokeStyle = primary; g.globalAlpha = 0.55; g.lineWidth = 1.5; g.setLineDash([10, 8]);
    g.beginPath(); g.moveTo(L, Yg(target)); g.lineTo(L + w, Yg(target)); g.stroke();
    g.restore();
  }
  if (s.length < 2) return;

  // Weight: filled area + line
  g.beginPath(); g.moveTo(X(s[0].t), h);
  s.forEach((p) => g.lineTo(X(p.t), Yg(p.g)));
  g.lineTo(X(s[s.length - 1].t), h); g.closePath();
  g.fillStyle = primary; g.globalAlpha = 0.18; g.fill(); g.globalAlpha = 1;
  g.beginPath();
  s.forEach((p, i) => (i ? g.lineTo(X(p.t), Yg(p.g)) : g.moveTo(X(p.t), Yg(p.g))));
  g.strokeStyle = primary; g.lineWidth = 2.5; g.lineJoin = 'round'; g.stroke();

  // Flow: dashed
  g.save();
  g.beginPath();
  s.forEach((p, i) => (i ? g.lineTo(X(p.t), Yf(p.f)) : g.moveTo(X(p.t), Yf(p.f))));
  g.strokeStyle = tertiary; g.lineWidth = 2; g.setLineDash([8, 6]); g.stroke();
  g.restore();
}
