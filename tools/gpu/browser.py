#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
# browser-test.sh runs this in the environment, beside a Chromium started with
# --remote-debugging-port=PORT: it asks that what it does with the GPU and how
# fast it draws, and ends it. Prints JSON, and @WHAT begin and end to stderr.
#
#   browser.py PORT WHAT[,WHAT...]     WHAT: gpu scroll webgl shot
#
# or PORT is `firefox`: then a Firefox started with --marionette and
# -remote-allow-system-access.
import json, os, shutil, socket, struct, sys, tempfile, time, urllib.request

PAGE = '''<!doctype html><title>scroll</title><style>body{margin:0;font:15px sans-serif}
.c{margin:12px;padding:14px;border-radius:14px;box-shadow:0 4px 18px #0006;background:linear-gradient(%s)}
.f{position:fixed;top:0;left:0;right:0;height:60px;backdrop-filter:blur(12px);background:#fff6}</style><div class=f></div>'''
PAGE = PAGE % '90deg,#fde,#def,#efd' + ''.join(f'<div class=c><h3>Part {i}</h3>{"Some words to draw. " * 60}</div>' for i in range(200))

WEBGL = '''<!doctype html><title>webgl</title><body style="margin:0;background:#222"><canvas id=c width=1000 height=700></canvas><script>
const g=c.getContext('webgl2',{antialias:true})||c.getContext('webgl');
const sh=(t,s)=>{const x=g.createShader(t);g.shaderSource(x,s);g.compileShader(x);if(!g.getShaderParameter(x,g.COMPILE_STATUS))throw g.getShaderInfoLog(x);return x};
const p=g.createProgram();
g.attachShader(p,sh(g.VERTEX_SHADER,`attribute vec2 v;varying vec2 q;void main(){q=v;gl_Position=vec4(v,0,1);}`));
g.attachShader(p,sh(g.FRAGMENT_SHADER,`precision highp float;varying vec2 q;uniform float t;
float d(vec3 p){p.xz=mod(p.xz+2.,4.)-2.;return min(length(p)-1.,p.y+1.);}
void main(){vec3 o=vec3(0,1.,t),r=normalize(vec3(q,1.4));float s=0.;for(int i=0;i<64;i++)s+=d(o+r*s);
vec3 p=o+r*s;vec2 e=vec2(.01,0);vec3 n=normalize(vec3(d(p+e.xyy),d(p+e.yxy),d(p+e.yyx))-d(p));
gl_FragColor=vec4(vec3(.2,.5,.9)*max(dot(n,normalize(vec3(1,2,-1))),0.1)*exp(-s*.04)+.05,1);}`));
g.linkProgram(p);g.useProgram(p);g.bindBuffer(g.ARRAY_BUFFER,g.createBuffer());
g.bufferData(g.ARRAY_BUFFER,new Float32Array([-1,-1,3,-1,-1,3]),g.STATIC_DRAW);g.enableVertexAttribArray(0);g.vertexAttribPointer(0,2,g.FLOAT,false,0,0);
const u=g.getUniformLocation(p,'t');window.renderer=g.getParameter(g.getExtension('WEBGL_debug_renderer_info')?.UNMASKED_RENDERER_WEBGL||g.RENDERER);
(function f(now){g.uniform1f(u,now/500);g.drawArrays(g.TRIANGLES,0,3);requestAnimationFrame(f)})(0)</script>'''

COUNT = '''new Promise(ok=>{const a=[];let y=0;const go=t=>{a.push(t);%s
if(t-a[0]<%d)return requestAnimationFrame(go);const d=a.slice(1).map((x,i)=>x-a[i]).sort((p,q)=>p-q);
ok({fps:(a.length-1)*1000/(t-a[0]),p95:d[Math.floor(d.length*.95)]})};requestAnimationFrame(go)})'''


class Page:
    def __init__(self, port):
        url = next(t for t in json.load(urllib.request.urlopen(f'http://127.0.0.1:{port}/json')) if t['type'] == 'page')['webSocketDebuggerUrl']
        self.s = socket.create_connection(('127.0.0.1', port), timeout=60)
        self.s.sendall(f'GET /{url.split("/", 3)[3]} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                       'Sec-WebSocket-Key: AAAAAAAAAAAAAAAAAAAAAA==\r\nSec-WebSocket-Version: 13\r\n\r\n'.encode())
        self.b, self.n = b'', 0
        while b'\r\n\r\n' not in self.b:
            self.b += self.s.recv(4096)
        self.b = self.b.split(b'\r\n\r\n', 1)[1]

    def take(self, n):
        while len(self.b) < n:
            r = self.s.recv(1 << 20)
            if not r:
                raise EOFError('the browser closed the connection')
            self.b += r
        r, self.b = self.b[:n], self.b[n:]
        return r

    def message(self):
        whole = b''
        while True:
            a, n = self.take(2)
            n &= 127
            if n > 125:
                n = int.from_bytes(self.take(2 if n == 126 else 8), 'big')
            whole += self.take(n)
            if a & 128:
                return json.loads(whole)

    def call(self, method, **params):
        self.n += 1
        d = json.dumps({'id': self.n, 'method': method, 'params': params}).encode()
        self.s.sendall(b'\x81' + (bytes([128 | len(d)]) if len(d) < 126 else b'\xfe' + struct.pack('>H', len(d)) if len(d) < 65536
                                  else b'\xff' + struct.pack('>Q', len(d))) + b'\0\0\0\0' + d)
        while True:
            m = self.message()
            if m.get('id') == self.n:
                if 'error' in m:
                    raise RuntimeError(m['error'])
                return m['result']

    def js(self, what):
        r = self.call('Runtime.evaluate', expression=what, awaitPromise=True, returnByValue=True)
        if 'exceptionDetails' in r:
            raise RuntimeError(r['exceptionDetails'])
        return r['result'].get('value')

    def go(self, url):
        self.call('Page.navigate', url=url)
        for _ in range(100):
            time.sleep(0.1)
            if self.js('document.readyState') == 'complete':
                return time.sleep(1)


class Fox:
    def __init__(self):
        self.s = socket.create_connection(('127.0.0.1', 2828), timeout=60)
        self.f, self.n = self.s.makefile('rb'), 0
        self.message()
        self.call('WebDriver:NewSession', capabilities={'alwaysMatch': {'timeouts': {'script': 60000}}})
        self.call('WebDriver:SetWindowRect', width=1100, height=900)

    def message(self):
        n = b''
        while (c := self.f.read(1)) != b':':
            if not c:
                raise EOFError('the browser closed the connection')
            n += c
        return json.loads(self.f.read(int(n)))

    def call(self, method, **params):
        self.n += 1
        d = json.dumps([0, self.n, method, params]).encode()
        self.s.sendall(b'%d:%s' % (len(d), d))
        r = self.message()
        if r[2]:
            raise RuntimeError(r[2])
        return r[3]

    def js(self, what, where='content'):
        self.call('Marionette:SetContext', value=where)
        return self.call('WebDriver:ExecuteAsyncScript', script=f'Promise.resolve({what}).then(arguments[0])', args=[], newSandbox=True)['value']

    def go(self, url):
        self.call('Marionette:SetContext', value='content')
        self.call('WebDriver:Navigate', url=url)
        time.sleep(1)

    # As Chromium's page says it
    def report(self):
        g = self.js('ChromeUtils.importESModule("resource://gre/modules/Troubleshoot.sys.mjs").Troubleshoot.snapshot().then(s=>s.graphics)', 'chrome')
        return f'Compositing: {g["windowLayerManagerType"]}\nAdapter: {g["adapterDescription"]}\nWebGL: {g["webgl2Renderer"]}\n'


def main():
    fox = sys.argv[1] == 'firefox'
    port, what, out, page = 0 if fox else int(sys.argv[1]), sys.argv[2].split(','), {}, None
    home = tempfile.mkdtemp()
    os.chmod(home, 0o755)
    try:
        for _ in range(300):
            try:
                page = Fox() if fox else Page(port)
                break
            except (OSError, StopIteration):
                time.sleep(0.1)
        if not page:
            raise EOFError('no browser')
        if not fox:
            page.call('Page.enable')
        for name, html in ('scroll', PAGE), ('webgl', WEBGL):
            with open(f'{home}/{name}.html', 'w') as f:
                f.write(html)
        for w in what:
            if w == 'gpu' and fox:
                out['gpu'] = page.report()
            elif w == 'gpu':
                page.go('chrome://gpu')
                time.sleep(3)
                out['gpu'] = page.js("(document.querySelector('info-view')?.shadowRoot||document.body).textContent").strip()
            elif w == 'shot':
                out['shot'] = page.call('Page.captureScreenshot')['data']
            else:
                page.go(f'file://{home}/{w}.html')
                print(f'@{w} begin', file=sys.stderr, flush=True)
                out[w] = page.js(COUNT % ('y+=12;scrollTo(0,y%8000);' if w == 'scroll' else '', 6000))
                print(f'@{w} end', file=sys.stderr, flush=True)
                if w == 'webgl' and not fox:
                    out[w]['renderer'] = page.js('window.renderer')
                    out[w]['shot'] = page.call('Page.captureScreenshot')['data']
    except Exception as e:
        out['error'] = repr(e)
    shutil.rmtree(home)
    print(json.dumps(out), flush=True)
    try:
        page.call('Marionette:Quit', flags=['eForceQuit']) if fox else page.call('Browser.close')
    except Exception:
        pass  # Electron does not answer that


main()
