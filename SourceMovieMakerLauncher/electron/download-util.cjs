// Shared download and archive helpers for runtime-payload.cjs and ffmpeg-tool.cjs.
// Electron is resolved lazily when no custom `fetch` / `userAgent` is supplied, so unit tests
// that load callers inside a vm sandbox can inject their own fetch without loading Electron here.

const { execFile } = require('node:child_process');
const crypto = require('node:crypto');
const fs = require('node:fs');
const fsp = require('node:fs/promises');
const path = require('node:path');

// Windows ships bsdtar as tar.exe (1803+), and it reads .zip. Using it keeps the launcher free
// of a native archive dependency. System32 is spelled out so a tar.exe earlier on PATH -- Git's
// GNU tar, for instance -- cannot be picked up instead.
function systemTar() {
  const system32 = path.join(process.env.SystemRoot || 'C:\\Windows', 'System32', 'tar.exe');
  return fs.existsSync(system32) ? system32 : 'tar';
}

function defaultFetch() {
  return require('electron').net.fetch;
}

function defaultUserAgent() {
  try {
    const { app } = require('electron');
    if (app && typeof app.getVersion === 'function') {
      return `SourceMovieMaker/${app.getVersion()}`;
    }
  } catch {
    // Non-Electron context (unit tests).
  }
  return 'SourceMovieMaker';
}

// A network that stops answering must end in a message, not an endless wait.
const FETCH_TIMEOUT_MS = 15000;
const STALL_TIMEOUT_MS = 30000;
const STALLED_MESSAGE = 'The download stopped responding. Check your internet connection and try again.';
const NO_ANSWER_MESSAGE = 'The server stopped responding. Check your internet connection and try again.';

// Raced rather than left to the abort signal alone: Electron's fetch does not reliably fail a
// body that is already being read when its request is aborted.
function withDeadline(promise, ms, controller, message) {
  let timer;
  const deadline = new Promise((_resolve, reject) => {
    timer = setTimeout(() => {
      reject(new Error(message));
      controller.abort();
    }, ms);
  });
  return Promise.race([promise, deadline]).finally(() => clearTimeout(timer));
}

/** Fetch plus reading the body (`read(response)`), as one request with one deadline. */
function fetchWithTimeout(fetchFn, url, init, read, timeoutMs = FETCH_TIMEOUT_MS) {
  const controller = new AbortController();
  const request = (async () => read(await fetchFn(url, { ...init, signal: controller.signal })))();
  return withDeadline(request, timeoutMs, controller, NO_ANSWER_MESSAGE);
}

/** A failure in words a video maker can act on, without a trailing full stop. */
function plainReason(error) {
  const text = String((error && error.message) || error);
  if (/ENOTFOUND|EAI_AGAIN|ENETUNREACH|ERR_NAME_NOT_RESOLVED|ERR_INTERNET_DISCONNECTED|ERR_NETWORK_CHANGED/.test(text)) {
    return 'there is no internet connection';
  }
  if (/ECONNREFUSED|ECONNRESET|ETIMEDOUT|ERR_CONNECTION|ERR_TIMED_OUT|stopped responding/.test(text)) {
    return 'the server did not answer';
  }
  if (/ENOSPC/.test(text)) return 'the disk is full';
  return text.replace(/\.+\s*$/, '');
}

/**
 * Stream a URL to disk, following redirects, computing its SHA-256 digest and reporting progress.
 * `opts` may be a progress callback `(received, declared) => void` or an options object:
 * `{ onProgress, fetch, userAgent, headers, signal, stallMs }`. Fails after `stallMs` without a byte.
 */
async function downloadToFile(url, destPath, opts = {}) {
  const options = typeof opts === 'function' ? { onProgress: opts } : (opts || {});
  const fetchFn = options.fetch || defaultFetch();
  const headers = { ...(options.headers || {}) };
  if (!headers['User-Agent'] && !headers['user-agent']) {
    headers['User-Agent'] = options.userAgent || defaultUserAgent();
  }
  const stallMs = options.stallMs || STALL_TIMEOUT_MS;
  const controller = new AbortController();
  const signal = options.signal ? AbortSignal.any([options.signal, controller.signal]) : controller.signal;
  const init = { redirect: 'follow', headers, signal };

  const response = await withDeadline(fetchFn(url, init), stallMs, controller, STALLED_MESSAGE);
  if (!response.ok) {
    throw new Error(`Download failed: ${response.status} ${response.statusText}.`);
  }
  const declared = Number(response.headers.get('content-length')) || 0;
  const hash = crypto.createHash('sha256');
  const handle = await fsp.open(destPath, 'w');
  let received = 0;
  try {
    const chunks = (async function* stream() { yield* response.body; }());
    for (;;) {
      // Timed per chunk, so a slow download keeps going and only a silent one fails.
      const { value, done } = await withDeadline(chunks.next(), stallMs, controller, STALLED_MESSAGE);
      if (done) break;
      const buffer = Buffer.from(value);
      await handle.writeFile(buffer);
      hash.update(buffer);
      received += buffer.length;
      if (options.onProgress) options.onProgress(received, declared);
    }
  } catch (error) {
    controller.abort();
    throw error;
  } finally {
    await handle.close();
  }
  return { sha256: hash.digest('hex'), bytes: received };
}

function extractZip(archive, destination, label = path.basename(archive), opts = {}) {
  const execFileFn = (opts && opts.execFile) || execFile;
  return new Promise((resolve, reject) => {
    execFileFn(
      systemTar(),
      ['-x', '-f', archive, '-C', destination],
      { windowsHide: true, maxBuffer: 8 * 1024 * 1024 },
      (error, _stdout, stderr) => {
        if (error) {
          reject(new Error(`Could not unpack ${label}: ${stderr || error.message}`));
          return;
        }
        resolve();
      },
    );
  });
}

function writeJsonAtomic(filePath, value, opts = {}) {
  const fsImpl = (opts && opts.fs) || fs;
  fsImpl.mkdirSync(path.dirname(filePath), { recursive: true });
  const tmpPath = `${filePath}.tmp`;
  fsImpl.writeFileSync(tmpPath, `${JSON.stringify(value, null, 2)}\n`, { encoding: 'utf8', flush: true });
  fsImpl.renameSync(tmpPath, filePath);
}

module.exports = {
  systemTar,
  downloadToFile,
  extractZip,
  writeJsonAtomic,
  fetchWithTimeout,
  plainReason,
};
