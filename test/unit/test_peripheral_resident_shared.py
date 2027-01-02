"""Complete list route versus frozen original; catalog graph is checked separately."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_peripheral_route_fixed_json import definition, local_includes

ROOT = Path(__file__).resolve().parents[2]
CPP = ROOT / 'test/unit/cpp'
MANIFEST = CPP / 'peripheral_resident_shared_manifest.json'


def manifest():
    if hashlib.sha256(MANIFEST.read_bytes()).hexdigest() != '43dae47ef2f50cb5dead7880c0ae2ffe021b315d5d8bf763cd42bbbe110f436f':
        raise AssertionError('Frozen sharing manifest changed')
    return json.loads(MANIFEST.read_text(encoding='utf-8'))


def replace_once(body, before, after):
    if body.count(before) != 1:
        raise AssertionError('Shared-list source anchor drifted: ' + before[:100])
    return body.replace(before, after, 1)


def shared_listing(original):
    frozen = manifest()
    result = original
    for object_name in ('doc', 'itemDoc'):
        block = frozen['identity'].replace('doc[', object_name + '[')
        block = '\n'.join('        ' + line for line in block.splitlines())
        result = replace_once(result, block,
            '        addPeripheralListIdentity(' + object_name + ', config);')
    for key, indent, object_name in (('paramBlock', 8, 'doc'), ('secondParams', 12, 'itemDoc')):
        block = '\n'.join(' ' * indent + line for line in frozen[key].splitlines())
        result = replace_once(result, block,
            ' ' * indent + 'addPeripheralListParams(' + object_name + ', config);')
    result = replace_once(result,
        '    // 排序：启用的排前面，然后按名称排序\n'
        '    std::sort(ptrs.begin(), ptrs.end(), [](const PeripheralConfig* a, const PeripheralConfig* b) {\n'
        '        if (a->enabled != b->enabled) return a->enabled > b->enabled;\n'
        '        return strcmp(a->name.c_str(), b->name.c_str()) < 0;\n'
        '    });',
        '    // 排序：启用的排前面，然后按名称排序；外设数量有界，使用稳定插入排序\n'
        '    for (auto current = ptrs.begin(); current != ptrs.end(); ++current) {\n'
        '        for (auto position = current; position != ptrs.begin(); --position) {\n'
        '            auto previous = position - 1;\n'
        '            if ((*previous)->enabled > (*position)->enabled ||\n'
        '                ((*previous)->enabled == (*position)->enabled &&\n'
        '                 strcmp((*previous)->name.c_str(), (*position)->name.c_str()) <= 0)) break;\n'
        '            std::iter_swap(position, previous);\n'
        '        }\n'
        '    }')
    return result


def shared_catalog(original):
    result = original
    for name, target in (('addRoles', 'roles'), ('addOperations', 'operations')):
        result = replace_once(result,
            '    auto ' + name + ' = [&' + target + '](std::initializer_list<const char*> values) {\n'
            '        for (const char* value : values) ' + target + '.add(value);\n    };',
            '    auto ' + name + ' = [&' + target + '](std::initializer_list<const char*> values) {\n'
            '        appendCatalogCopiedValues(' + target + ', values);\n    };')
    return result


def frozen_graph():
    data = manifest()
    paths = (CPP / 'peripheral_list_shared_oracle.inc', CPP / 'peripheral_catalog_shared_oracle.inc')
    for path, expected in zip(paths, (data['listingSha256'], data['catalogOracleSha256'])):
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise AssertionError('Frozen shared-route oracle changed: ' + str(path))
    return tuple(path.read_text(encoding='utf-8') for path in paths)


def generic_catalog_branch(body):
    """Select the generic board only. Preserve all nested chip/feature guards verbatim."""
    lines, depth, include = [], 0, True
    for line in body.splitlines(keepends=True):
        directive = line.strip()
        if not depth and directive in ('#if FASTBEE_BOARD_JC1060P470C',
                                       '#if FASTBEE_BOARD_OSPTEK_4PRO', '#if !FASTBEE_BOARD_OSPTEK_4PRO'):
            depth, include = 1, directive.startswith('#if !')
            continue
        if depth:
            if directive.startswith('#if'):
                depth += 1
            elif directive == '#endif':
                depth -= 1
                if not depth:
                    include = True
                    continue
            elif depth == 1 and directive == '#elif FASTBEE_ENABLE_RGB_800X480':
                # The remaining branches describe the generic driver limits.
                lines.append(line.replace('#elif', '#if', 1))
                depth, include = 0, True
                continue
            elif depth == 1 and directive == '#else':
                include = not include
                continue
        if include:
            lines.append(line)
    if depth:
        raise AssertionError('Unbalanced board guard')
    return ''.join(lines)


def reviewed_touch_fields(source):
    """Explicit deltas from the frozen descriptor, also checked against wire JSON."""
    source = replace_once(source, """        int minimum;
        int maximum;
        const char* rgbInitProfile;""", """        uint16_t minimum;
        uint16_t maximum;
        const char* rgbInitProfile;
        uint16_t fixedHeight = 0;""")
    for anchor, flag, item in [
            ('        {"spi_tft", "ili9341", "ILI9341 SPI TFT", 128, 320, nullptr},',
             'ST7796', '{"spi_tft", "st7796", "ST7796 SPI TFT 320×480", 320, 320, nullptr, 480},'),
            ('        {"rgb", "st7701", "ST7701 RGB565 (type1)", 480, 480, "st7701_type1"},',
             'RGB_800X480', '{"rgb", "rgb565", "RGB565 DE 800×480", 800, 800, "rgb_800x480", 480},')]:
        source = replace_once(source, anchor, anchor + f'\n#if FASTBEE_ENABLE_{flag}\n        {item}\n#endif')
    source = replace_once(source, """        FastBee::setFixedJsonField(driver, "minHeight", option.minimum);
        FastBee::setFixedJsonField(driver, "maxHeight", option.maximum);""", """        FastBee::setFixedJsonField(driver, "minHeight", option.fixedHeight ? option.fixedHeight : option.minimum);
        FastBee::setFixedJsonField(driver, "maxHeight", option.fixedHeight ? option.fixedHeight : option.maximum);
#if FASTBEE_ENABLE_RGB_800X480 || FASTBEE_ENABLE_ST7796
        if (option.fixedHeight) {
            FastBee::setFixedJsonField(driver, "verificationStatus", "UNVERIFIED");
            if (!option.rgbInitProfile) {
                FastBee::setFixedJsonField(driver, "spiFrequencyMax", 12000000);
                FastBee::setFixedJsonField(driver, "touchSpiFrequencyMin", 8000000);
            } else FastBee::setFixedJsonField(driver, "requiresCommandBus", false);
        }
#endif""")
    dimensions = '        {"widthMin", 128}, {"widthMax", 320}, {"heightMin", 128}, {"heightMax", 320},'
    source = replace_once(source, dimensions, """#if FASTBEE_ENABLE_RGB_800X480
        {"widthMin", 128}, {"widthMax", 800}, {"heightMin", 128}, {"heightMax", 480},
#elif FASTBEE_ENABLE_ST7796
        {"widthMin", 128}, {"widthMax", 480}, {"heightMin", 128}, {"heightMax", 480},
#else
""" + dimensions + '\n#endif')
    clock = '        {"rgbFrequencyMin", 1000000}, {"rgbFrequencyMax", 16000000},'
    source = replace_once(source, clock, '#if FASTBEE_ENABLE_RGB_800X480\n' +
                          clock.replace('16000000', '18000000') + '\n#else\n' + clock + '\n#endif')
    active = '    FastBee::setFixedJsonField(typeObj, "featureKey", "screenPanel");'
    source = replace_once(source, active, active + """
#if FASTBEE_ENABLE_SCREEN_UI
    FastBee::setFixedJsonField(typeObj, "featureActive", FastBee::RuntimeFeatureManager::instance().shouldEnable("screenPanel"));
    FastBee::setFixedJsonField(typeObj, "maxPages", ScreenPanelSnapshot::MAX_PAGES);
    FastBee::setFixedJsonField(typeObj, "maxCards", ScreenPanelSnapshot::MAX_CARDS);
    FastBee::setFixedJsonField(typeObj, "palette", true);
    FastBee::setFixedJsonField(typeObj, "pixelArt", true);
#endif""")
    return replace_once(replace_once(source, "    addresses.add(0x14);", """    addresses.add(0x14);
#if FASTBEE_ENABLE_CST816D
    JsonObject cst = touchOptions.add<JsonObject>();
    FastBee::setFixedJsonField(cst, "backend", "cst816d");
    FastBee::setFixedJsonField(cst, "label", "CST816D I2C");
    FastBee::setFixedJsonField(cst, "displayBackend", "spi_tft");
    FastBee::setFixedJsonField(cst, "verificationStatus", "UNVERIFIED");
    FastBee::setFixedJsonField(cst, "touchSpiFrequencyMin", 4000000);
    cst["addresses"].to<JsonArray>().add(0x15);
#endif
#if FASTBEE_ENABLE_SCREEN_UI && CHIP_IS_ESP32S3 && !FASTBEE_BOARD_OSPTEK_4PRO
    JsonObject xpt = touchOptions.add<JsonObject>();
    FastBee::setFixedJsonField(xpt, "backend", "xpt2046");
    FastBee::setFixedJsonField(xpt, "label", "XPT2046 SPI（实验，需校准）");
    FastBee::setFixedJsonField(xpt, "displayBackend", "spi_tft");
    FastBee::setFixedJsonField(xpt, "requiresCalibration", true);
#endif"""), '    optionalPins.add("touchRst");', """    optionalPins.add("touchRst");
#if FASTBEE_ENABLE_SCREEN_UI && CHIP_IS_ESP32S3 && !FASTBEE_BOARD_OSPTEK_4PRO
    optionalPins.add("touchCs");
    optionalPins.add("touchMiso");
#endif""")


def checked_catalog(source):
    _, oracle = frozen_graph()
    oracle = reviewed_touch_fields(oracle)
    names = ('addSensorDriverDescriptors', 'addIoExpanderDriverDescriptors',
             'addScreenDisplayDescriptor', 'addPeripheralTypeDescriptorDetails',
             'PeripheralRouteHandler::handleGetPeripheralTypes')
    # Descriptor ownership stays frozen; the response implementation has its
    # own complete wire, lifetime, OOM and bounded-memory regression.
    for name in names[:-1]:
        expected = definition(oracle, name)
        if name == 'addPeripheralTypeDescriptorDetails':
            expected = shared_catalog(expected)
            anchor = '        case PeripheralType::GPIO_DIGITAL_OUTPUT:'
            expected = expected.replace(anchor, """#if FASTBEE_ENABLE_CAMERA
        case PeripheralType::CAMERA:
            FastBee::Camera::describeSlot(typeObj, FastBee::RuntimeFeatureManager::instance().shouldEnable("camera"));
            break;
#endif
""" + anchor, 1)
        actual = definition(source, name)
        if name in ('addIoExpanderDriverDescriptors', 'addScreenDisplayDescriptor'):
            actual = generic_catalog_branch(actual)
            if name == 'addScreenDisplayDescriptor':
                # Excluding the JC board exposes a second, nested OSPTek guard.
                actual = generic_catalog_branch(actual)
        if actual != expected:
            raise AssertionError('Catalog changed outside reviewed sharing: ' + name)
    helper = 'appendCatalogCopiedValues'
    if definition(source, helper) != definition(manifest()['addedHelpers']['copied'], helper):
        raise AssertionError('Catalog copied-string writer drifted')
    return 'namespace CatalogOracle {\n' + '\n\n'.join(
        definition(oracle, name) for name in names[:-1]) + '\n}\n'


class PeripheralResidentSharedTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which('g++') or 'D:/msys64/ucrt64/bin/g++.exe'
        if not Path(compiler).is_file():
            raise RuntimeError('C++17 compiler required')
        library = Path(os.environ.get('FASTBEE_TEST_ARDUINOJSON_INCLUDE',
                                      ROOT / '.pio/libdeps/native/ArduinoJson/src'))
        if not (library / 'ArduinoJson.h').is_file():
            raise RuntimeError('Real ArduinoJson headers required')
        source_paths = (
            ROOT / 'src/network/handlers/PeripheralRouteHandler.cpp',
            ROOT / 'src/core/PeripheralRouteMapper.cpp',
            ROOT / 'src/core/PeripheralPreflightRouteSupport.cpp',
        )
        source = '\n'.join(p.read_text(encoding='utf-8') for p in source_paths)
        original, _ = frozen_graph()
        original = original.rstrip('\n')
        current = definition(source, 'PeripheralRouteHandler::handleGetPeripherals')
        expected = shared_listing(original)
        if current != expected:
            raise AssertionError('Complete list route differs outside reviewed sharing')
        data = manifest()
        for key, name in (('identity', 'addPeripheralListIdentity'), ('params', 'addPeripheralListParams')):
            if definition(source, name) != definition(data['addedHelpers'][key], name):
                raise AssertionError('List helper drifted: ' + name)
        helper_names = ('sameText', 'isAnalogInputPeripheral', 'isDigitalInputPeripheral',
            'addDigitalInputParams', 'addAnalogInputParams', 'addServoParams', 'addUartParams',
            'addEncoderParams', 'addDisplayParams', 'addGenericPeripheralFields',
            'addP1PeripheralParams', 'addPeripheralDiagnosticCapability',
            'addPeripheralListIdentity', 'addPeripheralListParams')
        helpers = '\n\n'.join(definition(source, name) for name in helper_names)
        helpers += '\n' + definition(source, 'addPassiveBuzzerFlag')
        read_path = ROOT / 'src/network/handlers/PeripheralRouteReadSupport.h'
        read = read_path.read_text(encoding='utf-8')
        helpers += '\n' + '\n'.join(definition(read, name) for name in ('addUartRuntime', 'addEncoderReading'))
        sensor_path = ROOT / 'src/core/SensorConfigSupport.cpp'
        pca_path = ROOT / 'src/core/Pca9685ConfigSupport.cpp'
        serializers = definition(sensor_path.read_text(encoding='utf-8'), 'serializeSensorConfig')
        serializers += '\n' + definition(pca_path.read_text(encoding='utf-8'), 'serializePca9685Config')
        methods = ''
        for name, body in (('ListOracle', original), ('ListCurrent', current), ('ListDraft', expected)):
            marker = 'size_t freeHeap = ESP.getFreeHeap();'
            if body.count(marker) != 1:
                raise AssertionError('List byte-count observation seam drifted')
            body = body.replace(marker, 'sharedEffect("items-size:" + std::to_string(totalItemsSize));\n    ' + marker)
            methods += 'struct ' + name + ' { ListContext* ctx; void handleGetPeripherals(AsyncWebServerRequest*); };\n'
            methods += body.replace('PeripheralRouteHandler::', name + '::', 1) + '\n'
        harness_path = CPP / 'peripheral_list_shared_harness.cpp.in'
        program = harness_path.read_text(encoding='utf-8')
        for key, value in (('@CONFIG_SERIALIZERS@', serializers), ('@LIST_HELPERS@', helpers), ('@LIST_METHODS@', methods)):
            if program.count(key) != 1:
                raise AssertionError('Harness marker drifted: ' + key)
            program = program.replace(key, value)
        seeds = [CPP / 'peripheral_shared_probe.h', ROOT / 'include/core/PeripheralConfig.h',
                 ROOT / 'include/core/SensorDriverMetadata.h', ROOT / 'include/core/RtcBootSeedConfig.h',
                 ROOT / 'src/network/FixedJsonField.cpp', ROOT / 'src/utils/SharedJsonSerializer.cpp']
        cls.inputs = sorted(local_includes(seeds, [CPP, ROOT / 'include', ROOT / 'test/mocks', library]) | {
            Path(__file__), MANIFEST, harness_path, *source_paths, sensor_path, pca_path, read_path,
            CPP / 'peripheral_list_shared_oracle.inc', CPP / 'peripheral_catalog_shared_oracle.inc'})
        cls.inputs += sorted(library.rglob('*.h')) + sorted(library.rglob('*.hpp'))
        cls.hashes = [hashlib.sha256(p.read_bytes()).hexdigest() for p in cls.inputs]
        cls.temporary = tempfile.TemporaryDirectory(prefix='fastbee-peripheral-shared-')
        cls.addClassCleanup(cls.temporary.cleanup)
        cls.addClassCleanup(cls.verify_inputs)
        temp = Path(cls.temporary.name)
        cpp = temp / 'list.cpp'
        cpp.write_text(program, encoding='utf-8')
        cls.binary = temp / 'list.exe'
        cls.environment = dict(os.environ)
        cls.environment['PATH'] = str(Path(compiler).parent) + os.pathsep + cls.environment.get('PATH', '')
        command = [compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror',
            '-DUNIT_TEST=1', '-DARDUINOJSON_ENABLE_ARDUINO_STRING=1', '-DARDUINOJSON_ENABLE_STD_STRING=1',
            '-DARDUINOJSON_ENABLE_ARDUINO_STREAM=0', '-I' + str(CPP), '-I' + str(ROOT / 'include'),
            '-I' + str(ROOT / 'test/mocks'), '-I' + str(library), str(cpp),
            str(ROOT / 'src/network/FixedJsonField.cpp'), str(ROOT / 'src/utils/SharedJsonSerializer.cpp'),
            '-o', str(cls.binary)]
        built = subprocess.run(command, env=cls.environment, capture_output=True, text=True,
                               encoding='utf-8', errors='replace', timeout=180)
        if built.returncode:
            raise AssertionError(built.stdout + built.stderr)

    @classmethod
    def verify_inputs(cls):
        if cls.hashes != [hashlib.sha256(p.read_bytes()).hexdigest() for p in cls.inputs]:
            raise AssertionError('List differential inputs changed')

    def check_mode(self, mode):
        result = subprocess.run([str(self.binary), mode], env=self.environment, capture_output=True,
            text=True, encoding='utf-8', errors='replace', timeout=180)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_complete_list_routes(self):
        self.check_mode('values')

    def test_each_list_json_allocation(self):
        self.check_mode('oom')


if __name__ == '__main__':
    unittest.main()
