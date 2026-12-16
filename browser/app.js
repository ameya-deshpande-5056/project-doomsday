// PROJECT DOOMSDAY - browser WebAssembly inference backend.
// Uses a locally bundled copy of wllama (MIT) and a locally bundled lite llama.cpp WASM build.
// No external URLs are used. No telemetry. No analytics.
import { Wllama } from './vendor/wllama/index.js';

const WASM_PATH = './vendor/wllama/wasm/wllama.wasm';
const HANDLE_DB = 'doomsday-browser';
const HANDLE_STORE = 'file-handles';
const HANDLE_KEY = 'last-model';

const $ = (id) => document.getElementById(id);
const els = {
  pickBtn: $('pick-btn'), fileInput: $('file-input'),
  rememberedBtn: $('remembered-btn'), forgetBtn: $('forget-btn'),
  ctxInput: $('ctx-input'), threadsInput: $('threads-input'), maxTokens: $('max-tokens'),
  temperature: $('temperature'), topK: $('top-k'), topP: $('top-p'), useGpu: $('use-gpu'),
  unloadBtn: $('unload-btn'), modelStatus: $('model-status'), capabilities: $('capabilities'),
  memoryNote: $('memory-note'), systemPrompt: $('system-prompt'), newChatBtn: $('new-chat-btn'),
  exportChatBtn: $('export-chat-btn'), messages: $('messages'), input: $('input'),
  sendBtn: $('send-btn'), chatStatus: $('chat-status'),
};

let wllama = null;
let loadedModelName = '';
let messages = [];      // chat history sent to the model: [{role, content}]
let generating = false;
let lastGenerationMs = 0;
let lastTokenCount = 0;

function setModelStatus(text, kind = '') {
  els.modelStatus.textContent = text;
  els.modelStatus.className = 'status' + (kind ? ' ' + kind : '');
}
function setChatStatus(text, kind = '') {
  els.chatStatus.textContent = text;
  els.chatStatus.className = 'status' + (kind ? ' ' + kind : '');
}

// ---------------------------------------------------------------------------
// Capability detection
// ---------------------------------------------------------------------------
function detectCapabilities() {
  const caps = [];
  const hasWasm = typeof WebAssembly === 'object' && typeof WebAssembly.instantiate === 'function';
  const isolated = typeof crossOriginIsolated !== 'undefined' && crossOriginIsolated === true;
  const hasSAB = typeof SharedArrayBuffer !== 'undefined';
  const hasWebGPU = typeof navigator !== 'undefined' && !!navigator.gpu;
  const hasWorkers = typeof Worker !== 'undefined';
  const hasPicker = typeof window.showOpenFilePicker === 'function';
  const hasIdb = typeof indexedDB !== 'undefined';
  caps.push(['WebAssembly', hasWasm ? 'yes' : 'NO - inference is not possible']);
  caps.push(['Web Workers', hasWorkers ? 'yes' : 'NO - wllama requires workers']);
  caps.push(['Cross-origin isolated (COOP/COEP)', isolated ? 'yes - multithreading available' : 'no - single-thread fallback (use serve.py for multithreading)']);
  caps.push(['SharedArrayBuffer', hasSAB ? 'yes' : 'no']);
  caps.push(['WebGPU', hasWebGPU ? 'available - optional acceleration' : 'not available - CPU WASM only']);
  caps.push(['Persistent file handle API', hasPicker && hasIdb ? 'yes - the chosen model file can be remembered' : 'no - choose the file again after reload']);
  caps.push(['CPU threads reported', String(navigator.hardwareConcurrency || 'unknown')]);
  caps.push(['Device memory (approx.)', navigator.deviceMemory ? navigator.deviceMemory + ' GiB' : 'not reported by browser']);
  els.capabilities.replaceChildren(...caps.map(([k, v]) => {
    const li = document.createElement('li');
    li.textContent = `${k}: ${v}`;
    return li;
  }));
  els.memoryNote.textContent =
    'Memory limits: one WebAssembly instance can use at most 4 GiB. The bundled wllama 4.x can spread large models ' +
    'across extra worker instances only when cross-origin isolation (multithreading) is available. ' +
    'If loading fails with an out-of-memory error, use a smaller quantization, a lower n_ctx, or the native desktop app.';
  if (!hasWasm || !hasWorkers) {
    els.pickBtn.disabled = true;
    setModelStatus('This browser does not support WebAssembly workers. Browser inference is unavailable; use the native application.', 'error');
  }
}

// ---------------------------------------------------------------------------
// Persistent FileSystemFileHandle storage in IndexedDB (Chromium-based browsers)
// ---------------------------------------------------------------------------
function openHandleDb() {
  return new Promise((resolve, reject) => {
    if (typeof indexedDB === 'undefined') { reject(new Error('IndexedDB unavailable')); return; }
    const req = indexedDB.open(HANDLE_DB, 1);
    req.onupgradeneeded = () => {
      if (!req.result.objectStoreNames.contains(HANDLE_STORE)) req.result.createObjectStore(HANDLE_STORE);
    };
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => reject(req.error);
  });
}
async function idbPut(key, value) {
  const db = await openHandleDb();
  await new Promise((resolve, reject) => {
    const tx = db.transaction(HANDLE_STORE, 'readwrite');
    tx.objectStore(HANDLE_STORE).put(value, key);
    tx.oncomplete = () => resolve();
    tx.onerror = () => reject(tx.error);
  });
  db.close();
}
async function idbGet(key) {
  const db = await openHandleDb();
  const value = await new Promise((resolve, reject) => {
    const tx = db.transaction(HANDLE_STORE, 'readonly');
    const req = tx.objectStore(HANDLE_STORE).get(key);
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => reject(req.error);
  });
  db.close();
  return value;
}
async function idbDelete(key) {
  const db = await openHandleDb();
  await new Promise((resolve, reject) => {
    const tx = db.transaction(HANDLE_STORE, 'readwrite');
    tx.objectStore(HANDLE_STORE).delete(key);
    tx.oncomplete = () => resolve();
    tx.onerror = () => reject(tx.error);
  });
  db.close();
}

// ---------------------------------------------------------------------------
// Model loading
// ---------------------------------------------------------------------------
function makeWllama() {
  return new Wllama(
    { default: WASM_PATH },
    {
      suppressNativeLog: true,
      allowOffline: true,
      logger: { debug() {}, log() {}, warn: (...a) => console.warn(...a), error: (...a) => console.error(...a) },
    }
  );
}

function explainLoadError(err) {
  const msg = String(err && err.message ? err.message : err);
  if (/out of memory|oom|alloc|bad_alloc|memory/i.test(msg)) {
    return (
      'Out of memory while loading or running the model. Browser WebAssembly memory is limited ' +
      '(one instance: 4 GiB). Try a smaller model or a lower quantization, lower n_ctx, close other tabs, ' +
      'or use the native application. Details: ' + msg
    );
  }
  if (/sharedarraybuffer|coop|coep|worker/i.test(msg)) {
    return 'Worker/threading error: start this page from the local server (python3 serve.py) so COOP/COEP headers are sent. Details: ' + msg;
  }
  return 'Could not load the model: ' + msg;
}

async function loadFile(file, handle) {
  if (!file) return;
  if (!/\.gguf$/i.test(file.name)) {
    setModelStatus('The selected file does not end with .gguf. Select a GGUF model file.', 'error');
    return;
  }
  const sizeGb = file.size / (1024 * 1024 * 1024);
  setModelStatus(`Loading ${file.name} (${sizeGb.toFixed(2)} GiB) into WebAssembly... this can take a while.`, '');
  setControlsDisabled(true);

  const nCtx = Math.max(128, Math.min(8192, parseInt(els.ctxInput.value, 10) || 1024));
  const threads = parseInt(els.threadsInput.value, 10) || 0;
  const params = { n_ctx: nCtx, n_parallel: 1, n_batch: 256 };
  if (threads > 0) params.n_threads = threads;
  const useGpu = els.useGpu.checked && !!navigator.gpu;
  params.n_gpu_layers = useGpu ? 999 : 0; // 0 = CPU only (predictable, works everywhere)

  try {
    if (wllama) {
      try { await wllama.exit(); } catch (e) { /* ignore unload errors */ }
      wllama = null;
    }
    const w = makeWllama();
    await w.loadModel([file], params);
    wllama = w;
    loadedModelName = file.name;
    messages = [];
    renderMessages();
    let info = '';
    try {
      const ci = w.getLoadedContextInfo();
      if (ci && ci.n_ctx) info = ` | n_ctx=${ci.n_ctx}`;
    } catch (e) { /* optional */ }
    setModelStatus(
      `Model loaded: ${file.name} | CPU WebAssembly${useGpu ? ' + WebGPU layers' : ''}${info} | ` +
      `threads=${threads > 0 ? threads : 'browser default'}.`, 'ok');
    setChatStatus('Model ready. Type a message.');
    if (handle) {
      try {
        await idbPut(HANDLE_KEY, handle);
        els.rememberedBtn.textContent = 'Load remembered: ' + handle.name;
        els.rememberedBtn.classList.remove('hidden');
        els.forgetBtn.classList.remove('hidden');
      } catch (e) {
        setChatStatus('Model loaded, but this browser could not remember the file handle: ' + String(e));
      }
    }
  } catch (err) {
    console.error(err);
    wllama = null;
    loadedModelName = '';
    setModelStatus(explainLoadError(err), 'error');
    setChatStatus('Model not loaded.');
  } finally {
    setControlsDisabled(false);
    updateChatControls();
  }
}

function setControlsDisabled(loading) {
  els.pickBtn.disabled = loading || typeof WebAssembly !== 'object';
  els.ctxInput.disabled = loading;
  els.threadsInput.disabled = loading;
  els.useGpu.disabled = loading;
  els.unloadBtn.disabled = loading || !wllama;
  if (loading) els.fileInput.disabled = true;
  else els.fileInput.disabled = false;
}

function updateChatControls() {
  const ready = !!wllama && wllama.isModelLoaded() && !generating;
  els.input.disabled = !ready;
  els.sendBtn.disabled = !ready;
  els.unloadBtn.disabled = generating || !wllama;
}

async function pickWithFileSystemAccess() {
  try {
    const [handle] = await window.showOpenFilePicker({
      multiple: false,
      types: [{ description: 'GGUF model', accept: { 'application/octet-stream': ['.gguf'] } }],
    });
    const file = await handle.getFile();
    await loadFile(file, handle);
  } catch (err) {
    if (err && err.name === 'AbortError') return; // user cancelled
    setModelStatus('File picker failed: ' + String(err && err.message ? err.message : err), 'error');
  }
}

async function restoreRemembered() {
  if (typeof window.showOpenFilePicker !== 'function') return;
  try {
    const handle = await idbGet(HANDLE_KEY);
    if (!handle) return;
    const opts = { mode: 'read' };
    let permission = 'prompt';
    if (typeof handle.queryPermission === 'function') permission = await handle.queryPermission(opts);
    els.rememberedBtn.textContent = 'Load remembered: ' + handle.name;
    els.rememberedBtn.classList.remove('hidden');
    els.forgetBtn.classList.remove('hidden');
    els.rememberedBtn.onclick = async () => {
      try {
        if (handle.requestPermission) {
          const p = await handle.requestPermission(opts);
          if (p !== 'granted') { setModelStatus('Permission to read the remembered model file was not granted.', 'error'); return; }
        }
        const file = await handle.getFile();
        await loadFile(file, handle);
      } catch (err) {
        setModelStatus('Could not open remembered file: ' + String(err && err.message ? err.message : err), 'error');
      }
    };
    els.forgetBtn.onclick = async () => {
      await idbDelete(HANDLE_KEY).catch(() => {});
      els.rememberedBtn.classList.add('hidden');
      els.forgetBtn.classList.add('hidden');
    };
    if (permission === 'granted') {
      setChatStatus('A remembered model is available: click "Load remembered" to read it from disk.');
    }
  } catch (e) {
    // IndexedDB unavailable or no stored handle: fine.
  }
}

// ---------------------------------------------------------------------------
// Chat UI
// ---------------------------------------------------------------------------
function addMessage(role, text) {
  const div = document.createElement('div');
  div.className = 'msg ' + (role === 'user' ? 'user' : role === 'error' ? 'error' : 'assistant');
  const who = document.createElement('span');
  who.className = 'who';
  who.textContent = role === 'user' ? 'You' : role === 'assistant' ? 'Assistant' : role === 'system' ? 'System' : 'Notice';
  const body = document.createElement('span');
  body.className = 'body';
  body.textContent = text;
  div.append(who, body);
  els.messages.appendChild(div);
  els.messages.scrollTop = els.messages.scrollHeight;
  return body;
}

function renderMessages() {
  els.messages.replaceChildren();
  if (messages.length === 0) {
    addMessage('system', 'Select and load a local GGUF model. Everything runs inside this browser tab.');
    return;
  }
  for (const m of messages) {
    if (m.role === 'system') continue;
    addMessage(m.role, m.content);
  }
}

async function send() {
  const text = els.input.value.trim();
  if (!text || generating || !wllama || !wllama.isModelLoaded()) return;
  if (messages.length === 0) els.messages.replaceChildren();

  const system = els.systemPrompt.value.trim();
  if (messages.length === 0 && system) messages.push({ role: 'system', content: system });
  messages.push({ role: 'user', content: text });
  addMessage('user', text);
  els.input.value = '';

  const replyBody = addMessage('assistant', '');
  generating = true;
  updateChatControls();
  setChatStatus('Generating...');
  const t0 = performance.now();
  let reply = '';
  let chunks = 0;

  const opts = {
    messages: messages.map((m) => ({ role: m.role, content: m.content })),
    max_tokens: Math.max(1, Math.min(4096, parseInt(els.maxTokens.value, 10) || 128)),
    temperature: Math.max(0, parseFloat(els.temperature.value) || 0),
    top_k: Math.max(0, parseInt(els.topK.value, 10) || 40),
    top_p: Math.min(1, Math.max(0, parseFloat(els.topP.value) || 0.95)),
    stream: true,
  };

  try {
    const stream = await wllama.createChatCompletion(opts);
    for await (const chunk of stream) {
      const choice = chunk && chunk.choices && chunk.choices[0];
      const delta = choice && ((choice.delta && choice.delta.content) || choice.text) || '';
      if (delta) {
        reply += delta;
        chunks++;
        replyBody.textContent = reply;
        els.messages.scrollTop = els.messages.scrollHeight;
        if (chunks % 8 === 0) {
          const secs = (performance.now() - t0) / 1000;
          setChatStatus(`Generating... ${reply.length} characters in ${secs.toFixed(1)}s`);
        }
      }
    }
    if (!reply) {
      replyBody.textContent = '(empty reply)';
    }
    messages.push({ role: 'assistant', content: reply });
    lastGenerationMs = performance.now() - t0;
    lastTokenCount = chunks;
    setChatStatus(`Done: ${chunks} streamed chunks in ${(lastGenerationMs / 1000).toFixed(1)}s.`, 'ok');
  } catch (err) {
    console.error(err);
    replyBody.parentElement.remove();
    // Remove the unanswered user turn so the history stays consistent.
    if (messages.length && messages[messages.length - 1].role === 'user') messages.pop();
    const msg = explainLoadError(err).replace('Could not load the model: ', 'Generation failed: ');
    addMessage('error', msg);
    setChatStatus('Generation failed.', 'error');
  } finally {
    generating = false;
    updateChatControls();
  }
}

function exportChat() {
  if (messages.length === 0) { setChatStatus('Nothing to export yet.'); return; }
  const lines = ['# PROJECT DOOMSDAY browser chat export', '', `- Model: ${loadedModelName || '(unknown)'}`, `- Exported: ${new Date().toISOString()}`, '', '---', ''];
  for (const m of messages) {
    if (m.role === 'system') continue;
    lines.push(`## ${m.role === 'user' ? 'User' : 'Assistant'}`, '', m.content, '', '---', '');
  }
  const blob = new Blob([lines.join('\n')], { type: 'text/markdown' });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = `doomsday-browser-chat-${new Date().toISOString().replace(/[:.]/g, '-')}.md`;
  a.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

// ---------------------------------------------------------------------------
// Wiring
// ---------------------------------------------------------------------------
detectCapabilities();
restoreRemembered();

els.pickBtn.addEventListener('click', async () => {
  if (typeof window.showOpenFilePicker === 'function') {
    await pickWithFileSystemAccess();
  } else {
    els.fileInput.click();
  }
});
els.fileInput.addEventListener('change', async () => {
  const file = els.fileInput.files && els.fileInput.files[0];
  els.fileInput.value = '';
  if (file) await loadFile(file, null);
});
els.unloadBtn.addEventListener('click', async () => {
  if (generating) return;
  try { if (wllama) await wllama.exit(); } catch (e) { /* ignore */ }
  wllama = null;
  loadedModelName = '';
  messages = [];
  renderMessages();
  setModelStatus('Model unloaded. Browser memory released where supported.', '');
  setChatStatus('');
  updateChatControls();
});
els.sendBtn.addEventListener('click', send);
els.input.addEventListener('keydown', (e) => {
  if (e.key === 'Enter' && !e.shiftKey) {
    e.preventDefault();
    send();
  }
});
els.newChatBtn.addEventListener('click', () => {
  if (generating) return;
  messages = [];
  renderMessages();
  setChatStatus(wllama && wllama.isModelLoaded() ? 'New chat started.' : '');
});
els.exportChatBtn.addEventListener('click', exportChat);
updateChatControls();
