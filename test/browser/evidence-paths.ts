import * as path from 'path';

// Playwright clears outputDir at startup. Share the current run with its worker processes.
export function offlineSuiteDir(suite: string): string {
  const explicit = process.env.FASTBEE_TEST_ARTIFACT_ROOT?.trim();
  if (explicit) return path.resolve(explicit, suite);
  const webRun = process.env.WEB_CONFIGURATION_OUTPUT?.trim();
  if (webRun) {
    // Preserve the wrapper's browser-results.json location.
    return suite === 'web-configuration' ? path.resolve(webRun) : path.resolve(webRun, suite);
  }
  const run = path.resolve(__dirname, '..', '..', 'artifacts', 'offline-runs', Date.now() + '-' + process.pid);
  process.env.FASTBEE_TEST_ARTIFACT_ROOT = run;
  return path.join(run, suite);
}

export function uiScreenshotPath(fileName: string): string {
  const run = process.env.FASTBEE_TEST_ARTIFACT_ROOT?.trim() || process.env.WEB_CONFIGURATION_OUTPUT?.trim();
  const root = run || path.resolve(__dirname, '..', '..', 'artifacts', 'test-results');
  return path.resolve(root, 'ui', fileName);
}
