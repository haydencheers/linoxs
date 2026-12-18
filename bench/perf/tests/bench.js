// SPDX-License-Identifier: GPL-2.0
// Node: JIT code, files, HTTP on one event loop.
const http = require('http'), fs = require('fs'), os = require('os'), path = require('path'), zlib = require('zlib');
const m = (n, v, u, b) => console.log(`M node_${n} ${Number(v.toPrecision(6))} ${u} ${b}`);
const ms = f => { const t = process.hrtime.bigint(); f(); return Number(process.hrtime.bigint() - t) / 1e6; };
const fib = n => n < 2 ? n : fib(n - 1) + fib(n - 2);
m('fib35', ms(() => fib(35)), 'ms', 'down');
const o = Array.from({ length: 200000 }, (_, i) => ({ i, s: 's' + i, a: [i, i + 1] }));
m('json', ms(() => JSON.parse(JSON.stringify(o))), 'ms', 'down');
m('gzip_20MB', ms(() => zlib.gzipSync(Buffer.alloc(20e6, 'the quick brown fox 0123456789'))), 'ms', 'down');
const d = fs.mkdtempSync(path.join(os.tmpdir(), 'nb'));
m('files_2k', ms(() => {
  for (let i = 0; i < 2000; i++) fs.writeFileSync(`${d}/${i}`, 'x' + i);
  for (let i = 0; i < 2000; i++) fs.readFileSync(`${d}/${i}`);
  fs.rmSync(d, { recursive: true });
}), 'ms', 'down');
const s = http.createServer((q, r) => r.end('ok')).listen(0, '127.0.0.1', () => {
  const agent = new http.Agent({ keepAlive: true, maxSockets: 32 }), N = 12000;
  let left = N, sent = 0;
  const t = process.hrtime.bigint();
  const one = () => { if (sent++ < N) http.get({ port: s.address().port, host: '127.0.0.1', agent }, r => {
    r.resume().on('end', () => { if (--left === 0) { m('http', N / (Number(process.hrtime.bigint() - t) / 1e9), 'req/s', 'up'); process.exit(0); } one(); }); }); };
  for (let i = 0; i < 32; i++) one();
  setTimeout(() => { console.error('http failed: ' + left + ' of ' + N + ' requests unanswered after 15 s'); process.exit(1); }, 15000);
});
