"""B2: exercise the real boot decision, periodic diagnostics and audio synchronization together."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_sensor_publication import definition

ROOT = Path(__file__).resolve().parents[2]


class FeatureBudgetRecheckTests(unittest.TestCase):
    def test_same_kib_still_syncs_without_changing_boot_admission(self):
        compiler = shutil.which('g++') or shutil.which('clang++')
        self.assertTrue(compiler, 'C++17 compiler required')
        library = os.environ.get('FASTBEE_TEST_ARDUINOJSON_INCLUDE')
        if not library:
            headers = sorted((ROOT / '.pio/libdeps').glob('*/ArduinoJson/src/ArduinoJson.h'))
            self.assertTrue(headers, 'Installed ArduinoJson required')
            library = headers[0].parent

        def source(name):
            return (ROOT / 'src/core' / (name + '.cpp')).read_text(encoding='utf-8')

        framework = source('FastBeeFramework')
        manager = source('RuntimeFeatureManager')
        audio = source('AudioService')
        # Count method entries only in the generated translation unit. Preserve all branches.
        def counted(text, signature, counter):
            return definition(text, signature).replace('{', '{\n    ++calls.' + counter + ';', 1)

        methods = [
            definition(manager, 'struct FeatureBundle {') + ';',
            definition(manager, 'constexpr FeatureBundle kFeatureBundles[]') + ';',
            counted(manager, 'void RuntimeFeatureManager::syncBudgetState()', 'sync'),
            counted(audio, 'void AudioService::setSuspended(', 'suspend[suspended]'),
            counted(audio, 'void AudioService::configureVoice(', 'voice[enabled]'),
            definition(audio, 'void AudioService::stopVoiceLocked()'),
        ]
        methods.extend(definition(manager, signature) for signature in (
            'void RuntimeFeatureManager::registerFeature(',
            'RuntimeFeatureManager::FeatureState* RuntimeFeatureManager::findFeature(',
            'const RuntimeFeatureManager::FeatureState* RuntimeFeatureManager::findFeature(',
            'bool RuntimeFeatureManager::shouldEnable(',
            'const char* RuntimeFeatureManager::admissionState(',
            'bool RuntimeFeatureManager::isUserEnabled(',
            'bool RuntimeFeatureManager::setUserEnabled(',
            'bool RuntimeFeatureManager::applyDependencyRules(',
            'void RuntimeFeatureManager::normalizeDependencies(',
            'RuntimeFeatureManager::UserConfigSnapshot RuntimeFeatureManager::captureUserConfig(',
            'bool RuntimeFeatureManager::restoreUserConfig(',
            'void RuntimeFeatureManager::setRuntimeDisabled(',
            'void RuntimeFeatureManager::clearRuntimeDisabled(',
        ))
        budgets = [definition(framework, 'const FastBee::FeatureBudget kFeatureBudgets[]') + ';',
                   definition(framework, 'void FastBee::FeatureBudgetRegistry::runChecks()'),
                   definition(framework, 'void FastBee::FeatureBudgetRegistry::recheck()')]
        constants = [next(line.split(';')[0] + ';' for line in audio.splitlines() if line.startswith(prefix))
                     for prefix in ('constexpr uint32_t kCleanupRetryMs =', 'constexpr size_t kAnswerBytes =')]
        code = (ROOT / 'test/unit/cpp/feature_budget_recheck_harness.cpp.in').read_text(encoding='utf-8')
        code = code.replace('// @constants@', '\n'.join(constants)).replace('// @methods@', '\n'.join(methods))
        code = code.replace('// @budgets@', '\n'.join(budgets))
        (ROOT / 'tmp').mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='fastbee-budget-recheck-', dir=ROOT / 'tmp') as tmp:
            folder = Path(tmp)
            (folder / 'core').mkdir()
            (folder / 'core/FeatureFlags.h').touch()  # Explicit host trait subset in the harness.
            cpp = folder / 'recheck.cpp'
            cpp.write_text(code, encoding='utf-8')
            exe = folder / ('recheck.exe' if os.name == 'nt' else 'recheck')
            command = [compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread',
                       f'-I{folder}', '-Iinclude', f'-I{library}', str(cpp), '-o', str(exe)]
            for argv, timeout in ((command, 60), ([str(exe)], 10)):
                result = subprocess.run(argv, cwd=ROOT, env=dict(os.environ, TMP=tmp, TEMP=tmp, TMPDIR=tmp),
                                        capture_output=True, text=True, encoding='utf-8', errors='replace',
                                        timeout=timeout)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            print(result.stdout.strip())
            self.assertEqual(result.stdout.strip(), 'B2 sync=14 warnings=3 suspend=3 resume=13 '
                             'voiceOff=5 voiceOn=8 cancel=1 requestCancel=1')


if __name__ == '__main__':
    unittest.main()
