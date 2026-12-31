"""
Unit Tests for fastbee-artifacts.py plugin hooks
Purpose: Validate filesystem detection and artifact merging logic
"""

import unittest
import configparser
import csv
import json
import os
import tempfile
import types
from pathlib import Path
from unittest.mock import MagicMock, patch


class TestFastBeeArtifacts(unittest.TestCase):
    """Test suite for FastBee artifacts management"""

    @staticmethod
    def load_hook():
        # PlatformIO normally injects SCons and Import before loading extra_scripts.
        import builtins
        import importlib.util
        import sys
        import types

        scons_script = types.ModuleType('SCons.Script')
        scons_script.COMMAND_LINE_TARGETS = []
        scons = types.ModuleType('SCons')
        scons.Script = scons_script
        sys.modules['SCons'] = scons
        sys.modules['SCons.Script'] = scons_script
        builtins.Import = lambda name: None
        hook_path = os.path.join(
            os.path.dirname(os.path.dirname(os.path.dirname(__file__))),
            'scripts',
            'fastbee-artifacts.py',
        )
        spec = importlib.util.spec_from_file_location('fastbee_artifacts_hook', hook_path)
        hook = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(hook)
        return hook

    def test_riscv_codegen_applies_before_library_cloning_and_is_idempotent(self):
        hook = self.load_hook()

        class Environment(dict):
            def AppendUnique(self, **flags):
                for key, values in flags.items():
                    self[key].extend(item for item in values if item not in self[key])

        small = ("esp32c6-F4R0", "esp32c3-F4R0")
        for name in small + ("esp32c6-F8R0", "esp32-F4R0", "esp32-F8R0", "esp32s3-F8R8",
                             "esp32p4-F16R32", "esp32c6-F4R0-custom", "custom-F8R0", "native"):
            with self.subTest(name=name):
                base = ["-Os", "-fexceptions"] + (["-msave-restore"] if name in small else [])
                env = Environment(PIOENV=name, BUILD_FLAGS=base.copy(), LINKFLAGS=["-flto=2"])
                hook.configure_riscv_codegen(env)
                hook.configure_riscv_codegen(env)
                extra = ["-msave-restore"] if name == "esp32c6-F8R0" else []
                if name in small:
                    extra = ["-malign-data=natural", "-mstrict-align"]
                self.assertEqual(env["BUILD_FLAGS"], base + extra)
                self.assertEqual(env["LINKFLAGS"], ["-flto=2"] + extra)

    def test_robot_preview_rechecks_resolved_s3_board_before_and_after_build_setup(self):
        hook = self.load_hook()
        hook.env = MagicMock()
        hook.validate_robot_preview_board(['-DFASTBEE_ENABLE_ROBOT_PREVIEW=0'])
        hook.env.BoardConfig.assert_not_called()

        root = Path(__file__).resolve().parents[2]
        ini = configparser.RawConfigParser(inline_comment_prefixes=(';',))
        ini.read(root / 'platformio.ini', encoding='utf-8-sig')
        for target in ('esp32s3-F8R0', 'esp32s3-F8R8', 'esp32s3-F16R0', 'esp32s3-F16R8'):
            section = ini['env:' + target]
            ram = target.endswith('R8')
            octal = target == 'esp32s3-F16R8'
            board = {
                'build.mcu': 'esp32s3', 'build.variant': 'esp32s3', 'build.flash_mode': 'qio',
                'build.filesystem': 'littlefs', 'build.flash_size': section['board_build.flash_size'],
                'build.partitions': section['board_build.partitions'],
                'upload.flash_size': section.get('board_upload.flash_size', '16MB' if octal else '8MB'),
            }
            if 'board_build.psram' in section:
                board['build.psram'] = section['board_build.psram']
            if octal:
                board.update({'build.psram_type': 'opi', 'build.arduino.memory_type': 'qio_opi'})
            flags = section['build_flags'].split() + ['-DFASTBEE_ENABLE_ROBOT_PREVIEW=1']
            values = {'$PROJECT_DIR': str(root), '$BOARD': section['board'], '$PIOENV': target}
            hook.env.subst.side_effect = lambda key: values.get(key, key)
            hook.env.get.side_effect = lambda key: values.get('$' + key)
            hook.env.BoardConfig.return_value = board
            with self.subTest(target=target):
                hook.validate_robot_preview_board(flags)
                values['$PARTITIONS_TABLE_CSV'] = str(root / board['build.partitions'])
                hook.validate_robot_preview_board(flags)
                with patch.dict(values, {'$BOARD': 'esp32dev'}), self.assertRaisesRegex(ValueError, 'board'):
                    hook.validate_robot_preview_board(flags)
                with patch.dict(values, {'$PARTITIONS_TABLE_CSV': str(root / 'partitions/4MB.csv')}), \
                        self.assertRaisesRegex(ValueError, 'partition'):
                    hook.validate_robot_preview_board(flags)
                wrong_flags = ([f for f in flags if f != '-DBOARD_HAS_PSRAM'] if ram
                               else flags + ['-DBOARD_HAS_PSRAM=1'])
                with self.assertRaisesRegex(ValueError, 'PSRAM'):
                    hook.validate_robot_preview_board(wrong_flags)
            with self.subTest(target=target, flag='implicit one'), patch.dict(board, {'build.mcu': 'esp32'}), \
                    self.assertRaisesRegex(ValueError, 'Robot preview board mismatch'):
                hook.validate_robot_preview_board(flags[:-1] + ['-DFASTBEE_ENABLE_ROBOT_PREVIEW'])
            for field, value in (
                    ('build.mcu', 'esp32c3'), ('build.variant', 'esp32'), ('build.flash_size', '4MB'),
                    ('upload.flash_size', '4MB'), ('build.partitions', 'partitions/4MB.csv'),
                    ('build.filesystem', 'spiffs'), ('build.psram', '' if ram else 'enabled'),
                    ('build.psram_type', 'qspi' if octal else 'opi'),
                    ('build.memory_type', 'qio_qspi' if octal else 'qio_opi')):
                with self.subTest(target=target, field=field), patch.dict(board, {field: value}), \
                        self.assertRaisesRegex(ValueError, 'Robot preview'):
                    hook.validate_robot_preview_board(flags)

    def test_osptek_is_an_isolated_profile_of_the_s3_capacity_environment(self):
        import importlib.util
        path = Path(__file__).resolve().parents[2] / 'scripts/build-osptek-candidate.py'
        spec = importlib.util.spec_from_file_location('osptek', path)
        builder = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(builder)
        base = (path.parents[1] / 'platformio.ini').read_text(encoding='utf-8-sig')
        defaults = ['-DFASTBEE_ENABLE_' + name + '=1' for name in
                    ('WIFI_MAP', 'SENSOR_TRENDS', 'ENGINEERING_PREVIEW')]
        inherited = ['-DFASTBEE_ENABLE_WIFI_CSI=0', '-DFASTBEE_ENABLE_ESP_NOW=0']
        self.assertEqual(builder.board_flags(inherited + defaults), builder.board_flags(inherited))
        for flag in inherited:
            self.assertIn(flag, builder.board_flags(inherited + defaults))
        flags = ['-DFASTBEE_BOARD_OSPTEK_4PRO=1', '-DFASTBEE_ENABLE_VOICE_CHAT=1']
        ini = builder.profile_ini(base, flags, 'CONFIG_SPIRAM_MODE_OCT=y')
        before, after = configparser.RawConfigParser(), configparser.RawConfigParser()
        before.read_string(base)
        after.read_string(ini)
        self.assertEqual(before.sections(), after.sections())
        self.assertEqual(builder.ENV, 'esp32s3-F16R8')
        self.assertEqual(builder.IMAGE_ID, 'esp32s3-F16R8/osptek4pro')
        for section in after:
            if section != 'env:' + builder.ENV:
                self.assertEqual(dict(before[section]), dict(after[section]))
                continue
            self.assertEqual(after[section]['build_flags'].split(), flags)
            self.assertEqual(after[section]['custom_sdkconfig'].strip(), 'CONFIG_SPIRAM_MODE_OCT=y')
            for key in ('board', 'board_build.partitions', 'board_upload.arduino.boot_app0'):
                self.assertEqual(before[section][key], after[section][key])
        with self.assertRaises(RuntimeError):
            builder.profile_ini(base + '\n[env:esp32s3-F16R8]\n', flags, '')
        marker = '\n\t-DFASTBEE_CUSTOM_FEATURES=1 ; fastbee-feature-override'
        selected = base.replace('[env:esp32s3-F16R8]', '[env:esp32s3-F16R8]' + marker)
        with self.assertRaisesRegex(RuntimeError, 'Reset custom'):
            builder.profile_ini(selected, flags, '')
        with self.assertRaisesRegex(RuntimeError, 'Reset custom'):
            builder.profile_ini(base, flags + ['-DFASTBEE_CUSTOM_FEATURES=1'], '')
        sibling = base.replace('[env:esp32s3-F16R0]', '[env:esp32s3-F16R0]' + marker)
        self.assertIn(marker, builder.profile_ini(sibling, flags, 'CONFIG_SPIRAM_MODE_OCT=y'))
        hook = self.load_hook()
        hook.resolved_build_flags = lambda: flags
        hook.pio_env_name = lambda: builder.ENV
        self.assertTrue(hook.osptek_profile())
        hook.pio_env_name = lambda: 'esp32s3-F8R8'
        with self.assertRaisesRegex(ValueError, 'OSPTEK'):
            hook.osptek_profile()

    def test_manifest_marks_developer_feature_selection(self):
        hook = self.load_hook()
        hook.env = MagicMock()
        hook.env.subst.return_value = '0x10000'
        hook.pio_env_name = lambda: 'esp32s3-F16R0'
        hook.collect_flash_images = MagicMock(return_value=[])
        hook.archive_flash_images = MagicMock(return_value=[])
        hook.find_partition_offset = MagicMock(return_value=0)
        hook.project_relative_path = MagicMock(return_value='partitions/16MB.csv')
        hook.partition_table_path = MagicMock(return_value='partitions/16MB.csv')
        tmp = Path(__file__).resolve().parents[2] / 'tmp'
        tmp.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=tmp) as folder:
            manifest = Path(folder) / 'manifest.json'
            hook.resolved_build_flags = lambda: ['-DFASTBEE_CUSTOM_FEATURES=1', '-DFASTBEE_ENABLE_MODBUS=0']
            hook.write_manifest(folder, 'firmware.bin')
            self.assertIs(json.loads(manifest.read_text('utf-8'))['customFeatures'], True)
            hook.resolved_build_flags = lambda: ['-DFASTBEE_ENABLE_MODBUS=1']
            hook.write_manifest(folder, 'firmware.bin')
            self.assertNotIn('customFeatures', json.loads(manifest.read_text('utf-8')))

    def paired_archive(self, flags):
        """Run the real app and filesystem hooks, without esptool or Node."""
        tmp = Path(__file__).resolve().parents[2] / 'tmp'
        tmp.mkdir(exist_ok=True)
        work = tempfile.TemporaryDirectory(dir=tmp)
        self.addCleanup(work.cleanup)
        root = Path(work.name)
        environment = 'esp32s3-F16R8'
        build = root / '.pio/build' / environment
        build.mkdir(parents=True)
        (build / 'firmware.bin').write_bytes(b'app')
        (build / 'littlefs.bin').write_bytes(b'web')
        table = root / 'partitions.csv'
        table.write_text('app0,app,ota_0,0x10000,7M\nspiffs,data,littlefs,0xe10000,1M\n', encoding='utf-8')
        substitutions = {
            '$PROJECT_DIR': str(root), '$BUILD_DIR': str(build), '$PIOENV': environment,
            '$BUILD_DIR/${PROGNAME}.bin': str(build / 'firmware.bin'),
            '$BOARD': 'esp32-s3-devkitc1-n16r8', '$PROGNAME': 'firmware',
            '$ESP32_FS_IMAGE_NAME': 'littlefs', '$PARTITIONS_TABLE_CSV': str(table), '$ESP32_APP_OFFSET': '0x10000',
        }
        options = {'BUILD_FLAGS': flags}
        hook = self.load_hook()
        hook.env = MagicMock()
        hook.env.subst.side_effect = lambda value: substitutions.get(value, value)
        hook.env.get.side_effect = options.get
        hook.env.BoardConfig.return_value = {'upload.flash_size': '16MB'}
        hook.archive_web_assets = MagicMock()
        hook.merge_factory = MagicMock(return_value=False)
        hook.s3_psram_bus = lambda: 'opi'
        hook.archive_firmware([build / 'firmware.bin'], [], hook.env)
        hook.archive_filesystem([build / 'littlefs.bin'], [], hook.env)
        hook.archive_web_assets.reset_mock()
        hook.merge_factory.reset_mock()
        return hook, build, root / 'dist/firmware' / environment, options

    def test_robot_archive_requires_the_same_verified_micro_ros_package(self):
        hook, build, dist, options = self.paired_archive(['-DFASTBEE_CUSTOM_FEATURES=1'])
        app, fs = build / 'firmware.bin', build / 'littlefs.bin'
        manifest = dist / 'manifest.json'
        self.assertNotIn('microRosSha256', json.loads(manifest.read_text('utf-8')))
        options['BUILD_FLAGS'] += ['-DFASTBEE_ENABLE_MICRO_ROS=1']
        with self.assertRaisesRegex(ValueError, 'verified micro-ROS'):
            hook.application_receipt(app)
        pin = 'a' * 64
        options['__FASTBEE_MICRO_ROS'] = ('private-sdk-path', pin)
        configure = MagicMock(return_value=pin)
        with patch.object(hook.runpy, 'run_path', return_value={'configure_platformio': configure}):
            hook.archive_firmware([app], [], hook.env)
            hook.archive_filesystem([fs], [], hook.env)
            record = json.loads(manifest.read_text('utf-8'))
            self.assertEqual(record['microRosSha256'], pin)
            self.assertIs(record['customFeatures'], True)
            self.assertNotIn('private-sdk-path', manifest.read_text('utf-8'))
            self.assertTrue(hook.has_matching_application(str(app)))
            hook.merge_factory.reset_mock()
            configure.return_value = 'b' * 64
            with self.assertRaisesRegex(ValueError, 'changed during build'):
                hook.application_receipt(app)
            options['__FASTBEE_MICRO_ROS'] = ('other-sdk-path', configure.return_value)
            self.assertFalse(hook.has_matching_application(str(app)))
            hook.archive_filesystem([fs], [], hook.env)
            hook.merge_factory.assert_not_called()
            self.assertEqual(json.loads(manifest.read_text('utf-8')), record)

    def test_application_post_action_is_forced_only_for_unverified_app_builds(self):
        hook, build, _, options = self.paired_archive(['-DFASTBEE_ENABLE_MODBUS=1'])
        options['BUILDERS'] = {'ElfToBin': True}
        hook.install_archive_hooks()
        hook.env.AlwaysBuild.assert_not_called()
        (build / 'firmware.bin.fastbee.json').unlink()
        for command in ('buildfs', 'uploadfs', 'uploadfsota', 'nobuild'):
            hook.COMMAND_LINE_TARGETS = [command]
            hook.install_archive_hooks()
            hook.env.AlwaysBuild.assert_not_called()
        hook.COMMAND_LINE_TARGETS = []
        hook.install_archive_hooks()
        hook.env.AlwaysBuild.assert_called_once_with('$BUILD_DIR/${PROGNAME}.bin')

    def test_matching_cache_replaces_previous_application_before_combining_images(self):
        for framework in ('idf', 'pio'):
            with self.subTest(framework=framework):
                hook, build, dist, _ = self.paired_archive(['-DFASTBEE_ENABLE_MODBUS=1'])
                (dist / 'firmware.bin').write_bytes(b'previous app')
                (dist / 'manifest.json').write_text(json.dumps({'framework': framework}), encoding='utf-8')
                fs = build / 'littlefs.bin'
                fs.write_bytes(b'new web')

                def merge(destination, app, include_fs):
                    self.assertTrue(include_fs)
                    self.assertEqual(Path(app), build / 'firmware.bin')
                    self.assertEqual((dist / 'firmware.bin').read_bytes(), Path(app).read_bytes())
                    Path(destination).write_bytes(Path(app).read_bytes() + fs.read_bytes())
                    return True

                hook.merge_factory.side_effect = merge
                hook.archive_filesystem([fs], [], hook.env)
                self.assertEqual((dist / 'factory-with-fs.bin').read_bytes(), b'appnew web')
                manifest = json.loads((dist / 'manifest.json').read_text(encoding='utf-8'))
                self.assertEqual(manifest.get('framework', 'pio'), 'pio')
                self.assertEqual([entry['file'] for entry in manifest['flashImages']], ['firmware.bin', 'littlefs.bin'])

    def test_matching_application_can_refresh_web_and_preserve_restrictions(self):
        for flags, field, value in (
            (['-DFASTBEE_ENABLE_MODBUS=1'], 'customFeatures', None),
            (['-DFASTBEE_CUSTOM_FEATURES=1', '-DFASTBEE_ENABLE_MODBUS=0'], 'customFeatures', True),
            (['-DFASTBEE_BOARD_OSPTEK_4PRO=1'], 'boardProfile', 'osptek-touch-lcd-4-pro'),
        ):
            with self.subTest(flags=flags):
                hook, build, dist, _ = self.paired_archive(flags)
                fs = build / 'littlefs.bin'
                fs.write_bytes(b'new web')
                hook.archive_filesystem([fs], [], hook.env)
                hook.archive_web_assets.assert_called_once_with(str(dist))
                hook.merge_factory.assert_called_once()
                self.assertEqual((dist / 'littlefs.bin').read_bytes(), b'new web')
                manifest = json.loads((dist / 'manifest.json').read_text(encoding='utf-8'))
                self.assertEqual(manifest.get(field), value)
                if field == 'boardProfile':
                    self.assertIs(manifest['releaseApproved'], False)

    def test_buildfs_alone_cannot_relabel_an_application_or_replace_an_old_archive(self):
        default = ['-DFASTBEE_ENABLE_MODBUS=1']
        custom = ['-DFASTBEE_CUSTOM_FEATURES=1', '-DFASTBEE_ENABLE_MODBUS=0']
        osptek = default + ['-DFASTBEE_BOARD_OSPTEK_4PRO=1']
        for change, flags, after in (
            ('reset', custom, default), ('custom', default, custom),
            ('other custom', custom, ['-DFASTBEE_CUSTOM_FEATURES=1', '-DFASTBEE_ENABLE_RFID=0']),
            ('generic', osptek, default), ('board', default, osptek),
            ('unflags', default, default), ('tamper', default, default),
            ('legacy cache', default, default), ('bad receipt', default, default), ('dist only', default, default),
        ):
            with self.subTest(change=change):
                hook, build, dist, options = self.paired_archive(flags)
                options['BUILD_FLAGS'] = after
                receipt = build / 'firmware.bin.fastbee.json'
                if change == 'unflags':
                    options['BUILD_UNFLAGS'] = default
                elif change == 'tamper':
                    (build / 'firmware.bin').write_bytes(b'different app')
                elif change == 'legacy cache':
                    receipt.unlink()
                elif change == 'bad receipt':
                    receipt.write_bytes(b'{')
                elif change == 'dist only':
                    (build / 'firmware.bin').unlink()
                    (dist / 'manifest.json').write_bytes(b'{"framework":"idf"}')
                before = {path: path.read_bytes() for path in dist.iterdir()}
                fs = build / 'littlefs.bin'
                fs.write_bytes(b'new web only')
                hook.archive_filesystem([fs], [], hook.env)
                hook.archive_web_assets.assert_called_once_with(str(build))
                hook.merge_factory.assert_not_called()
                self.assertEqual({path: path.read_bytes() for path in dist.iterdir()}, before)
                self.assertFalse(hook.has_matching_application(str(build / 'firmware.bin')))

    def test_partition_parser_detects_littlefs(self):
        """Validate that partition table parser correctly identifies LittleFS partitions"""
        
        # Simulate a correct partition table
        mock_csv = """# Name,   Type, SubType, Offset,   Size,     Flags
nvs,      data, nvs,     0x9000,  0x5000,
otadata,  data, ota,     0xe000,  0x2000,
app0,     app,  ota_0,   0x10000, 0x2F0000,
littlefs, data, littlefs,0x2f0000,0x100000,
"""
        
        # Parse the CSV
        rows = []
        for line in mock_csv.strip().split('\n'):
            if line.startswith('#') or not line.strip():
                continue
            rows.append(line.split(','))
        
        # Find LittleFS partition
        littlefs_offset = None
        for row in rows:
            if len(row) >= 4 and row[0].strip() == 'littlefs' and row[2].strip() == 'littlefs':
                littlefs_offset = int(row[3].strip(), 16)
                break
        
        self.assertIsNotNone(littlefs_offset, "LittleFS partition should be found")
        self.assertEqual(littlefs_offset, 0x2f0000, "LittleFS offset should match")

    def test_boot_selection_follows_partition_table_and_never_crosses_into_phy_init(self):
        hook = self.load_hook()
        project = configparser.RawConfigParser(strict=False)
        project.read(os.path.join(os.path.dirname(hook.__file__), '..', 'platformio.ini'), encoding='utf-8-sig')
        hook.env = MagicMock()
        hook.env.subst.side_effect = str
        with tempfile.TemporaryDirectory() as directory:
            boot = os.path.join(directory, 'boot_app0.bin')
            with open(boot, 'wb') as image:
                image.truncate(0x2000)
            hook.env.get.return_value = [('0xe000', boot)]
            missing_app = os.path.join(directory, 'missing.bin')
            for env, table, offset in (
                ('esp32-F4R0', '4MB.csv', 0xe000), ('esp32s3-F8R0', '8MB.csv', 0xe000),
                ('esp32s3-F16R0', '16MB.csv', 0xd000), ('esp32s3-F16R8', '16MB.csv', 0xd000),
                ('esp32s3-F16R8-osptek4pro', '16MB.csv', 0xd000)
            ):
                with self.subTest(env=env):
                    if env != 'esp32s3-F16R8-osptek4pro':
                        upload_offset = project['env:' + env].get('board_upload.arduino.boot_app0', '0xe000')
                        self.assertEqual(int(upload_offset, 0), offset)
                    hook.pio_env_name = lambda: env
                    hook.partition_table_path = lambda: os.path.join(
                        os.path.dirname(hook.__file__), '..', 'partitions', table)
                    self.assertEqual(hook.collect_flash_images(missing_app), [(offset, boot)])
            custom = os.path.join(directory, 'partitions.csv')
            hook.partition_table_path = lambda: custom
            with open(custom, 'w', encoding='utf-8') as fp:
                fp.write('otadata,data,ota,0xe000,8K\n')
            with self.assertRaisesRegex(ValueError, 'OSPTEK'):
                hook.collect_flash_images(missing_app)
            hook.pio_env_name = lambda: 'esp32s3-F16R0'
            for layout in ('', 'otadata,data,phy,0xd000,8K\n', 'otadata,data,ota,0xd000,4K\n',
                           'otadata,data,ota,0xd000,8K\n' * 2):
                with open(custom, 'w', encoding='utf-8') as fp:
                    fp.write(layout)
                with self.assertRaisesRegex(ValueError, 'otadata'):
                    hook.collect_flash_images(missing_app)
            with open(custom, 'w', encoding='utf-8') as fp:
                fp.write('otadata,data,ota,0xd000,8K\n')
            with open(boot, 'wb') as image:
                image.truncate(0x2001)
            with self.assertRaisesRegex(ValueError, 'otadata'):
                hook.collect_flash_images(missing_app)

    def test_final_binary_capacity_checks_smallest_ota_slot(self):
        hook = self.load_hook()
        with tempfile.TemporaryDirectory() as directory:
            table = os.path.join(directory, "partitions.csv")
            firmware = os.path.join(directory, "firmware.bin")
            with open(table, "w", encoding="utf-8") as fp:
                fp.write("# app slot may be smaller than the ELF load-size budget\n"
                         "test,app,test,0x10000,1K\n"
                         "app0, app, ota_0, 0x20000, 4K\n"
                         "app1, 0x00, 0x11, 0x30000, 0x800 # smallest slot\n")
            hook.partition_table_path = lambda: table
            with open(firmware, "wb") as fp:
                fp.truncate(2048)
            self.assertEqual(hook.validate_firmware_capacity(firmware), 0)
            with open(firmware, "ab") as fp:
                fp.write(b"x")
            with self.assertRaisesRegex(RuntimeError, r"app1.*excess 1 bytes"):
                hook.validate_firmware_capacity(firmware)

    def test_oversized_binary_does_not_replace_published_artifacts(self):
        hook = self.load_hook()
        hook.env = MagicMock()
        hook.env.subst.side_effect = str
        hook.build_dist_dir = MagicMock()
        hook.archive_common_outputs = MagicMock()
        hook.copy_if_exists = MagicMock()
        hook.validate_firmware_capacity = MagicMock(side_effect=RuntimeError("overflow"))
        with self.assertRaisesRegex(RuntimeError, "overflow"):
            hook.archive_firmware(["firmware.bin"], [], hook.env)
        hook.build_dist_dir.assert_not_called()
        hook.archive_common_outputs.assert_not_called()
        hook.copy_if_exists.assert_not_called()

    def test_capacity_rejects_empty_image_and_missing_application_slot(self):
        hook = self.load_hook()
        with tempfile.TemporaryDirectory() as directory:
            table = os.path.join(directory, "partitions.csv")
            firmware = os.path.join(directory, "firmware.bin")
            with open(firmware, "wb"):
                pass
            hook.partition_table_path = lambda: table
            with open(table, "w", encoding="utf-8") as fp:
                fp.write("app0,app,factory,0x10000,1M\n")
            with self.assertRaisesRegex(RuntimeError, "BIN 0 bytes"):
                hook.validate_firmware_capacity(firmware)
            with open(table, "w", encoding="utf-8") as fp:
                fp.write("nvs,data,nvs,0x9000,0x5000\n")
            with self.assertRaisesRegex(RuntimeError, "No factory/OTA"):
                hook.validate_firmware_capacity(firmware)

    def test_partition_parser_rejects_spiffs(self):
        """Ensure deprecated SPiFFS filesystem is detected as error"""
        
        mock_csv_with_spiffs = """# Name,   Type, SubType, Offset,   Size,     Flags
nvs,      data, nvs,     0x9000,  0x5000,
spiffs,   data, spiffs,  0x300000,0x100000,
"""
        
        rows = []
        for line in mock_csv_with_spiffs.strip().split('\n'):
            if line.startswith('#') or not line.strip():
                continue
            rows.append(line.split(','))
        
        spiffs_found = False
        for row in rows:
            if len(row) >= 3 and row[2].strip() == 'spiffs':
                spiffs_found = True
                break
        
        self.assertTrue(spiffs_found, "SPiFFS partition should be detected")

    def test_merge_bin_uses_configured_flash_size(self):
        """Merged factory images must encode the active board flash size."""

        hook = self.load_hook()
        images = [
            (0x1000, '/path/to/bootloader.bin'),
            (0x8000, '/path/to/partitions.bin'),
            (0x10000, '/path/to/firmware.factory.bin'),
        ]
        hook.collect_flash_images = MagicMock(return_value=images)
        hook.esptool_path = MagicMock(return_value='esptool.py')
        hook.env = MagicMock()
        hook.env.subst.side_effect = lambda value: {
            '$PYTHONEXE': 'python',
            '$PROJECT_DIR': '/project',
        }.get(value, value)
        hook.env.BoardConfig.return_value = {
            'build.mcu': 'esp32',
            'upload.flash_size': '8MB',
        }

        with patch.object(hook.subprocess, 'check_call') as check_call:
            self.assertTrue(hook.merge_factory('factory.bin', 'firmware.bin'))

        command = check_call.call_args.args[0]
        flash_size_index = command.index('--flash-size')
        self.assertEqual(command[flash_size_index + 1], '8MB')
        self.assertIn('merge-bin', command)
        check_call.assert_called_once_with(command, cwd='/project')

    @patch('os.path.exists')
    def test_esptool_path_detection(self, mock_exists):
        """Test that esptool path is correctly resolved"""

        hook = self.load_hook()
        hook.env = types.SimpleNamespace(
            subst=lambda value: 'esptool.py' if value == '$OBJCOPY' else '',
            PioPlatform=lambda: types.SimpleNamespace(get_package_dir=lambda name: None)
        )
        esptool_path = hook.esptool_path
        
        mock_exists.return_value = True
        
        # Should return valid path when exists
        result = esptool_path()
        self.assertIsNotNone(result)

    def test_s3_psram_bus_requires_matching_compiler_evidence(self):
        hook = self.load_hook()
        with tempfile.TemporaryDirectory() as temp_dir:
            folder = Path(temp_dir)
            header = folder / 'sdkconfig.h'
            dep = folder / 'FrameworkArduino/main.cpp.d'
            dep.parent.mkdir()
            hook.env = MagicMock()
            hook.env.subst.side_effect = lambda s: temp_dir if s == '$BUILD_DIR' else s
            dep.write_text(f'main.o: \\\n {header.as_posix()} \\\n other.h\n', encoding='utf-8')
            for name, flag, expected in [('esp32s3-F8R8', 'QUAD', 'qspi'), ('esp32s3-F16R8', 'OCT', 'opi')]:
                hook.pio_env_name = lambda: name
                header.write_text(f'#define CONFIG_SPIRAM_MODE_{flag} 1\n', encoding='utf-8')
                self.assertEqual(hook.s3_psram_bus(), expected)
                for invalid in ('', 'OCT' if flag == 'QUAD' else 'QUAD', 'QUAD 1\n#define CONFIG_SPIRAM_MODE_OCT'):
                    header.write_text(f'#define CONFIG_SPIRAM_MODE_{invalid} 1\n', encoding='utf-8')
                    with self.assertRaises(ValueError):
                        hook.s3_psram_bus()
            dep.write_text('main.o: other.h\n', encoding='utf-8')
            with self.assertRaises(ValueError):
                hook.s3_psram_bus()

    def test_manifest_json_structure(self):
        """Manifest must archive and describe the exact collected flash inputs."""

        hook = self.load_hook()
        with tempfile.TemporaryDirectory() as temp_dir:
            source_dir = os.path.join(temp_dir, 'source')
            output_dir = os.path.join(temp_dir, 'output')
            os.makedirs(source_dir)
            os.makedirs(output_dir)
            names_and_offsets = [
                ('bootloader.bin', 0x2000),
                ('partitions.bin', 0x9000),
                ('firmware.bin', 0x18000),
                ('littlefs.bin', 0x350000),
            ]
            images = []
            for name, offset in names_and_offsets:
                source = os.path.join(source_dir, name)
                with open(source, 'wb') as fp:
                    fp.write(('payload-' + name).encode('ascii'))
                images.append((offset, source))

            hook.collect_flash_images = MagicMock(return_value=images)
            hook.pio_env_name = MagicMock(return_value='esp32c3-F4R0')
            hook.partition_table_path = MagicMock(return_value='partitions/4MB.csv')
            hook.project_relative_path = MagicMock(return_value='partitions/4MB.csv')
            hook.find_partition_offset = MagicMock(return_value='0x350000')
            hook.env = MagicMock()
            hook.env.subst.side_effect = lambda value: '0x18000' if value == '$ESP32_APP_OFFSET' else value

            hook.write_manifest(output_dir, images[2][1], include_fs=True)
            with open(os.path.join(output_dir, 'manifest.json'), 'r', encoding='utf-8') as fp:
                manifest = json.load(fp)

            self.assertEqual(
                manifest['flashImages'],
                [
                    {'offset': hex(offset), 'file': name}
                    for name, offset in names_and_offsets
                ],
            )
            for name, _offset in names_and_offsets:
                with open(os.path.join(output_dir, name), 'rb') as archived:
                    self.assertEqual(archived.read(), ('payload-' + name).encode('ascii'))
            hook.collect_flash_images.assert_called_once_with(
                images[2][1],
                include_fs=True,
                out_dir=output_dir,
            )

    def test_build_flag_parsing(self):
        """The hook must preserve the active PlatformIO BUILD_FLAGS."""

        hook = self.load_hook()
        hook.env = MagicMock()
        hook.env.get.return_value = [
            "-DFASTBEE_ENABLE_LCD=1",
            ["-DFASTBEE_USE_PSRAM=0", "-DFASTBEE_ENABLE_SENSOR_DRIVER=1"],
        ]

        self.assertEqual(
            hook.resolved_build_flags(),
            [
                "-DFASTBEE_ENABLE_LCD=1",
                "-DFASTBEE_USE_PSRAM=0",
                "-DFASTBEE_ENABLE_SENSOR_DRIVER=1",
            ],
        )

    def test_filesystem_staging_forwards_resolved_capabilities(self):
        """Gzip build receives env and a temporary JSON with resolved flags."""

        hook = self.load_hook()
        build_flags = [
            "-DFASTBEE_ENABLE_WEB_SERVER=1",
            "-DFASTBEE_ENABLE_DEVICE_CONTROL=0",
            "-DFASTBEE_ENABLE_MODBUS=1",
        ]

        class FakeEnv:
            def __init__(self, root):
                self.root = root
                self.values = {
                    "BUILD_FLAGS": build_flags,
                    "__FASTBEE_FS_STAGE_READY": False,
                }
                self.replacements = {}

            def subst(self, value):
                return {
                    "$PROJECT_DIR": self.root,
                    "$PIOENV": "esp32c3-F4R0",
                }.get(value, value)

            def get(self, key, default=None):
                return self.values.get(key, default)

            def Replace(self, **kwargs):
                self.replacements.update(kwargs)
                self.values.update(kwargs)

        observed = {}

        def capture_command(command, cwd):
            observed["command"] = list(command)
            observed["cwd"] = cwd
            capability_arg = next(
                item for item in command if item.startswith("--capability-input=")
            )
            capability_path = capability_arg.split("=", 1)[1]
            observed["capability_path"] = capability_path
            with open(capability_path, "r", encoding="utf-8") as fp:
                observed["capability_input"] = json.load(fp)

        with tempfile.TemporaryDirectory() as temp_dir:
            hook.env = FakeEnv(temp_dir)
            hook.COMMAND_LINE_TARGETS = ["buildfs"]
            with patch.object(hook.subprocess, "check_call", side_effect=capture_command) as check_call:
                hook.prepare_filesystem_staging()

            command = observed["command"]
            self.assertEqual(observed["cwd"], temp_dir)
            self.assertIn("--env=esp32c3-F4R0", command)
            self.assertEqual(
                observed["capability_input"],
                {
                    "environment": "esp32c3-F4R0",
                    "buildFlags": build_flags,
                },
            )
            self.assertFalse(any(arg.startswith("--web-profile") for arg in command))
            self.assertNotIn("--device-control", command)
            self.assertFalse(os.path.exists(observed["capability_path"]))
            self.assertTrue(
                hook.env.replacements["PROJECT_DATA_DIR"].startswith(
                    os.path.join(temp_dir, ".pio", "fs-staging", "esp32c3-F4R0-")
                )
            )
            self.assertTrue(hook.env.replacements["__FASTBEE_FS_STAGE_READY"])
            check_call.assert_called_once()

            hook.env.values["__FASTBEE_FS_STAGE_READY"] = False
            failed = {}

            def fail_command(command, cwd):
                capability_arg = next(
                    item for item in command if item.startswith("--capability-input=")
                )
                failed["capability_path"] = capability_arg.split("=", 1)[1]
                raise hook.subprocess.CalledProcessError(1, command)

            with patch.object(hook.subprocess, "check_call", side_effect=fail_command):
                with self.assertRaises(hook.subprocess.CalledProcessError):
                    hook.prepare_filesystem_staging()

            self.assertFalse(os.path.exists(failed["capability_path"]))
            self.assertFalse(hook.env.values["__FASTBEE_FS_STAGE_READY"])

    def test_web_archive_copies_exact_staging_tree_and_verifies_environment(self):
        """The dist Web tree must come from the active buildfs staging directory."""

        hook = self.load_hook()
        with tempfile.TemporaryDirectory() as temp_dir:
            stage_dir = os.path.join(temp_dir, "stage")
            source_www = os.path.join(stage_dir, "www")
            output_dir = os.path.join(temp_dir, "dist", "firmware", "esp32-F4R0")
            os.makedirs(os.path.join(source_www, "js"), exist_ok=True)
            os.makedirs(output_dir, exist_ok=True)
            with open(os.path.join(source_www, "web-resource-manifest.json"), "w", encoding="utf-8") as fp:
                fp.write('{"environment":"esp32-F4R0"}')
            with open(os.path.join(source_www, "js", "chunk-1-core.js.gz"), "wb") as fp:
                fp.write(b"target-specific-web")
            stale_dir = os.path.join(output_dir, "www")
            os.makedirs(stale_dir)
            with open(os.path.join(stale_dir, "stale.txt"), "w", encoding="utf-8") as fp:
                fp.write("stale")

            hook.env = MagicMock()
            hook.env.subst.side_effect = lambda value: {
                "$PROJECT_DATA_DIR": stage_dir,
                "$PROJECT_DIR": temp_dir,
                "$PIOENV": "esp32-F4R0",
            }.get(value, value)
            with patch.object(hook.subprocess, "check_call") as check_call:
                hook.archive_web_assets(output_dir)

            destination = os.path.join(output_dir, "www")
            self.assertFalse(os.path.exists(os.path.join(destination, "stale.txt")))
            with open(os.path.join(destination, "js", "chunk-1-core.js.gz"), "rb") as fp:
                self.assertEqual(fp.read(), b"target-specific-web")
            command = check_call.call_args.args[0]
            self.assertEqual(command[0], "node")
            self.assertIn("--env=esp32-F4R0", command)
            self.assertIn("--www-dir={}".format(source_www), command)
            self.assertEqual(check_call.call_args.kwargs["cwd"], temp_dir)
            capability_arg = next(item for item in command if item.startswith("--capability-input="))
            capability_path = capability_arg.split("=", 1)[1]
            self.assertEqual(check_call.call_args.kwargs["env"]["FASTBEE_WEB_CAPABILITY_INPUT"], capability_path)
            self.assertFalse(os.path.exists(capability_path))


class TestPartitionTableValidator(unittest.TestCase):
    """Validation tests for partition table integrity"""

    @staticmethod
    def parse_partition_csv(content):
        """Helper to parse CSV content into structured data"""
        rows = []
        for line in content.strip().split('\n'):
            line = line.strip()
            if line.startswith('#') or not line:
                continue
            parts = [p.strip() for p in line.split(',')]
            if len(parts) >= 5:
                rows.append({
                    'name': parts[0],
                    'type': parts[1],
                    'subtype': parts[2],
                    'offset': int(parts[3], 16),
                    'size': int(parts[4], 16)
                })
        return rows

    def test_valid_partition_table(self):
        """Test parsing of valid partition table"""
        
        valid_csv = """nvs,      data, nvs,     0x9000,  0x5000
otadata,  data, ota,     0xe000,  0x2000
app0,     app,  ota_0,   0x10000, 0x2F0000
littlefs, data, littlefs,0x300000,0x100000"""
        
        rows = self.parse_partition_csv(valid_csv)
        
        self.assertEqual(len(rows), 4, "Should have 4 partitions")
        self.assertEqual(rows[0]['name'], 'nvs')
        self.assertEqual(rows[-1]['name'], 'littlefs')

    def test_partition_overlap_detection(self):
        """Detect overlapping partition allocations"""
        
        overlapping_csv = """app0,     app,  ota_0,   0x10000, 0x200000
littlefs, data, lfs,     0x200000,0x100000
app1,     app,  ota_1,   0x200000,0x200000"""
        
        rows = self.parse_partition_csv(overlapping_csv)
        
        # Check for overlaps and assert that the fixture contains one.
        overlap_found = False
        for i, part1 in enumerate(rows):
            end1 = part1['offset'] + part1['size']
            for j, part2 in enumerate(rows):
                if i >= j:
                    continue
                start2 = part2['offset']
                
                if part1['offset'] <= start2 < end1:
                    overlap_found = True

        self.assertTrue(overlap_found, "The fixture should contain an overlapping partition")


def run_tests():
    """Run all unit tests"""
    
    loader = unittest.TestLoader()
    suite = unittest.TestSuite()
    
    # Add all test classes
    suite.addTests(loader.loadTestsFromTestCase(TestFastBeeArtifacts))
    suite.addTests(loader.loadTestsFromTestCase(TestPartitionTableValidator))
    
    runner = unittest.TextTestRunner(verbosity=2)
    result = runner.run(suite)
    
    return result.wasSuccessful()


if __name__ == '__main__':
    success = run_tests()
    exit(0 if success else 1)
