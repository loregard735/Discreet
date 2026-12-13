#pragma once
// The /log page lives in flash, not on the SD card, so it still works when the
// card is missing or broken: that is when the log is needed most.

static const char LOG_PAGE[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Discreet log</title>
<style>
  html, body { margin: 0; height: 100%; background: #111; color: #ddd;
               font-family: system-ui, sans-serif; }
  body { display: flex; flex-direction: column; }
  header { display: flex; flex-wrap: wrap; gap: 8px; align-items: center;
           padding: 8px; background: #1c1c1c; border-bottom: 1px solid #333; }
  header a { color: #8cf; margin-right: auto; text-decoration: none; }
  button, label { font: inherit; font-size: 14px; }
  button { background: #2a2a2a; color: #ddd; border: 1px solid #444;
           border-radius: 4px; padding: 6px 10px; }
  #state { font-size: 13px; color: #888; }
  #state.ok::before  { content: "\25CF "; color: #4c4; }
  #state.bad::before { content: "\25CF "; color: #e44; }
  pre { flex: 1; margin: 0; padding: 8px; overflow: auto; font-size: 12px;
        line-height: 1.35; white-space: pre-wrap; word-break: break-all;
        font-family: ui-monospace, Menlo, Consolas, monospace; }
  .warn { color: #fc6; }
  .err  { color: #f77; }
  .dbg  { color: #8a8; }
  .mark { color: #8cf; }
</style>
</head>
<body>
<header>
  <a href="/">&larr; Discreet</a>
  <span id="state">connecting</span>
  <label><input type="checkbox" id="status"> status line</label>
  <label><input type="checkbox" id="follow" checked> follow</label>
  <button id="pause">Pause</button>
  <button id="clear">Clear</button>
  <button id="save">Save</button>
</header>
<pre id="out"></pre>
<script>
const out = document.getElementById('out');
const state = document.getElementById('state');
const follow = document.getElementById('follow');
const statusBox = document.getElementById('status');
const pauseBtn = document.getElementById('pause');
const MAX_LINES = 4000;

let from = 0, boot = null, paused = false, partial = '', all = [];

function cls(line) {
  if (/fail|error|panic|brownout|watchdog|rejected/i.test(line)) return 'err';
  if (line.startsWith('[warn]')) return 'warn';
  if (line.startsWith('[dbg]') || line.startsWith('LoadCell:')) return 'dbg';
  if (line.startsWith('---')) return 'mark';
  return '';
}

function addLines(lines) {
  const frag = document.createDocumentFragment();
  for (const line of lines) {
    all.push(line);
    const span = document.createElement('span');
    const c = cls(line);
    if (c) span.className = c;
    span.textContent = line + '\n';
    frag.appendChild(span);
  }
  out.appendChild(frag);
  while (out.childNodes.length > MAX_LINES) out.removeChild(out.firstChild);
  if (all.length > MAX_LINES) all = all.slice(-MAX_LINES);
  if (follow.checked) out.scrollTop = out.scrollHeight;
}

function addText(text) {
  const parts = (partial + text).split('\n');
  partial = parts.pop();
  addLines(parts.map(l => l.replace(/\r$/, '')));
}

async function poll() {
  if (!paused) {
    try {
      const r = await fetch('/logData?from=' + from, { cache: 'no-store' });
      const b = r.headers.get('X-Log-Boot');
      if (boot !== null && b !== boot) {
        from = 0; partial = '';
        addLines(['--- board restarted ---']);
        boot = b;
        return setTimeout(poll, 0);
      }
      boot = b;
      from = Number(r.headers.get('X-Log-Next'));
      statusBox.checked = r.headers.get('X-Log-Status') === '1';
      const dropped = Number(r.headers.get('X-Log-Dropped') || 0);
      if (dropped) addLines(['--- ' + dropped + ' bytes lost (buffer overrun) ---']);
      const text = await r.text();
      if (text) addText(text);
      state.className = 'ok';
      state.textContent = 'up ' + fmtUptime(Number(r.headers.get('X-Log-Uptime')));
    } catch (e) {
      state.className = 'bad';
      state.textContent = 'no connection';
    }
  }
  setTimeout(poll, 1000);
}

function fmtUptime(s) {
  const h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60;
  return (h ? h + 'h ' : '') + m + 'm ' + (s % 60) + 's';
}

pauseBtn.onclick = () => {
  paused = !paused;
  pauseBtn.textContent = paused ? 'Resume' : 'Pause';
};
document.getElementById('clear').onclick = () => { out.textContent = ''; all = []; };
document.getElementById('save').onclick = () => {
  const blob = new Blob([all.join('\n') + '\n'], { type: 'text/plain' });
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = 'discreet-' + new Date().toISOString().replace(/[:.]/g, '-') + '.log';
  a.click();
  URL.revokeObjectURL(a.href);
};
statusBox.onchange = () => fetch('/logStatus?on=' + (statusBox.checked ? 1 : 0));

poll();
</script>
</body>
</html>
)HTML";
