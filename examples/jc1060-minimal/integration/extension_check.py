"""JC screen-only probe. Read-only policy checks and synthetic boundary vectors, no device imports."""
import argparse
import configparser
import hashlib
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
MEDIA = ('AUDIO', 'VOICE_CHAT', 'CAMERA', 'CAMERA_PERSON')
EXPECTED = {'ENABLE_'+name: 0 for name in MEDIA}
EXPECTED.update(BOARD_JC1060P470C=1, JC_P4_DISPLAY=1, ENABLE_SCREEN_PANEL=1, ENABLE_SCREEN_UI=1, USE_PSRAM=1)
SDK_PINS = {'CMD':19, 'CLK':18, 'D0':14, 'D1':15, 'D2':16, 'D3':17}
SENSOR = '80d07d12ac94b5bd02c0feb81a9d6500f8c2bcae1f2cbb6ad882e20c39a84d35'
VIDEO = '9f2b39db33a95caf34fbb4c6aa7b23df9694638293644c06bbe9040eaa711b3e'


def require(ok, label):
    if not ok:
        raise ValueError(label)


def local(path):
    require(path.is_absolute() and ROOT in path.parents and '..' not in path.parts and
            path.resolve() == path, 'unexpected workspace path')
    return path


def text(path):
    return local(path).read_text(encoding='utf-8-sig')


def read(path):
    return json.loads(text(path))


def sha(path):
    with local(path).open('rb') as fp:
        return hashlib.file_digest(fp, 'sha256').hexdigest()


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True).encode()).hexdigest()


def ordered(body, *markers):
    pos = 0
    for marker in markers:
        pos = body.find(marker, pos)
        require(pos != -1, 'missing or reordered '+marker)
        pos += len(marker)


def flags_ok(flags):
    # Require a single unambiguous definition. Reject later -D and -U overrides.
    for key, value in EXPECTED.items():
        name = 'FASTBEE_' + key
        selected = [f for f in flags if f.startswith(('-D','-U')) and f[2:].split('=')[0]==name]
        if selected != ['-D'+name+'='+str(value)]:
            return False
    return not any(f.startswith(('-DFASTBEE_BOARD_HIWONDER_', '-DFASTBEE_BOARD_OSPTEK_',
                                 '-DFASTBEE_PROBE_WAVESHARE_', '-DFASTBEE_CAMERA_PROFILE_VERIFIED=')) for f in flags)


def wiring(board):
    actual = {k:int(v,0) for k,v in re.findall(r'\b(\w+)\s*=\s*(0x[0-9a-fA-F]+|\d+)\b', board)}
    expected = dict(sda=7,scl=8,codec=0x18,mclk=13,bclk=12,ws=10,dout=9,din=48,pa=11,
                    c6Reset=54,clk=18,cmd=19,lcdReset=5,backlight=23,width=1024,height=600)
    require(all(actual.get(k)==v for k,v in expected.items()) and 'data[] = {14, 15, 16, 17}' in board,
            'board pin assignment')
    pins = {k:actual[k] for k in expected if k not in ('width','height','codec')}
    pins.update({k:v for k,v in SDK_PINS.items() if k.startswith('D')})
    require(len(set(pins.values())) == len(pins) and not set(pins.values()) & {21,22,24,25,34,35,36,37,38},
            'pin collision or reserved line')
    return pins


def source_check(root, path):
    stamp, manifest = read(path/'snapshot.json'), read(path/'source.json')
    require(stamp['source']==digest(manifest) and stamp['patch']==sha(HERE/'jc-panel.patch'), 'snapshot identity')
    actual = {f.relative_to(root).as_posix():sha(f) for name in ('include','src')
              for f in local(root/name).rglob('*') if f.is_file()}
    require(actual==manifest, 'frozen source inventory')
    board = text(root/'include/camera/boards/Jc1060P470C.h')
    ordered(board, '|| FASTBEE_ENABLE_CAMERA', '#error "JC1060', 'std::array<BoardPinProfile, 55>',
            'PIN_CAP_NONE, PinPolicy::HARD_FORBIDDEN', 'JC1060P470C_I_W_Y (UNVERIFIED)')
    pins = wiring(board)
    for name in ('PeripheralManagerValidation','PeripheralResourcePlanner'):
        ordered(text(root/('src/core/'+name+'.cpp')), '#if FASTBEE_BOARD_JC1060P470C',
                'config.pinCount || (config.type == PeripheralType::SCREEN_DISPLAY && config.enabled)',
                'JC_BOARD_UNVERIFIED', 'return false;')
    ordered(text(root/'src/core/PeripheralManager.cpp'), 'bool jcHardwareBlocked',
            'config.pinCount != 0 || config.type == PeripheralType::SCREEN_DISPLAY',
            'if (jcHardwareBlocked(*config))', 'JC_BOARD_UNVERIFIED', 'return false;')
    ordered(text(root/'include/core/PeripheralConfig.h'), 'bool matchesJcBoard()', 'rst == 5 && backlight == 23',
            'touchSda == (touch ? 7 : -1)', 'touchScl == (touch ? 8 : -1)',
            'touchInt == -1 && touchRst == -1 && i2cFrequency == 100000')
    headers = text(root/'include/core/FeatureFlags.h')
    for name in MEDIA:
        require('#define FASTBEE_ENABLE_'+name+' 0' in headers, 'default '+name)
    ordered(headers,'#if FASTBEE_BOARD_JC1060P470C && CHIP_IS_ESP32P4','#if FASTBEE_ENABLE_VOICE_CHAT',
            '#error "JC1060 offline audio')
    ini = configparser.ConfigParser(interpolation=None, inline_comment_prefixes=(';',))
    ini.read_string(text(ROOT/'platformio.ini'))
    common = [s for group in ('esp32_base','unified_flags','esp32_runtime_flags') for s in ini[group]['build_flags'].split()]
    for name in MEDIA:
        prefix = 'FASTBEE_ENABLE_'+name
        require([v for v in common if v[2:].split('=')[0]==prefix]==['-D'+prefix+'=0'], 'ini '+name)
    rules = text(root/'src/core/RuntimeFeatureManager.cpp')
    require(rules.count('AudioService::instance().setSuspended(true);')>=2, 'boot and resume suspension')
    ordered(rules,'FASTBEE_ENABLE_AUDIO != 0, false','FASTBEE_ENABLE_VOICE_CHAT != 0, false',
            'if (strcmp(current->meta.key, "audio") == 0) return "dependency_blocked";','JC_BOARD_UNVERIFIED')
    a = text(root/'src/core/AudioService.cpp')
    ordered(a,'kPermitMs = 60000','kCaptureMs = 5000','kHoldMs = 1200','kWorkerStack = 5120',
            'kMinFreeBytes = 48U * 1024U','kMinBlockBytes = 16U * 1024U',
            'void AudioService::configure(bool enabled)', '#if FASTBEE_BOARD_JC1060P470C && defined(ESP_PLATFORM)',
            'enabled = false;', 'enabled_.exchange(enabled)','grantLocalMic()', '!enabled() || cleanup_.load()',
            'revokeLocalMic()', 'permitted_ = false;', 'now - heldAt_ >= kHoldMs',
            'beginLocalCapture()', '!permitLocked(now)', 'id != captureId_', 'void AudioService::poll()',
            'if (cleanup_.load())','kCleanupRetryMs','AUDIO_NO_MEMORY', 'AUDIO_TASK_ALLOC',
            '16000 * kCaptureMs / 1000','kBytes + 65536','heap_caps_get_largest_free_block(caps) < kBytes',
            'data[i] = 0;', 'heap_caps_free(samples);', 'while (!error && permitted() && count < kSamples)',
            'if (!codec.stop()) return "AUDIO_RX_STOP";', 'service.cleanup_.store(!released)')
    c = text(root/'src/peripherals/AudioEs8311.cpp')
    ordered(c,'AUDIO_CLEANUP_PENDING','AUDIO_PA_BUSY','gpio_set_level(kPa, 0)','GPIO_PULLDOWN_ONLY',
            'GPIO_MODE_OUTPUT','Board::sda, Board::scl, 100000','bus.claimAddress(this, kAddress, error)',
            'high != 0x83 || low != 0x11','channel.dma_desc_num = 3','channel.dma_frame_num = 80',
            'I2S_STD_CLK_DEFAULT_CONFIG(16000)', 'capture && !allowed(source)', 'i2s_channel_enable(channel_)',
            'if (!expander_ || capture_ || !active_', 'written == bytes', 'received == bytes',
            'bool AudioEs8311::stop()', 'i2s_channel_disable(channel_)', 'gpio_set_level(kPa, 0)',
            'GPIO_PULLDOWN_ONLY', 'GPIO_MODE_INPUT','i2s_del_channel(channel_)','release(this, 20)',
            'return !expander_ && !channel_ && !codecBus_;')
    ordered(text(root/'src/screen/Gt911TouchBackend.cpp'), 'GT911_ADDRESS_PRIMARY = 0x5D',
            'GT911_ADDRESS_SECONDARY = 0x14','bus.claimAddress(this, GT911_ADDRESS_PRIMARY',
            'bus.claimAddress(&_alternateOwner, GT911_ADDRESS_SECONDARY','resetController(false)')
    ordered(text(root/'src/screen/JcDisplayBackend.cpp'), 'SCREEN_JC_DMA_PSRAM_LOW','dsiOwner.compare_exchange_strong',
            'if (!stop(cleanup))','!releaseLight()', 'esp_lcd_panel_del','esp_lcd_panel_io_del','esp_lcd_del_dsi_bus',
            'esp_ldo_release_channel','dsiOwner.store(0)','phy.chan_id = 3','phy.voltage_mv = 2500','dpi.num_fbs = 1')
    ordered(text(root/'src/screen/ScreenRuntime.cpp'), 'TASK_STACK_BYTES = 8192','SCREEN_INTERNAL_RESERVE_PSRAM = 20U',
            'size_t(1024) * 600 * sizeof(uint16_t)','MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT',
            'framebufferBytes + 4096U','internalFree >= SCREEN_INTERNAL_RESERVE_PSRAM + TASK_STACK_BYTES',
            'internalLargest >= TASK_STACK_BYTES','psramFree >= framebufferBytes + snapshotBytes + stripeBytes + SCREEN_PSRAM_RESERVE',
            'psramLargest >= largestPayload','SCREEN_PANEL_PSRAM_REQUIRED')
    require('SCREEN_PSRAM_RESERVE = 8U * 1024U' in text(root/'src/screen/StripeRenderer.h'),'stripe reserve')
    ordered(text(root/'include/camera/p4/CsiSource.h'), 'Wiring::xclk == -1 && Wiring::externalClockHz > 0',
            'if (pending_) return false;', 'init_sccb = true', 'esp_video_init_with_flags', 'esp_video_deinit_with_flags')
    ordered(text(root/'src/core/I2CBusManager.cpp'), 'I2CBusManager::recover(', 'Wire.end()', 'Wire.begin(')
    ordered(text(root/'include/camera/p4/VideoCapture.h'), 'Buffers = 3','width > 640 || height > 480',
            'borrowed_ = true;', 'buf.bytesused == expected_', 'borrowed_ = false;', 'VIDIOC_QBUF',
            'if (borrowed_ || closeFailed_) return false;', 'VIDIOC_STREAMOFF','closeFailed_ = close(fd_) != 0',
            'timeout.tv_usec > 200000','request.count != Buffers','buf.length != expected_')
    return stamp, pins


def inspect_sdk(work, linked):
    base = work/'managed_components'
    components = {'esp_cam_sensor':SENSOR, 'esp_video':VIDEO}
    lock = text(ROOT/'scripts/idf/p4-application.lock')
    for name, value in components.items():
        require(value in lock and text(base/('espressif__'+name)/'.component_hash').strip()==value, name+' lock')
    sensors = sorted(p.name for p in (base/'espressif__esp_cam_sensor/sensors').iterdir() if p.is_dir())
    require(sensors and not any('ov02c10' in k.lower() for k in sensors), 'sensor inventory changed, review driver')
    require('i2c_master_bus_handle_t i2c_handle' in text(base/'espressif__esp_video/include/esp_video_init.h'),
            'borrowed I2C handle API changed')
    cfg = set(text(work/'sdkconfig').splitlines())
    for dev in ('MIPI_CSI','DVP','SPI','USB_UVC','HW_H264'):
        flag = 'CONFIG_ESP_VIDEO_ENABLE_'+dev+'_VIDEO_DEVICE'
        require('# '+flag+' is not set' in cfg and flag+'=y' not in cfg, flag)
    require({'CONFIG_IDF_TARGET="esp32p4"', 'CONFIG_ESP_HOSTED_IDF_SLAVE_TARGET="esp32c6"',
             'CONFIG_ESP_HOSTED_GPIO_SLAVE_RESET_SLAVE=54','CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH=4',
             *('CONFIG_ESP_HOSTED_SDIO_PIN_'+k+'='+str(v) for k,v in SDK_PINS.items())} <= cfg, 'SoC / SDIO')
    flags = text(work/'main/CMakeLists.txt').split()
    require(flags_ok(flags), 'SDK application compile flags')
    result = dict(sdkconfig=sha(work/'sdkconfig'),sensorDirectories=len(sensors),ov02c10Driver=False,
                  ispBuiltInConfig='CONFIG_ESP_VIDEO_ENABLE_ISP_VIDEO_DEVICE=y' in cfg,
                  hostedConditionalReset='CONFIG_ESP_HOSTED_SLAVE_RESET_ONLY_IF_NECESSARY=y' in cfg)
    if linked:
        from elftools.elf.elffile import ELFFile
        receipt = read(linked/'receipt.json')
        elf = local(work/'build/fastbee_p4_objects.elf')
        require(sha(elf)==receipt['elfSha256'] and result['sdkconfig']==sha(linked/'sdkconfig'), 'linked SDK identity')
        with elf.open('rb') as stream:
            sym = ELFFile(stream).get_section_by_name('.symtab')
            names = [s.name for s in sym.iter_symbols() if isinstance(s['st_shndx'],int)]
        for marker in ('esp_video_init','esp_h264_enc_hw_new','AudioEs8311','hostedBeginUpdate',
                       'hostedWriteUpdate','hostedActivateUpdate'):
            require(not any(marker in item for item in names), 'unexpected ELF symbol '+marker)
        for marker in ('createJcDisplayBackend','Gt911TouchBackend','esp_lcd_new_dsi_bus','reportRenderedRevision'):
            require(any(marker in item for item in names), 'missing ELF symbol '+marker)
        result['elfSha256'] = receipt['elfSha256']
    return result


def link_check(path, stamp):
    rec, manifest = read(path/'receipt.json'), read(path/'inputs.json')
    require(rec['snapshot']==stamp and rec['inputs']==digest(manifest) and
            rec['profile']=='jc1060p470c-i-w-y-v3' and rec['environment']=='esp32p4-F16R32' and
            rec['revision']==302 and rec['hardware']=='NOT_RUN' and rec['partitionLayout']=='SDK_LINK_ONLY' and
            rec['display'] is rec['temporaryElfOnly'] is True and
            all(rec[k] is False for k in ('audio','camera','written','release','factoryStorageAllowed','c6Modified'))
            and flags_ok(rec['buildFlags']), 'unexpected link receipt')
    require(all(manifest.get(k)==v for k,v in read(path.parent/'source.json').items()), 'linked source mismatch')
    return sha(path/'receipt.json')


def vectors():
    """Planning arithmetic only. These vectors never call hardware or replace production checks."""
    flags = [f'-DFASTBEE_{k}={v}' for k,v in EXPECTED.items()]
    require(flags_ok(flags), 'screen-only fixture')
    for key in MEDIA:
        flag = '-DFASTBEE_ENABLE_'+key
        absent = [v for v in flags if v!=flag+'=0']
        for bad in (absent, absent+[flag+'=1'], flags+[flag+'=1'], flags+['-U'+flag[2:]]):
            require(not flags_ok(bad), 'unsafe flag fixture '+key)
    frame = 1024*600*2
    clip = 16000*2*5
    cases = 0
    # Snapshot size is a synthetic fixture, never a measured C++ structure size.
    for width, lines, snapshot in [(1024,16,4096),(600,64,65536),(1024,1,256)]:
        stripe = width*lines*2
        display = dict(internal=20480+8192, largestInternal=8192, largestDmaPsram=frame,
                       psram=frame+stripe+snapshot+8192, largestPsram=max(frame+4096,snapshot,stripe))
        audio = dict(internal=48*1024, largestInternal=16*1024, psram=clip+65536, largestPsram=clip)
        for minimum in (display,audio):
            def accepts(sample):
                return all(type(sample.get(k)) is int and sample[k]>=n for k,n in minimum.items())
            require(accepts(minimum), 'boundary')
            cases += 1
            for k,n in minimum.items():
                short = {x:v+2**20 for x,v in minimum.items()}
                short[k] = n-1
                require(not accepts(short), 'cannot borrow '+k)
                del short[k]
                require(not accepts(short), 'unknown '+k)
                cases += 2
    # Audit event order for future release traces. Failed operations do not retire leases.
    release = dict(screen=('light','panel','dbi','dsi','reset','ldo3','owner'),
                   capture=('mic','paMute','codec','channel','bus'),
                   preview=('returnFrame','streamOff','close','videoDeinit','sccb','phy'))
    sequences = 0
    for owner, order in release.items():
        def clean(trace):
            next_step = 0
            for item,ok in trace:
                if next_step==len(order) or order[next_step]!=item:
                    return False
                if ok is True:
                    next_step+=1
            return next_step==len(order)
        full = [(step,True) for step in order]
        require(clean(full), owner+' nominal teardown')
        sequences += 1
        for pos,item in enumerate(order):
            partial = full[:pos]+[(item,False)]
            require(not clean(partial) and not clean(partial+full[pos+1:]), owner+' outstanding resource')
            sequences += 2
            # A failed close may refer to a recycled descriptor. Never model a repeated close.
            if item!='close':
                require(clean(partial+full[pos:]),owner+' resumable cleanup')
                sequences += 1
    return dict(flagCases=17,memoryCases=cases,orderingCases=sequences,frameBytes=frame,
                stripe16Bytes=1024*16*2,clipBytes=clip,example640x480ThreeRgb565=640*480*2*3,
                example640x480ThreePacked420=640*480*3//2*3)


def main():
    parser = argparse.ArgumentParser(allow_abbrev=False)
    parser.add_argument('run')
    parser.add_argument('--sdk-work',type=Path)
    parser.add_argument('--link-dir',type=Path)
    arg = parser.parse_args()
    require(re.fullmatch(r'jc1060-\d{8}-\d{4}',arg.run), 'JC run name')
    src = local(ROOT/'tmp'/('fastbee-jc-'+arg.run[7:]))
    dest = local(ROOT/'artifacts'/arg.run)
    stamp, pins = source_check(src,dest)
    report = dict(run=arg.run,source=stamp['source'],checker=sha(Path(__file__).resolve()),pins=pins,
                  link='NOT_CHECKED',sdk='NOT_CHECKED',device='NOT_RUN',audio='BLOCKED',camera='BLOCKED',
                  remoteVoice='BLOCKED',deployment='BLOCKED',written=False)
    linked = None
    if arg.link_dir:
        linked = local(ROOT/arg.link_dir)
        require(linked.parent==dest and re.fullmatch(r'link-\d{8}T\d{12}Z',linked.name), 'link evidence path')
        report['link']=link_check(linked,stamp)
    if arg.sdk_work:
        work = local(ROOT/arg.sdk_work)
        require(work.parent==ROOT/'tmp' and work.name.startswith('fastbee-jc-'), 'JC SDK path')
        report['sdk']=inspect_sdk(work,linked)
    report['synthetic']=vectors()
    report['offline']='PASS'
    print(json.dumps(report, sort_keys=True))


if __name__=='__main__':
    try:
        main()
    except Exception as exc:
        # No raw logs, paths, credentials or device data on failure.
        print(json.dumps(dict(offline='FAIL',device='NOT_RUN',deployment='BLOCKED',
                              reason=str(exc) if type(exc) is ValueError else type(exc).__name__)))
        sys.exit(1)
