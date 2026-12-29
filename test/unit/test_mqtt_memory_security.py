"""Compile real memory protection paths; configuration is a read-only fixture.

MQTT ownership uses the production lease and stop paths. The restart/backend,
clock and platform services are mocks; this is not broker or MCU evidence.
"""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from test_sensor_publication import definition

ROOT = Path(__file__).resolve().parents[2]


class MqttMemorySecurityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which('g++') or shutil.which('clang++')
        headers = list((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h'))
        if not compiler or not headers:
            raise RuntimeError('C++17 compiler and installed ArduinoJson required')
        cls.inputs = [ROOT / name for name in (
            'src/systems/HealthMonitor.cpp', 'src/protocols/ProtocolManager.cpp',
            'include/protocols/MqttSecureIntent.h', 'include/protocols/MqttClientLease.h',
            'include/protocols/MqttMemoryDeadline.h', 'include/systems/HealthMonitor.h',
            'include/protocols/ProtocolManager.h',
            'include/protocols/MqttReportRetirement.h',
            'include/core/InternalAtomicWord.h', 'test/unit/test_mqtt_memory_security.py',
            'include/network/FixedJsonField.h', 'src/network/FixedJsonField.cpp',
            'src/core/FastBeeFramework.cpp', 'src/protocols/MQTTClient.cpp',
            'src/network/handlers/ProtocolRouteHandler.cpp',
            'src/network/handlers/MqttRouteHandler.cpp',
            'include/network/handlers/HandlerUtils.h',
            'test/unit/cpp/mqtt_memory_security_harness.cpp.in')]
        cls.hashes = [hashlib.sha256(p.read_bytes()).hexdigest() for p in cls.inputs]
        health, protocol = [p.read_text(encoding='utf-8') for p in cls.inputs[:2]]
        methods = '#include "network/FixedJsonField.h"\n' + '\n'.join(definition(health, signature) for signature in (
            'void HealthMonitor::loadPersistedMqttsDowngrade(',
            'void HealthMonitor::clearMqttMemoryOverrideState(',
            'void HealthMonitor::downgradeMqttsToMqtt(',
            'void HealthMonitor::disableMqttForMemory(',
            'void HealthMonitor::restoreMqttsAfterMemory(',
            'bool HealthMonitor::refreshMqttRecoveryAdmission(',
            'void HealthMonitor::reconcilePendingMemoryRecovery(',
            'bool HealthMonitor::isMemoryDegraded(',
            'void HealthMonitor::fillDegradationJson('))
        methods += '\n' + '\n'.join(definition(protocol, signature) for signature in (
            'FastBee::MqttClientLease ProtocolManager::acquireMQTTClient(',
            'bool ProtocolManager::stopMQTT(', 'bool ProtocolManager::finishMqttStop(',
            'void ProtocolManager::requestMqttRestartAsync('))
        # Use the loop's real pending-stop/restart and reboot decision. In the
        # owner cases, keep the production lease, config and stop guards too.
        loop = definition(protocol, 'void ProtocolManager::handle()')
        begin = loop.index('if (!mqttLifetime.available()) {')
        methods += ('\nvoid ProtocolManager::pollLifecycle() {\n' +
                    loop[begin:loop.index('\n#endif', begin)] + '\n}')
        restart = definition(protocol, 'bool ProtocolManager::restartMQTTDeferred(')
        body = restart.index('{') + 1
        methods += ('\n' + restart[:body] +
                    '\n    if (!exerciseOwner) return fixtureRestart(forceRebuild, result);\n' +
                    restart[body:restart.index('    delay(10);')] +
                    '\n    return fixtureRestart(forceRebuild, result);\n}')
        methods += '\n' + definition(health, 'static bool needsMqttsSuspension(') + '\n'
        recovery = definition(health, 'void HealthMonitor::performMemoryRecovery(')
        step = recovery.index('    if (!_mqttsMemoryDowngrade) {')
        methods += ('\nvoid HealthMonitor::pollSevereMqtt() {\n'
                    '    auto* pm = FastBeeFramework::getInstance()->getProtocolManager();\n'
                    '    auto& featureMgr = FastBee::RuntimeFeatureManager::instance();\n' +
                    definition(recovery[step:], '    if (!_mqttsMemoryDowngrade) {') + '\n}')
        # Exercise the actual timed caller and the MQTT part of NORMAL recovery.
        # Calling only disableMqttForMemory() misses flags set by its caller.
        critical = definition(health, 'void HealthMonitor::checkCriticalMemory(')
        gate = critical.index('if (criticalDuration >= CRITICAL_MQTT_STOP_DELAY_MS')
        guard = critical.rindex('#if FASTBEE_ENABLE_MQTT', 0, gate)
        methods += ('\nvoid HealthMonitor::pollCriticalMqtt(unsigned long criticalDuration) {\n' +
                    critical[guard:critical.index('#endif', gate)] + '#endif\n}')
        restore = definition(health, 'void HealthMonitor::restoreMemoryRecovery(')
        gate = restore.index('const bool mqttRecoveryAllowed = refreshMqttRecoveryAdmission();')
        guard = restore.rindex('#if FASTBEE_ENABLE_MQTT', 0, gate)
        methods += ('\nvoid HealthMonitor::restoreMemoryRecovery() {\n'
                    '++restoreCalls;\n'
                    '[[maybe_unused]] auto* pm = FastBeeFramework::getInstance()->getProtocolManager();\n' +
                    restore[guard:restore.rindex('#endif')] + '#endif\n}')
        normal_entry = health[health.index('    const bool pendingNormalRecovery ='):]
        normal_entry = normal_entry[:normal_entry.index('    // 等级变化时执行降级/恢复措施')]
        methods += ('\nvoid HealthMonitor::pollNormalMqttRecovery() {\n'
                    'const bool periphExecWorkerRecoveryPending = false;\n'
                    'const auto newLevel = MemoryGuardLevel::NORMAL;\n' + normal_entry + '\n}')
        methods += ('\nbool ProtocolManager::initializeReplacement() {\n' +
                    definition(protocol, '    if (!mqttClient->begin(500)) {') + '\nreturn true;\n}')
        cls.temp = tempfile.TemporaryDirectory(prefix='fastbee-mqtt-memory-security-')
        cls.addClassCleanup(cls.temp.cleanup)
        folder = Path(cls.temp.name)
        cpp = folder / 'memory_security.cpp'
        header = (ROOT / 'include/systems/HealthMonitor.h').read_text(encoding='utf-8')
        delay = next(line.strip() for line in header.splitlines() if 'CRITICAL_MQTT_STOP_DELAY_MS =' in line)
        harness = cls.inputs[-1].read_text(encoding='utf-8').replace('@CRITICAL_DELAY@', delay)
        owner = (ROOT / 'include/protocols/ProtocolManager.h').read_text(encoding='utf-8')
        decl = owner.index('bool restartMQTTDeferred(')
        harness = harness.replace('@RESTART_DECL@', owner[decl:owner.index(';', decl) + 1])
        cpp.write_text(harness.replace('@METHODS@', methods), encoding='utf-8')
        cls.binaries = {}
        for mqtt in (0, 1):
            binary = folder / ('memory-' + str(mqtt) + ('.exe' if os.name == 'nt' else ''))
            result = subprocess.run([compiler, '-std=c++17', '-pthread', '-Wall', '-Wextra', '-Werror',
                '-Wno-unused-parameter', '-DFASTBEE_ENABLE_MQTT=' + str(mqtt),
                '-DFASTBEE_ENABLE_STORAGE_CACHE=0', '-DFASTBEE_ENABLE_PERIPH_EXEC=0',
                '-DARDUINOJSON_ENABLE_ARDUINO_STRING=0', '-DARDUINOJSON_ENABLE_STD_STRING=1',
                '-I' + str(ROOT / 'include'), '-I' + str(headers[0].parent),
                str(cpp), str(ROOT / 'src/network/FixedJsonField.cpp'), '-o', str(binary)], capture_output=True, text=True, timeout=90)
            if result.returncode:
                raise AssertionError(result.stdout + result.stderr)
            cls.binaries[mqtt] = binary

    @classmethod
    def tearDownClass(cls):
        if cls.hashes != [hashlib.sha256(p.read_bytes()).hexdigest() for p in cls.inputs]:
            raise AssertionError('MQTT memory-security inputs changed during execution')

    def run_case(self, case, mqtt=1):
        result = subprocess.run([str(self.binaries[mqtt]), case], capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_compiled_out(self):
        self.run_case('compiled_out', 0)

    def test_legacy_disable_entry_points(self):
        # The executable owner cases exercise the deferred guard and the reboot
        # fallback. The boot scheduler and direct client load must agree.
        framework = (ROOT / 'src/core/FastBeeFramework.cpp').read_text(encoding='utf-8')
        self.assertIn('mqttEnabled = FastBee::mqttMayStart(mqttDoc["mqtt"]);', framework)
        protocol = (ROOT / 'src/protocols/ProtocolManager.cpp').read_text(encoding='utf-8')
        direct = definition(protocol, 'bool ProtocolManager::restartMQTT()')
        self.assertLess(direct.index('FastBee::mqttMayStart('), direct.index('new (std::nothrow) MQTTClient'))
        client = (ROOT / 'src/protocols/MQTTClient.cpp').read_text(encoding='utf-8')
        load = definition(client, 'bool MQTTClient::loadMqttConfig(')
        self.assertLess(load.index('_disabledByMemory = FastBee::mqttDisabledByMemory(cfg);'),
                        load.index('if (_disabledByMemory) return false;'))
        self.assertIn('if (!nested && !doc["mqtt"].isUnbound()) return false;', load)
        self.assertIn('if (!FastBee::mqttMayStart(cfg, !nested)) return false;', load)
        route = (ROOT / 'src/network/handlers/ProtocolRouteHandler.cpp').read_text(encoding='utf-8')
        self.assertIn('FastBee::mqttMayStart(mqttIn)', definition(route, 'void sendCompactMqttConfigFromFile('))
        self.assertIn('FastBee::mqttMayStart(mqtt)', definition(route, 'void sendRedactedProtocolConfigFromFile('))
        mqtt = (ROOT / 'src/network/handlers/MqttRouteHandler.cpp').read_text(encoding='utf-8')
        signature = 'static bool loadMqttStatusConfig('
        status = definition(mqtt[mqtt.rindex(signature):], signature)
        self.assertIn('enabled = FastBee::mqttMayStart(mqtt);', status)
        self.assertIn('*disabledByMemory = FastBee::mqttDisabledByMemory(mqtt);', status)
        handlers = (ROOT / 'include/network/handlers/HandlerUtils.h').read_text(encoding='utf-8')
        compact = definition(handlers, 'inline void appendMemoryDegradationStatus(')
        self.assertIn('monitor->isMqttDisabledForMemory() ? F("false") : F("true")', compact)


for _case in ('guard_choices', 'invalid_restore', 'severe_preserves', 'critical_preserves', 'stop_contention', 'absent_owner',
              'pending_normal', 'independent_recovery', 'normal_degraded', 'zero_deadline', 'expired_cooldown',
              'timed_plain', 'timed_retry', 'timed_reentry', 'timed_legacy', 'timed_tls',
              'owner_legacy', 'owner_legacy_alias', 'owner_disabled', 'owner_disabled_tls',
              'owner_busy', 'owner_busy_tls', 'owner_stop_busy',
              'owner_config_pending', 'owner_config_reboot', 'owner_config_off', 'owner_config_off_busy',
              'load_failure', 'disabled_intent', 'historical_secure', 'historical_incomplete',
              'historical_disabled', 'restart_failure', 'deferred', 'ready_mismatch',
              'changed_plain_intent', 'storage_unavailable', 'clock_wrap', 'diagnostics', 'deferred_begin_failure'):
    setattr(MqttMemorySecurityTests, 'test_' + _case, lambda self, mode=_case: self.run_case(mode))


if __name__ == '__main__':
    unittest.main()
