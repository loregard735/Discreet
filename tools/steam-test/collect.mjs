import { appendFileSync, writeFileSync, existsSync } from 'node:fs';

const host = process.argv[2] || 'discreet.local';
const out = process.argv[3] || `steam-${new Date().toISOString().replace(/[:.]/g, '-')}.csv`;
if (!existsSync(out)) writeFileSync(out, 'ms,tempC,bar,raw,rawAvg16,ac,power,heater\n');

let from = 0, boot = null, rest = '';
console.log(`polling http://${host}/logData -> ${out}`);

for (;;) {
  try {
    const r = await fetch(`http://${host}/logData?from=${from}`, { cache: 'no-store' });
    const b = r.headers.get('X-Log-Boot');
    if (boot !== null && b !== boot) { console.log('-- board rebooted --'); rest = ''; }
    boot = b;
    const dropped = Number(r.headers.get('X-Log-Dropped') || 0);
    if (dropped) console.log(`-- ${dropped} log bytes lost (poll faster / Wi-Fi slow) --`);
    from = Number(r.headers.get('X-Log-Next'));
    const lines = (rest + await r.text()).split('\n');
    rest = lines.pop();
    for (const l of lines) {
      const m = l.match(/^\[steam\] (\d+,.*)$/);
      if (m) {
        appendFileSync(out, m[1] + '\n');
        const [, t, bar, , , ac, p, heater] = m[1].split(',');
        process.stdout.write(`\r${t} C  ${bar} bar  ac ${ac}  pump ${p}  heater ${heater}     `);
      } else if (l.startsWith('[steam]')) {
        appendFileSync(out, `# ${l}\n`);
        console.log(`\n${l}`);
      }
    }
  } catch (e) {
    console.log(`\n${e.cause?.code || e.message}`);
  }
  await new Promise((res) => setTimeout(res, 500));
}
