import { Wllama } from '../vendor/wllama/index.js';

const log = (s) => { document.getElementById('log').textContent += '\n' + s; };
const resultEl = document.getElementById('result');
const params = new URLSearchParams(location.search);
const modelName = params.get('model') || 'SmolLM2-135M-Instruct-Q4_K_M.gguf';
const nCtx = parseInt(params.get('ctx') || '512', 10);
const maxTokens = parseInt(params.get('tokens') || '12', 10);
const finish = (obj) => {
  resultEl.textContent = 'RESULT ' + JSON.stringify(obj);
  document.title = obj.ok ? 'RESULT_OK' : 'RESULT_FAIL';
};

try {
  log('crossOriginIsolated=' + crossOriginIsolated + ' SharedArrayBuffer=' + (typeof SharedArrayBuffer !== 'undefined') +
      ' WebGPU=' + (!!navigator.gpu));
  const resp = await fetch('/models/' + encodeURIComponent(modelName));
  if (!resp.ok) throw new Error('model fetch failed: HTTP ' + resp.status);
  const total = parseInt(resp.headers.get('content-length') || '0', 10);
  const reader = resp.body.getReader();
  const chunks = [];
  let loaded = 0;
  while (true) {
    const { done, value } = await reader.read();
    if (done) break;
    chunks.push(value);
    loaded += value.length;
    if (total) log('fetched ' + Math.round(loaded / total * 100) + '%');
  }
  const blob = new Blob(chunks, { type: 'application/octet-stream' });
  log('model fetched: ' + blob.size + ' bytes; loading into wllama (n_ctx=' + nCtx + ')...');
  const wllama = new Wllama(
    { default: '../vendor/wllama/wasm/wllama.wasm' },
    { suppressNativeLog: true, allowOffline: true }
  );
  const t0 = performance.now();
  await wllama.loadModel([blob], { n_ctx: nCtx, n_gpu_layers: 0, n_parallel: 1, n_batch: 256, n_threads: 1 });
  const tLoad = performance.now() - t0;
  log('model loaded in ' + tLoad.toFixed(0) + ' ms; generating...');
  let text = '';
  let pieces = 0;
  const stream = await wllama.createChatCompletion({
    messages: [
      { role: 'system', content: 'Answer in one short sentence.' },
      { role: 'user', content: 'What is two plus two?' }
    ],
    max_tokens: maxTokens,
    temperature: 0,
    stream: true,
  });
  for await (const chunk of stream) {
    const choice = chunk && chunk.choices && chunk.choices[0];
    const delta = choice && ((choice.delta && choice.delta.content) || choice.text) || '';
    if (delta) { text += delta; pieces++; }
  }
  log('generated ' + pieces + ' chunks: ' + JSON.stringify(text));
  await wllama.exit();
  finish({ ok: true, model: modelName, nCtx, loadMs: Math.round(tLoad), pieces, text,
           crossOriginIsolated: !!crossOriginIsolated, webgpu: !!navigator.gpu });
} catch (err) {
  console.error(err);
  log('ERROR: ' + String(err && err.stack ? err.stack : err));
  finish({ ok: false, error: String(err && err.message ? err.message : err) });
}
