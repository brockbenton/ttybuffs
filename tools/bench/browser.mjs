import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdtemp, readFile, rm, writeFile} from 'node:fs/promises';
import {arch, cpus, release, tmpdir} from 'node:os';
import {join} from 'node:path';
import {setTimeout as sleep} from 'node:timers/promises';
import {once} from 'node:events';

const version = '152.0.7977.82';
const viewport = {width: 1333, height: 639, deviceScaleFactor: 1, mobile: false};
const chrome = process.env.CHROMIUM ?? '/opt/google/chrome/chrome';
const origin = process.env.BENCH_URL ?? 'http://127.0.0.1:8051/';
const out = process.env.BENCH_OUT ?? '/tmp/ttyworld-bench';
const warmup = 20, frames = 120;
const smoke = process.argv.includes('--smoke');
function checkFrames(scene, texts, expected) {
  assert(texts.every(text => /[/|\\-]/.test(text)), `${scene}: blank ASCII checkpoint`);
  const hashes = texts.map(hash);
  assert(new Set(hashes).size > 1, `${scene}: route never changed the frame`);
  assert.deepEqual(hashes, expected, `${scene}: ASCII checkpoint mismatch`);
}
const hash = data => createHash('sha256').update(data).digest('hex');
const routes = JSON.parse(await readFile(process.env.BENCH_FIXTURE ?? new URL('routes.json', import.meta.url), 'utf8'));
assert(Array.isArray(routes) && routes.length, 'expected at least one route');
function poses({scene, start, step, asciiSha256}) {
  assert(typeof scene === 'string' && /^[a-z][a-z0-9_]*$/.test(scene), 'invalid scene ID');
  const axes = ['yaw','pitch','distance','x','y','z'];
  assert(axes.every(axis => Number.isFinite(start?.[axis])), 'invalid start pose');
  assert(Object.entries(step).every(([axis, n]) => axes.includes(axis) && Number.isFinite(n)));
  assert(Object.values(step).some(n => n !== 0), 'route never moves');
  assert(asciiSha256?.length === 3 && asciiSha256.every(s => /^[0-9a-f]{64}$/.test(s)), 'expected three ASCII hashes');
  return Array.from({length: warmup + frames}, (_, i) => Object.fromEntries(
    axes.map(axis => [axis, start[axis] + i * (step[axis] ?? 0)])));
}
const paths = routes.map(poses);
function stats(values) {
  assert(values.length && values.every(n => Number.isFinite(n) && n >= 0), 'invalid samples');
  values.sort((a,b) => a-b);
  return {p50: values[Math.ceil(values.length * .50)-1], p95: values[Math.ceil(values.length * .95)-1]};
}

const dir = await mkdtemp(join(tmpdir(), 'ttyworld-chrome-'));
const child = spawn(chrome, ['--headless', '--no-first-run', '--no-default-browser-check',
  '--no-proxy-server', '--remote-debugging-port=0', `--user-data-dir=${dir}`, 'about:blank'], {stdio: 'ignore'});
let spawnError;
child.on('error', error => {spawnError = error;});
let socket;
try {
  let port;
  for (let i = 0; i < 100 && !port; i++) {
    if (spawnError) throw spawnError;
    assert(child.exitCode === null, `Chromium exited ${child.exitCode}`);
    port = (await readFile(join(dir, 'DevToolsActivePort'), 'utf8').catch(error => {
      if (error.code !== 'ENOENT') throw error;
      return '';
    })).split('\n')[0];
    if (!port) await sleep(50);
  }
  assert(port, 'Chromium did not expose DevTools');
  const devtools = `http://127.0.0.1:${port}`;
  const target = await (await fetch(`${devtools}/json/new?about:blank`, {method: 'PUT'})).json();
  socket = new WebSocket(target.webSocketDebuggerUrl);
  await once(socket, 'open');
  const pending = new Map(), listeners = new Map();
  let id = 0;
  socket.addEventListener('message', ({data}) => {
    const msg = JSON.parse(data);
    if (msg.id) {
      const [resolve, reject] = pending.get(msg.id);
      pending.delete(msg.id);
      if (msg.error) reject(new Error(msg.error.message));
      else resolve(msg.result);
    } else listeners.get(msg.method)?.(msg.params);
  });
  const send = (method, params) => new Promise((resolve,reject) => {
    pending.set(++id, [resolve,reject]);
    socket.send(JSON.stringify({id, method, params}));
  });
  const run = async (fn, ...args) => {
    const {result, exceptionDetails} = await send('Runtime.evaluate', {
      expression: `(${fn})(...${JSON.stringify(args)})`, awaitPromise: true, returnByValue: true,
    });
    if (exceptionDetails) throw new Error(result.description ?? exceptionDetails.text);
    return result.value;
  };
  const browser = (await send('Browser.getVersion')).product;
  assert.equal(browser.split('/')[1], version, 'use the pinned Chromium version');
  await send('Page.enable');
  await send('Network.enable');
  await send('Network.setCacheDisabled', {cacheDisabled: true});
  await send('Emulation.setDeviceMetricsOverride', viewport);
  const results = [];
  for (const [index, {scene, asciiSha256}] of routes.entries()) {
    const path = paths[index];
    const {identifier} = await send('Page.addScriptToEvaluateOnNewDocument', {source: `globalThis.ttyworldProbe={scene:${JSON.stringify(scene)}}`});
    const navigation = await send('Page.navigate', {url: origin});
    assert(!navigation.errorText, `${origin}: ${navigation.errorText}`);
    let ready;
    for (let i = 0; i < 100 && !ready; i++) {
      ready = await run(() => {
        const p = globalThis.ttyworldProbe;
        if (p?.failure) throw Error(p.failure);
        return Boolean(p?.draw && /[/|\\-]/.test(document.querySelector('#view').textContent));
      }).catch(error => {
        if (!/context.*(destroyed|find)/i.test(error.message)) throw error;
        return false;
      });
      if (!ready) await sleep(25);
    }
    if (!ready) {
      const state = await run(() => ({url: location.href, status: document.querySelector('#status')?.textContent,
        probe: Boolean(globalThis.ttyworldProbe), chars: document.querySelector('#view')?.textContent.length}));
      throw new Error(`no first frame for ${scene}: ${JSON.stringify(state)}`);
    }
    await send('Page.removeScriptToEvaluateOnNewDocument', {identifier});
    const indices = [0, warmup, path.length - 1];
    if (smoke) {
      const texts = await run(poses => poses.map(globalThis.ttyworldProbe.draw), indices.map(i => path[i]));
      checkFrames(scene, texts, asciiSha256);
      console.log(`PASS: ${scene} ASCII checkpoints`);
      continue;
    }
    const cold = await run(() => {
      const {asset, renderer, firstFrameMs} = globalThis.ttyworldProbe;
      const entries = [...performance.getEntriesByType('navigation'), ...performance.getEntriesByType('resource')];
      return {asset, renderer, firstFrameMs, transferredBytes: entries.reduce((n,e) => n+e.transferSize, 0)};
    });
    assert(cold.firstFrameMs > 0 && cold.transferredBytes > 0);
    const replay = async measured => run(async (path, warmup, measured, indices) => {
      const p = globalThis.ttyworldProbe, elapsed = [], rows = [], checkpoints = [];
      for (let i = 0; i < path.length; i++) {
        await new Promise(resolve => requestAnimationFrame(resolve));
        p.record = measured && i >= warmup ? value => rows.push(value) : undefined;
        const start = performance.now();
        const text = p.draw(path[i]);
        const ms = performance.now()-start;
        if (i >= warmup) elapsed.push(ms);
        if (indices.includes(i)) checkpoints.push(text);
      }
      delete p.record;
      return {elapsed, rows, checkpoints};
    }, path, warmup, measured, indices);
    const pairs = [];
    let rendered;
    for (let i = 0; i < 5; i++) {
      const control = i % 2 ? null : await replay(false);
      const treatment = await replay(true);
      const baseline = control ?? await replay(false);
      assert.equal(treatment.rows.length, frames);
      assert.deepEqual(treatment.checkpoints, baseline.checkpoints);
      checkFrames(scene, treatment.checkpoints, asciiSha256);
      assert(treatment.rows.every(r => r.samples === 115200 && r.triangles > 0));
      const stages = Object.fromEntries(Object.keys(treatment.rows[0]).filter(k => k.endsWith('Ms')).map(k => [k,stats(treatment.rows.map(r => r[k]))]));
      rendered = {frames, samples: treatment.rows[0].samples, triangles: treatment.rows[0].triangles,
        changedFrames: treatment.rows.filter(r => r.changed).length};
      const base = stats(baseline.elapsed), instrumented = stats(treatment.elapsed);
      pairs.push({base, instrumented, stages, overheadP95Ms: instrumented.p95 - base.p95});
    }
    const trace = [];
    listeners.set('Tracing.dataCollected', ({value}) => trace.push(...value));
    const complete = new Promise(resolve => listeners.set('Tracing.tracingComplete', resolve));
    await send('Tracing.start', {categories: 'devtools.timeline,cc,blink.user_timing'});
    await replay(false);
    await send('Tracing.end');
    await complete;
    await writeFile(`${out}-${scene}-trace.json`, JSON.stringify({traceEvents:trace}));
    const shot = await send('Page.captureScreenshot');
    await writeFile(`${out}-${scene}.png`, Buffer.from(shot.data, 'base64'));
    results.push({scene, sceneHash: hash(await readFile(`web/${cold.asset.meshPath}`)),
      manifestHash: cold.asset.manifestPath && hash(await readFile(`web/${cold.asset.manifestPath}`)), routeHash: hash(JSON.stringify(path)),
      asciiSha256, cold, rendered, pairs});
  }
  if (!smoke) {
    const failed = results.some(r => r.pairs.map(p => p.overheadP95Ms).sort((a,b) => a-b)[2] > 1);
    await writeFile(`${out}.json`, JSON.stringify({schemaVersion: 1, browser, os: release(), arch: arch(), cpu: cpus()[0].model,
      viewport, grid: [120,40], wasmHash: hash(await readFile('web/ttyworld.wasm')),
      buildRecipe: (await readFile('Makefile','utf8')).split('web/ttyworld.wasm:').at(-1).trim(), failures: failed ? ['instrumentation overhead'] : [], results}, null, 2));
    console.log(`${out}.json`);
    assert(!failed, 'median paired p95 overhead exceeds 1 ms');
  }
} finally {
  socket?.close();
  if (child.pid && child.exitCode === null && child.signalCode === null) {
    child.kill();
    await once(child, 'exit');
  }
  await rm(dir, {recursive: true, force: true});
}
