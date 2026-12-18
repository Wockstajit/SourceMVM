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

/**
 * Stream a URL to disk, following redirects, computing its SHA-256 digest and reporting progress.
 * `opts` may be a progress callback `(received, declared) => void` or an options object:
 * `{ onProgress, fetch, userAgent, headers, signal }`.
 */
async function downloadToFile(url, destPath, opts = {}) {
  const options = typeof opts === 'function' ? { onProgress: opts } : (opts || {});
  const fetchFn = options.fetch || defaultFetch();
  const headers = { ...(options.headers || {}) };
  if (!headers['User-Agent'] && !headers['user-agent']) {
    headers['User-Agent'] = options.userAgent || defaultUserAgent();
  }
  const init = { redirect: 'follow', headers };
  if (options.signal) init.signal = options.signal;

  const response = await fetchFn(url, init);
  if (!response.ok) {
    throw new Error(`Download failed: ${response.status} ${response.statusText}.`);
  }
  const declared = Number(response.headers.get('content-length')) || 0;
  const hash = crypto.createHash('sha256');
  const handle = await fsp.open(destPath, 'w');
  let received = 0;
  try {
    for await (const chunk of response.body) {
      const buffer = Buffer.from(chunk);
      await handle.writeFile(buffer);
      hash.update(buffer);
      received += buffer.length;
      if (options.onProgress) options.onProgress(received, declared);
    }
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
};
