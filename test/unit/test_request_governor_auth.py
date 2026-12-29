import json
import subprocess
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
MODULE = ROOT / "web-src" / "js" / "request-governor.js"


NODE_SETUP = r"""
const fs = require('fs');
const vm = require('vm');

const sourcePath = process.argv[1];
let source = fs.readFileSync(sourcePath, 'utf8');
// Expose the private request function only inside this VM probe so the test
// can verify that an explicitly supplied bearer header remains supported.
const closeIndex = source.lastIndexOf('})();');
source = source.slice(0, closeIndex)
  + '\nwindow.__testRequest = request;\n'
  + source.slice(closeIndex);
const calls = [];
const storage = {
  getItem: (key) => key === 'auth_token' ? 'stale-legacy-token' : null,
  removeItem: () => {},
  setItem: () => {},
};

const sandbox = {
  console,
  Date,
  URL,
  Promise,
  AbortController,
  setTimeout,
  clearTimeout,
  location: { hostname: 'device', origin: 'http://device' },
  localStorage: storage,
  document: {
    querySelectorAll: () => [],
    getElementById: () => null,
  },
  Notification: {
    warning: () => {},
    error: () => {},
  },
  fetch: (url, options) => {
    calls.push({ url, options });
    return Promise.resolve({
      ok: true,
      status: 200,
      headers: { get: () => '' },
      json: () => Promise.resolve({ success: true }),
    });
  },
};
sandbox.window = sandbox;
vm.runInNewContext(source, sandbox, { filename: sourcePath });
"""

NODE_PROBE = NODE_SETUP + r"""

(async () => {
  await sandbox.window.apiGet('/api/health');
  await sandbox.window.__testRequest('GET', '/api/health', {
    headers: { Authorization: 'Bearer explicit-token' },
  });
  process.stdout.write(JSON.stringify(calls));
})().catch((error) => {
  console.error(error);
  process.exit(1);
});
"""


NODE_401_PROBE = NODE_SETUP + r"""
const mode = process.argv[2];
let current = 'old';
let reads = 0, requests = 0, warnings = 0, closed = 0;
const removed = [], timers = [];
const login = {style: {display: 'none'}};
const container = {classList: {add: name => { if (name === 'fb-hidden') container.hidden = true; }}};
sandbox.document.getElementById = id => id === 'login-page' ? login : id === 'app-container' ? container : null;
sandbox.Notification.warning = () => { warnings++; };
sandbox.AppState = {closeAllOverlays: () => { closed++; }};
sandbox.setTimeout = (callback, ms) => {
  if (ms !== 1500) return setTimeout(callback, ms);
  timers.push(callback);
  return null;
};
storage.getItem = key => {
  if (key !== 'auth_token') return null;
  reads++;
  if (mode === 'blocked-read' || (mode === 'blocked-redirect' && reads === 2))
    throw new Error('storage blocked');
  return current;
};
storage.removeItem = key => {
  if (mode === 'blocked-remove') throw new Error('storage blocked');
  removed.push(key);
  if (key === 'auth_token') current = null;
};
sandbox.fetch = async () => {
  requests++;
  if (mode === 'rotated') current = 'new';
  return {ok: false, status: 401, headers: {get: () => null}, json: async () => ({})};
};

(async () => {
  let status, handled;
  try {
    await sandbox.__testRequest('POST', '/api/fixture', {
      headers: {Authorization: 'Bearer old'}, body: '{}',
    });
  } catch (error) {
    status = error.status;
    handled = error._handled;
  }
  if (mode === 'new-login') current = 'new';
  for (const callback of timers) callback();
  process.stdout.write(JSON.stringify({
    status, handled, requests, warnings, closed, removed, timers: timers.length,
    hidden: !!container.hidden, login: login.style.display, preserved: current === 'new',
  }));
})().catch(() => { process.exitCode = 1; });
"""


class RequestGovernorAuthTests(unittest.TestCase):
    def run_probe(self):
        result = subprocess.run(
            ["node", "-e", NODE_PROBE, str(MODULE)],
            cwd=ROOT,
            check=True,
            capture_output=True,
            text=True,
        )
        return json.loads(result.stdout)

    def run_unauthorized(self, mode):
        result = subprocess.run(
            ["node", "-e", NODE_401_PROBE, str(MODULE), mode],
            cwd=ROOT,
            timeout=12,
            check=True,
            capture_output=True,
            text=True,
        )
        state = json.loads(result.stdout)
        self.assertEqual(401, state["status"])
        self.assertTrue(state["handled"])
        self.assertEqual(1, state["requests"], "never replay the rejected operation")
        return state

    def test_401_from_rotated_credential_keeps_new_session(self):
        state = self.run_unauthorized("rotated")
        self.assertTrue(state["preserved"])
        self.assertEqual([], state["removed"])
        self.assertEqual((0, 0, 0), (state["closed"], state["warnings"], state["timers"]))
        self.assertEqual(("none", False), (state["login"], state["hidden"]))

    def test_401_redirect_does_not_replace_new_login(self):
        state = self.run_unauthorized("new-login")
        self.assertEqual(["auth_token", "sessionId"], state["removed"])
        self.assertEqual((1, 1, 1), (state["closed"], state["warnings"], state["timers"]))
        self.assertTrue(state["preserved"])
        self.assertEqual(("none", False), (state["login"], state["hidden"]))

    def test_401_handles_unavailable_storage_without_losing_http_error(self):
        for mode in ("blocked-read", "blocked-remove", "blocked-redirect"):
            with self.subTest(mode=mode):
                state = self.run_unauthorized(mode)
                self.assertEqual((1, 1, 1), (state["closed"], state["warnings"], state["timers"]))
                self.assertEqual(("flex", True), (state["login"], state["hidden"]))

    def test_legacy_local_storage_token_is_not_sent(self):
        calls = self.run_probe()
        self.assertGreaterEqual(len(calls), 1)
        options = calls[0]["options"]
        self.assertEqual("include", options["credentials"])
        headers = options.get("headers") or {}
        self.assertNotIn("Authorization", headers)
        self.assertNotIn("authorization", headers)

    def test_explicit_bearer_header_is_preserved(self):
        calls = self.run_probe()
        self.assertGreaterEqual(len(calls), 2)
        headers = calls[1]["options"].get("headers") or {}
        self.assertEqual("Bearer explicit-token", headers.get("Authorization"))

    def test_request_path_does_not_read_legacy_token(self):
        source = MODULE.read_text(encoding="utf-8")
        request_start = source.index("function request(")
        error_handler_start = source.index("function _handleHttpError(", request_start)
        request_body = source[request_start:error_handler_start]
        self.assertNotIn(
            "localStorage.getItem('auth_token')",
            request_body,
            "request() must not implicitly promote a legacy storage token to Authorization",
        )
        self.assertIn("getExplicitBearerToken(headers)", request_body)


if __name__ == "__main__":
    unittest.main()
