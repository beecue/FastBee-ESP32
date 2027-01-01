// Isolated test peer. No Spring startup, database, Redis, ZLM, files or deployed
// settings. All SIP serialization, parsing and dialog handling use FastBee/NIST.
import com.fastbee.common.core.redis.RedisCache;
import com.fastbee.iot.domain.Device;
import com.fastbee.iot.service.IDeviceService;
import com.fastbee.sip.conf.SysSipConfig;
import com.fastbee.sip.domain.*;
import com.fastbee.sip.enums.SessionType;
import com.fastbee.sip.handler.req.RegisterReqHandler;
import com.fastbee.sip.handler.req.message.MessageRequestProcessor;
import com.fastbee.sip.handler.req.message.notify.NotifyMessageHandler;
import com.fastbee.sip.handler.req.message.notify.cmdType.KeepaliveHandler;
import com.fastbee.sip.handler.req.message.response.ResponseMessageHandler;
import com.fastbee.sip.handler.req.message.response.cmdType.CatalogHandler;
import com.fastbee.sip.handler.req.message.response.cmdType.DeviceInfoHandler;
import com.fastbee.sip.handler.res.ByeResHandler;
import com.fastbee.sip.handler.res.InviteResHandler;
import com.fastbee.sip.model.InviteInfo;
import com.fastbee.sip.model.VideoSessionInfo;
import com.fastbee.sip.server.ReqMsgHeaderBuilder;
import com.fastbee.sip.server.VideoSessionManager;
import com.fastbee.sip.server.impl.*;
import com.fastbee.sip.service.*;
import com.fastbee.sip.util.ZlmApiUtils;
import gov.nist.core.net.NetworkLayer;
import gov.nist.javax.sip.SipStackImpl;
import org.springframework.beans.factory.InitializingBean;
import org.springframework.beans.factory.annotation.Autowired;
import javax.net.ssl.*;
import javax.sip.*;
import javax.sip.header.*;
import javax.sip.message.*;
import java.io.*;
import java.lang.reflect.Field;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.util.*;
import java.util.concurrent.atomic.AtomicLong;

public final class test_platform extends GBListenerImpl {
    static final String SERVER = "99000000002000000001", DEVICE = "99000000001320000001",
        CHANNEL = "99000000001320000002";
    static final PrintStream EVENTS = System.out;
    static InetAddress host;
    static int sipPort, peerPort, mediaPort;
    static volatile boolean bound;
    static volatile DialogTag answered;
    record DialogTag(String call, String tag) {
        static DialogTag read(Message message) {
            return new DialogTag(((CallIdHeader) message.getHeader(CallIdHeader.NAME)).getCallId(),
                ((ToHeader) message.getHeader(ToHeader.NAME)).getTag());
        }
    }
    static void event(String code) { EVENTS.println(code); EVENTS.flush(); }
    static void check(boolean ok) { if (!ok) throw new AssertionError(); }
    static void fault(Throwable error) {
        String type = error.getClass().getSimpleName();
        String where = "";
        for (StackTraceElement frame : error.getStackTrace()) {
            if (frame.getClassName().startsWith("com.fastbee.") || frame.getClassName().startsWith("test_platform")) {
                where = "_" + frame.getFileName().replace(".java", "") + "_" + frame.getLineNumber();
                break;
            }
        }
        event("FAIL_" + type + where);
    }

    // Kernel filtering and an explicit destination check keep NIST on this host.
    // NIST may retry unsupported SUBSCRIBE. It must never receive a fake success.
    public static final class LocalUdp implements NetworkLayer {
        public void setSipStack(SipStackImpl stack) {}
        public ServerSocket createServerSocket(int p, int n, InetAddress a) throws IOException { throw denied(); }
        public SSLServerSocket createSSLServerSocket(int p, int n, InetAddress a) throws IOException { throw denied(); }
        public Socket createSocket(InetAddress a, int p) throws IOException { throw denied(); }
        public Socket createSocket(InetAddress a, int p, InetAddress b) throws IOException { throw denied(); }
        public Socket createSocket(InetAddress a, int p, InetAddress b, int q) throws IOException { throw denied(); }
        public SSLSocket createSSLSocket(InetAddress a, int p) throws IOException { throw denied(); }
        public SSLSocket createSSLSocket(InetAddress a, int p, InetAddress b) throws IOException { throw denied(); }
        public DatagramSocket createDatagramSocket() throws SocketException { throw denied(); }
        static SocketException denied() { event("FAIL_network_scope"); return new SocketException(); }
        public DatagramSocket createDatagramSocket(int port, InetAddress address) throws SocketException {
            if (bound || !host.equals(address) || port != sipPort) throw denied();
            var socket = new DatagramSocket(new InetSocketAddress(host, port)) {
                @Override public void send(DatagramPacket p) throws IOException {
                    if (!host.equals(p.getAddress()) || peerPort != p.getPort()
                        || NetworkInterface.getByInetAddress(host) == null) throw denied();
                    super.send(p);
                    String wire = new String(p.getData(),p.getOffset(),p.getLength(),StandardCharsets.ISO_8859_1);
                    if (wire.startsWith("SIP/2.0 401 ")) event("CHALLENGE");
                    if (wire.startsWith("ACK ")) event("ACK");
                    if (wire.startsWith("BYE ")) {
                        boolean original = false;
                        try {
                            var expected = answered;
                            var actual = DialogTag.read(SipFactory.getInstance().createMessageFactory().createRequest(wire));
                            original = expected != null && expected.tag() != null && !expected.tag().isBlank()
                                && expected.equals(actual);
                        } catch (Exception ignored) { /* Observation must not affect delivery. */ }
                        event(original ? "BYE_TAG_MATCH" : "BYE_TAG_MISMATCH");
                        event("BYE");
                    }
                    if (wire.startsWith("INVITE ")) event("INVITE");
                    if (wire.startsWith("SUBSCRIBE ")) event("SUBSCRIBE");
                    if (wire.startsWith("MESSAGE ")) {
                        if (wire.contains("<CmdType>DeviceInfo</CmdType>")) event("QUERY_INFO");
                        if (wire.contains("<CmdType>Catalog</CmdType>")) event("QUERY_CATALOG");
                    }
                }
            };
            try { socket.connect(new InetSocketAddress(host,peerPort)); }
            catch (SocketException bad) { socket.close(); throw bad; }
            bound = true;
            return socket;
        }
    }

    final SipConfig config = new SipConfig();
    final VideoSessionManager sessions = new VideoSessionManager();
    final SipCmdImpl commands = new SipCmdImpl();
    final MediaServer media = new MediaServer();
    volatile SipDevice device;
    volatile InviteInfo invite;
    volatile VideoSessionInfo playing;
    volatile boolean channelReady;
    SipStack stack;

    // All fields that production normally autowires are supplied explicitly.
    void wire(SipFactory factory, SipProvider provider) throws Exception {
        var sequence = new AtomicLong();
        ISipConfigService system = id -> { check(DEVICE.equals(id)); return config; };
        ISipDeviceService devices = new ISipDeviceService() {
            public boolean exists(String id) { return DEVICE.equals(id) && device != null; }
            public SipDevice selectSipDeviceBySipId(String id) { check(exists(id)); return device; }
            public boolean updateDevice(SipDevice d) {
                check(DEVICE.equals(d.getDeviceSipId()) && host.getHostAddress().equals(d.getIp())
                    && d.getPort() == peerPort && "UDP".equals(d.getTransport()));
                d.setProductId(2L);
                device = d;
                return true;
            }
            public int updateSipDeviceStatus(SipDevice d) {
                check(device == d && d.getLastConnectTime() != null && d.getPort() == peerPort);
                event("HEARTBEAT");
                return 1;
            }
        };
        IDeviceService registration = new IDeviceService() {
            public Device selectDeviceBySerialNumber(String serial) { check(DEVICE.equals(serial)); return new Device(); }
            public boolean confirmSipRegistration(Device d, String ip) {
                check(device != null && host.getHostAddress().equals(ip));
                event("REGISTERED");
                return true;
            }
            public void dispatchPendingSipOnline(Long id) { check(id == 1L); }
        };
        ISipDeviceChannelService channels = new ISipDeviceChannelService() {
            public List<SipDeviceChannel> selectSipDeviceChannelByDeviceSipId(String id) {
                check(DEVICE.equals(id));
                var entry = new SipDeviceChannel();
                entry.setId(1L); entry.setDeviceSipId(DEVICE); entry.setChannelSipId(CHANNEL);
                entry.setDelFlag("0"); entry.setProductId(2L); entry.setTenantId(3L); entry.setUserId(4L);
                return List.of(entry);
            }
            public void updateCatalog(String serial, Long product, List<SipDeviceChannel> items) {
                check(DEVICE.equals(serial) && product == 2L && items.size() == 1);
                var item = items.get(0);
                check(CHANNEL.equals(item.getChannelSipId()) && item.getStatus() == 2
                    && item.getHasaudio() == 0 && !item.getChannelName().isBlank());
                channelReady = true;
                event("CATALOG");
            }
        };
        IMediaServerService mediaServer = new IMediaServerService() {
            public MediaServer selectMediaServerBydeviceSipId(String id) { check(DEVICE.equals(id)); return media; }
            public MediaServer selectMediaServerByServerId(String id) { check("local".equals(id)); return media; }
            public VideoSessionInfo createRTPServer(SipConfig c, MediaServer m, SipDevice d, VideoSessionInfo s) {
                check(s.getType() == SessionType.play && device == d && m == media && config == c);
                s.setSsrc(sessions.createPlaySsrc(c.getDomain()));
                s.setStream("gb_play_" + DEVICE + "_" + CHANNEL);
                s.setPort(mediaPort);
                return s;
            }
        };
        IInviteService calls = new IInviteService() {
            public void updateInviteInfo(VideoSessionInfo s, InviteInfo i) { check(invite == null); invite = i; }
            public List<InviteInfo> getInviteInfoAll(SessionType t, String d, String c, String stream) {
                check(invite != null && t == SessionType.play && DEVICE.equals(d) && CHANNEL.equals(c));
                return List.of(invite);
            }
            public void removeInviteInfo(SessionType t, String d, String c, String stream) { invite = null; }
            public InviteInfo getInviteInfo(SessionType t,String d,String c,String stream) { throw new AssertionError(); }
            public InviteInfo getInviteInfoBySSRC(String s) { throw new AssertionError(); }
        };
        IMqttService info = d -> { check(device == d && d.getDeviceName() != null && !d.getDeviceName().isBlank());
            event("INFO"); };
        Object[] beans = {this, factory, provider, system, devices, registration, channels, mediaServer, calls,
            info, (ISipCacheService) id -> sequence.incrementAndGet(), new SysSipConfig(), new RedisCache(),
            new ZlmApiUtils(), sessions, commands, new MessageInvokerImpl(), new ReqMsgHeaderBuilder(),
            new RegisterReqHandler(), new MessageRequestProcessor(), new NotifyMessageHandler(),
            new ResponseMessageHandler(), new DeviceInfoHandler(), new CatalogHandler(), new KeepaliveHandler(),
            new InviteResHandler(), new ByeResHandler()};
        for (Object bean : beans) {
            for (Class<?> kind = bean.getClass(); kind != null && kind.getName().startsWith("com.fastbee.");
                 kind = kind.getSuperclass()) {
                for (Field f : kind.getDeclaredFields()) {
                    if (!f.isAnnotationPresent(Autowired.class)) continue;
                    Object match = Arrays.stream(beans).filter(f.getType()::isInstance).findFirst().orElseThrow();
                    f.setAccessible(true);
                    f.set(bean, match);
                }
            }
        }
        for (Object bean : beans) {
            if (bean instanceof InitializingBean init && bean.getClass().getName().startsWith("com.fastbee."))
                init.afterPropertiesSet();
        }
    }

    @Override public void processRequest(RequestEvent e) {
        try {
            Request r = e.getRequest();
            if (Request.REGISTER.equals(r.getMethod()) && r.getExpires().getExpires() == 0) event("LOGOUT_REQUEST");
            super.processRequest(e);
        } catch (Throwable error) { fault(error); }
    }
    @Override public void processResponse(ResponseEvent e) {
        try {
            Response response = e.getResponse();
            int status = response.getStatusCode();
            String method = ((CSeqHeader) response.getHeader(CSeqHeader.NAME)).getMethod();
            if (Request.SUBSCRIBE.equals(method)) { check(status < 200 || status >= 300); return; }
            if (status >= 300) { event("FAIL_" + method + "_" + status); return; }
            if (status == 200) {
                if (Request.INVITE.equals(method)) {
                    answered = DialogTag.read(response);
                    String sdp = new String(response.getRawContent(),StandardCharsets.US_ASCII);
                    check(sdp.contains("PS/90000") && !sdp.contains("m=audio"));
                    event("INVITE_OK");
                } else if (Request.MESSAGE.equals(method)) event("MESSAGE_OK");
                else if (Request.BYE.equals(method)) event("BYE_OK");
            }
            super.processResponse(e);
        } catch (Throwable error) { fault(error); }
    }

    void start(String ip, String pass) throws Exception {
        check(ip.matches("[0-9.]{7,15}") && pass.matches("[0-9a-f]{48}"));
        host = InetAddress.getByName(ip);
        check(host instanceof Inet4Address && host.isSiteLocalAddress() && host.getHostAddress().equals(ip)
            && NetworkInterface.getByInetAddress(host).isUp() && Set.of(sipPort,peerPort,mediaPort).size() == 3
            && Math.min(Math.min(sipPort,peerPort),mediaPort) >= 1024);
        config.setDomain(SERVER.substring(0,10)); config.setServerSipid(SERVER); config.setProductId(2L);
        config.setIp(ip); config.setPort(sipPort); config.setPassword(pass);
        media.setIp(ip); media.setServerId("local");
        var factory = SipFactory.getInstance();
        factory.setPathName("gov.nist");
        var options = new Properties();
        options.setProperty("javax.sip.STACK_NAME", "LocalFastBeeTest");
        options.setProperty("javax.sip.IP_ADDRESS", ip);
        options.setProperty("gov.nist.javax.sip.LOG_MESSAGE_CONTENT", "false");
        options.setProperty("gov.nist.javax.sip.TRACE_LEVEL", "0");
        options.setProperty("gov.nist.javax.sip.NETWORK_LAYER", LocalUdp.class.getName());
        stack = factory.createSipStack(options);
        var provider = stack.createSipProvider(stack.createListeningPoint(ip, sipPort, "UDP"));
        check(bound);
        wire(factory,provider);
        provider.addSipListener(this);
        stack.start();
        event("READY");
    }

    void command(String command) {
        if ("PLAY0".equals(command) || "PLAY1".equals(command)) {
            check(channelReady && playing == null);
            config.setSeniorsdp(command.equals("PLAY1") ? 1 : 0);
            playing = commands.playStreamCmd(device, CHANNEL, false);
            check(playing != null && invite != null && playing.getSsrc().matches("0[0-9]{9}"));
            event("SSRC_" + playing.getSsrc());
        } else if ("STOP".equals(command)) {
            check(playing != null && invite != null);
            commands.streamByeCmd(device, CHANNEL, playing.getStream(), null);
            check(invite == null && sessions.getclientTransaction(playing) == null);
            playing = null;
            event("RELEASED");
        } else throw new AssertionError();
    }

    public static void main(String[] args) {
        // Only terse test events cross stdout. Discard framework diagnostics and SIP bodies.
        System.setOut(new PrintStream(OutputStream.nullOutputStream()));
        System.setErr(new PrintStream(OutputStream.nullOutputStream()));
        var peer = new test_platform();
        int exit = 0;
        try (var input = new BufferedReader(new InputStreamReader(System.in, StandardCharsets.US_ASCII))) {
            sipPort = Integer.parseInt(input.readLine());
            peerPort = Integer.parseInt(input.readLine());
            mediaPort = Integer.parseInt(input.readLine());
            peer.start(input.readLine(),input.readLine());
            for (String line; (line = input.readLine()) != null && !"EXIT".equals(line);) peer.command(line);
        } catch (Throwable error) { fault(error); exit = 1; }
        finally {
            peer.config.setPassword(null);
            if (peer.stack != null) peer.stack.stop();
        }
        System.exit(exit);
    }
}
