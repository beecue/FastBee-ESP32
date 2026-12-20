"""Check the built-in plain MQTT transport without requiring an SDK or a broker."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class ConnackPollTests(unittest.TestCase):
    def test_wait_is_scoped_to_both_plain_connect_calls(self):
        source = (ROOT / "src/protocols/MQTTClient.cpp").read_text(encoding="utf-8")
        begin = source.index("bool MQTTClient::reconnect()")
        start = source.index("wifiClient.connecting = !isMqtts && !_externalClient;", begin)
        end = source.index("wifiClient.connecting = false;", start)
        self.assertEqual(source[start:end].count("ok = mqttClient.connect("), 2)
        self.assertNotRegex(source[start:end], r"\b(return|goto|throw)\b")
        self.assertLess(end, source.index("if (stopped || _reconnectLifetime.stopping())", start))

    def test_empty_poll_yields_once_and_rechecks_before_timeout(self):
        header = (ROOT / "include/protocols/MQTTClient.h").read_text(encoding="utf-8")
        client = header[header.index("class PlainClient final"):header.index("PlainClient wifiClient;")]
        harness = r"""
#include <cassert>
int ticks;
void vTaskDelay(unsigned n) { assert(n == 1); ++ticks; }
struct WiFiClient {
    int first = 0, next = 0, calls = 0;
    virtual int available() { return calls++ == 0 ? first : next; }
};
""" + client + r"""
int main() {
    PlainClient s;
    WiFiClient& io = s;
    assert(io.available() == 0 && ticks == 0 && s.calls == 1);
    s.connecting = true;
    s.calls = 0;
    s.first = 4;
    assert(io.available() == 4 && ticks == 0 && s.calls == 1);
    s.calls = 0;
    s.first = -1;
    assert(io.available() == -1 && ticks == 0 && s.calls == 1);
    s.calls = 0;
    s.first = 0;
    assert(io.available() == 0 && ticks == 1 && s.calls == 2);
    s.calls = 0;
    s.next = -1;
    assert(io.available() == -1 && ticks == 2 && s.calls == 2);
    s.calls = 0;
    s.next = 4;
    assert(io.available() == 4 && ticks == 3 && s.calls == 2);
    s.connecting = false;
    s.calls = 0;
    assert(io.available() == 0 && ticks == 3 && s.calls == 1);
}
"""
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="fastbee-connack-") as tmp:
            exe = Path(tmp) / "poll.exe"
            compiler = shutil.which("g++") or shutil.which("clang++")
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Werror", "-x", "c++", "-", "-o", exe],
                           input=harness, text=True, check=True, timeout=60)
            subprocess.run([exe], check=True, timeout=10)
