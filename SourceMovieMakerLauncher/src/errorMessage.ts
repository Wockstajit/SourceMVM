/** What went wrong, without the "Error invoking remote method ..." wrapper Electron adds. */
export function errorMessage(error: unknown) {
  const message = error instanceof Error ? error.message : String(error);
  return message.replace(/^Error invoking remote method '[^']+': (?:\w*Error: )?/, '');
}

/**
 * One readable line out of a tool's raw output. `detail` is the whole output when the summary
 * leaves something out, and '' when the summary is all there is.
 */
export function failureSummary(raw: string) {
  const text = raw.trim();
  const lines = text.split(/\r?\n/).map((line) => line.trim()).filter(Boolean);
  // PowerShell wraps its message over several lines and ends it with "At <script>:<line> char:<n>".
  const at = lines.findIndex((line) => /^At .+:\d+ char:\d+/.test(line));
  const said = at > 0 ? lines.slice(0, at) : lines;
  // Python names the failure last; PowerShell and everything else name it first.
  const traceback = said.some((line) => line.startsWith('Traceback '));
  const python = traceback ? said.filter((line) => /^[\w.]*(Error|Exception|Exit)\b/.test(line)).at(-1) ?? said.at(-1) : undefined;
  const line = (python ?? (at > 0 ? said.join(' ') : said[0]) ?? '').replace(/^.*?\.ps1\s*:\s*/, '');
  const summary = line.length > 200 ? `${line.slice(0, 199)}…` : line;
  return { summary, detail: summary === text ? '' : text };
}
