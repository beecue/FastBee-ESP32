"""Offline compiler inputs. SIP code comes from the local FastBee checkout.

The doubles below replace persistence, Spring configuration and media services.
No FastBee target jars, resource files, Maven settings or production profiles
are loaded. javac gets the explicitly listed sources and cached public jars.
"""

from hashlib import sha256
import os
from pathlib import Path
import re
import subprocess

from test_edge import Failure, require


JAVA_SOURCES = """
domain/SipConfig domain/SipDevice domain/SipDeviceChannel domain/MediaServer
enums/AlarmMethod enums/AlarmType enums/ChannelStatus enums/ChannelType enums/DeviceChannelStatus
enums/Direct enums/PTZType enums/SessionType
model/GB28181DeviceChannel model/VideoSessionInfo model/InviteInfo model/SipDate
server/IGBListener server/ISipCmd server/MessageInvoker server/RequestBuilder server/ReqMsgHeaderBuilder
server/SipMessage server/VideoSessionManager server/impl/GBListenerImpl server/impl/RequestBuilderImpl
server/impl/MessageInvokerImpl server/impl/SipCmdImpl
server/msg/Alarm server/msg/CatalogInfo server/msg/ConfigDownload server/msg/DeviceControl
server/msg/GB28181Device server/msg/KeepaliveMessage
handler/IReqHandler handler/IResHandler handler/req/ReqAbstractHandler handler/req/RegisterReqHandler
handler/req/message/IMessageHandler handler/req/message/MessageHandlerAbstract
handler/req/message/MessageRequestProcessor handler/req/message/notify/NotifyMessageHandler
handler/req/message/notify/cmdType/KeepaliveHandler handler/req/message/response/ResponseMessageHandler
handler/req/message/response/cmdType/CatalogHandler handler/req/message/response/cmdType/DeviceInfoHandler
handler/res/InviteResHandler handler/res/ByeResHandler util/DigestAuthUtil util/XmlUtil util/SipUtil
""".split()

JARS = """
javax.sip:jain-sip-ri:1.3.0-91
org.apache.log4j:com.springsource.org.apache.log4j:1.2.16
org.projectlombok:lombok:1.18.36
org.dom4j:dom4j:2.1.3
org.slf4j:slf4j-api:2.0.17
org.apache.commons:commons-lang3:3.17.0
org.springframework:spring-core:6.2.16
org.springframework:spring-jcl:6.2.16
org.springframework:spring-beans:6.2.16
org.springframework:spring-context:6.2.16
org.springframework:spring-tx:6.2.16
jakarta.annotation:jakarta.annotation-api:2.1.1
io.swagger.core.v3:swagger-annotations-jakarta:2.2.36
com.fasterxml.jackson.core:jackson-annotations:2.19.4
com.fasterxml.jackson.core:jackson-core:2.19.4
com.fasterxml.jackson.core:jackson-databind:2.19.4
com.fasterxml.jackson.dataformat:jackson-dataformat-xml:2.19.4
com.fasterxml.woodstox:woodstox-core:7.1.1
org.codehaus.woodstox:stax2-api:4.2.2
com.alibaba:fastjson:1.2.83
""".split()

DOUBLES = {
    'common.annotation.Excel': '''@interface Excel {
        String name(); double width() default 0; String dateFormat() default "";
        String readConverterExp() default "";
    }''',
    'common.core.domain.BaseEntity': 'class BaseEntity implements java.io.Serializable {}',
    'common.exception.ServiceException': 'class ServiceException extends RuntimeException {}',
    'common.utils.DateUtils': 'class DateUtils { public static Date getNowDate(){return new Date();} }',
    'common.core.redis.RedisKeyBuilder': '''class RedisKeyBuilder {
        public static String buildStreamCacheKey(String... parts){return String.join(":", parts);}
    }''',
    'common.core.redis.RedisCache': '''class RedisCache {
        private final Map<String,Object> data = new java.util.concurrent.ConcurrentHashMap<>();
        public void setCacheObject(String key, Object value){data.put(key,value);}
        public Object getCacheObject(String key){return data.get(key);}
        public void deleteObject(String key){data.remove(key);}
        public List<Object> scan(String pattern){
            List<Object> hits = new ArrayList<>();
            for(String key:data.keySet()) if(key.matches(pattern.replace("*","[^:]*"))) hits.add(key);
            return hits;
        }
    }''',
    'iot.domain.Device': '''class Device {
        public Long getDeviceId(){return 1L;} public Long getProductId(){return 2L;}
        public Long getTenantId(){return 3L;} public Long getUserId(){return 4L;}
        public String getSerialNumber(){return "99000000001320000001";}
    }''',
    'iot.service.IDeviceService': '''interface IDeviceService {
        Device selectDeviceBySerialNumber(String id);
        default int insertDeviceAuto(String id,Long user,Long product){throw new AssertionError();}
        boolean confirmSipRegistration(Device d,String host);
        void dispatchPendingSipOnline(Long id);
    }''',
    'sip.conf.SysSipConfig': 'class SysSipConfig { public String getPassword(){return UUID.randomUUID().toString();} }',
    'sip.util.ZlmApiUtils': 'class ZlmApiUtils {public void closeRTPServer(MediaServer server, String stream) {}}',
    'sip.service.ISipConfigService': 'interface ISipConfigService {SipConfig selectSipConfigBydeviceSipId(String id);}',
    'sip.service.ISipDeviceService': '''interface ISipDeviceService {
        boolean updateDevice(SipDevice device); boolean exists(String id);
        SipDevice selectSipDeviceBySipId(String id); int updateSipDeviceStatus(SipDevice device);
    }''',
    'sip.service.ISipDeviceChannelService': '''interface ISipDeviceChannelService {
        List<SipDeviceChannel> selectSipDeviceChannelByDeviceSipId(String id);
        void updateCatalog(String serial, Long product, List<SipDeviceChannel> items);
    }''',
    'sip.service.ISipCacheService': 'interface ISipCacheService {Long getCSEQ(String server);}',
    'sip.service.IMqttService': 'interface IMqttService {void publishInfo(SipDevice device);}',
    'sip.service.IMediaServerService': '''interface IMediaServerService {
        MediaServer selectMediaServerBydeviceSipId(String serial);
        MediaServer selectMediaServerByServerId(String id);
        VideoSessionInfo createRTPServer(SipConfig config, MediaServer media, SipDevice d, VideoSessionInfo session);
    }''',
}


def java_env():
    # Do not inherit JAVA_TOOL_OPTIONS, classpaths, proxies or production settings.
    return {k: os.environ[k] for k in ('SystemRoot', 'WINDIR', 'TEMP', 'TMP', 'LANG') if k in os.environ}


def binaries(args, job, result):
    jdk = args.jdk.resolve(strict=True) / 'bin'
    exe = '.exe' if os.name == 'nt' else ''
    java, javac = (jdk / (name + exe) for name in ('java', 'javac'))
    require(java.is_file() and javac.is_file(), 'jdk')
    base = args.platform_root.resolve(strict=True) / 'springboot/fastbee-server/sip-server/src/main/java/com/fastbee/sip'
    files = [base / (name + '.java') for name in JAVA_SOURCES + ['service/IInviteService']]
    require(all(f.is_file() and f.resolve() == f for f in files), 'platform_source')
    result['sipSourceCount'] = len(files)
    result['sipSourceSha'] = sha256(b''.join(f.read_bytes() for f in files)).hexdigest()
    jars = []
    for item in JARS:
        group, name, version = item.split(':')
        jar = args.m2.resolve() / group.replace('.', '/') / name / version / (name + '-' + version + '.jar')
        require(jar.is_file(), 'cached_jar_' + name)
        jars.append(jar)
    result['classpathSha'] = sha256(b''.join(sha256(f.read_bytes()).digest() for f in jars)).hexdigest()
    result['sipLibrary'] = JARS[0]
    classes = job / 'classes'
    classes.mkdir()
    imports = ('import java.util.*; import com.fastbee.iot.domain.Device; import com.fastbee.sip.domain.*; '
               'import com.fastbee.sip.model.*;\n')
    for name, body in DOUBLES.items():
        package, _, simple = name.rpartition('.')
        source = job / (simple + '.java')
        source.write_text('package com.fastbee.' + package + ';\n' + imports + 'public ' + body + '\n', encoding='utf8')
        files.append(source)
    files.append(Path(__file__).resolve().with_name('test_platform.java'))
    cp = os.pathsep.join(str(p) for p in jars)
    # javac is invoked directly. No build plugins, annotation scans or Maven downloads.
    args_file = job / 'java-sources.txt'
    args_file.write_text('\n'.join('"' + f.as_posix() + '"' for f in files), encoding='utf8')
    proc = subprocess.run([str(javac), '-J-Dfile.encoding=UTF-8', '--release', '21', '-encoding', 'UTF-8',
                           '-XDrawDiagnostics', '-d', str(classes), '-cp', cp, '-sourcepath', str(classes),
                           '-processorpath', str(jars[2]), '@' + str(args_file)],
                          cwd=job, env=java_env(), capture_output=True, timeout=65)
    if proc.returncode:
        # Report only compiler coordinates, never echoed source or command lines.
        result['compiler'] = re.findall(r'[\w$]+\.java:\d+:\d+: compiler\.err\.[\w.]+',
                                        proc.stderr.decode('utf8', errors='ignore'))[:12]
        raise Failure('javac')
    require(result['sipSourceSha'] == sha256(b''.join(f.read_bytes() for f in files[:result['sipSourceCount']])).hexdigest(),
            'platform_sources_changed')
    result['compiled'] = True
    hosts = job / 'java-hosts'
    hosts.write_text('127.0.0.1 localhost\n', encoding='ascii')
    return [str(java), '-Djava.net.preferIPv4Stack=true', '-Djdk.net.hosts.file=' + str(hosts),
            '-cp', str(classes) + os.pathsep + cp, 'test_platform']
