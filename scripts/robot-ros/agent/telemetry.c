// Fixed, read-only-to-ROS test payload. No actuator topic or external endpoint.
#include <uxr/client/client.h>
#include <uxr/client/util/ping.h>
#include <ucdr/microcdr.h>
#include <fcntl.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

enum { HISTORY = 8, DOMAIN = 20 };
static const char topic[] = "rt/fastbee/jazzy_probe/int32";
static const char type[] = "std_msgs::msg::dds_::Int32_";

static bool command(const char* expected) {
    char line[24];
    return fgets(line, sizeof(line), stdin) && !strcmp(line, expected);
}

static bool entities(uxrSession* s, uxrStreamId out, uxrObjectId writer) {
    const uxrObjectId participant = uxr_object_id(1, UXR_PARTICIPANT_ID);
    const uxrObjectId channel = uxr_object_id(1, UXR_TOPIC_ID);
    const uxrObjectId publisher = uxr_object_id(1, UXR_PUBLISHER_ID);
    // Keep the first sample available while this writer discovers the observer.
    // Each generation owns a new writer. Its history dies with the Agent.
    const uxrQoS_t qos = {.durability = UXR_DURABILITY_TRANSIENT_LOCAL, .reliability = UXR_RELIABILITY_RELIABLE,
                          .history = UXR_HISTORY_KEEP_LAST, .depth = 4};
    uint16_t requests[4];
    requests[0] = uxr_buffer_create_participant_bin(s, out, participant, DOMAIN, "/fastbee_jazzy_probe", UXR_REPLACE);
    requests[1] = uxr_buffer_create_topic_bin(s, out, channel, participant, topic, type, UXR_REPLACE);
    requests[2] = uxr_buffer_create_publisher_bin(s, out, publisher, participant, UXR_REPLACE);
    requests[3] = uxr_buffer_create_datawriter_bin(s, out, writer, publisher, channel, qos, UXR_REPLACE);
    uint8_t status[4] = {255, 255, 255, 255};
    if (!uxr_run_session_until_all_status(s, 4000, requests, status, 4)) return false;
    for (unsigned i = 0; i < 4; ++i) {
        if (status[i] != UXR_STATUS_OK && status[i] != UXR_STATUS_OK_MATCHED) return false;
    }
    return true;
}

static bool exchange(uxrCommunication* comm, unsigned generation) {
    uxrSession session;
    if (!uxr_ping_agent_attempts(comm, 250, 20)) return false;
    uxr_init_session(&session, comm, 0x7fa00000u + generation);
    if (!uxr_create_session(&session)) return false;
    uint8_t send[HISTORY * UXR_CONFIG_UDP_TRANSPORT_MTU], receive[sizeof(send)];
    uxrStreamId out = uxr_create_output_reliable_stream(&session, send, sizeof(send), HISTORY);
    uxr_create_input_reliable_stream(&session, receive, sizeof(receive), HISTORY);
    uxrObjectId writer = uxr_object_id(1, UXR_DATAWRITER_ID);
    bool ok = entities(&session, out, writer) && uxr_ping_agent_session(&session, 300, 3);
    if (ok) printf("OPEN %u\n", generation);
    for (int index = 1; ok && index <= 3; ++index) {
        // The supervisor supplies only timing. Neither the payload nor topic is configurable.
        const int32_t value = generation == 1 ? -1000 - index : 2000 + index;
        ucdrBuffer data;
        ok = command("WRITE\n") && uxr_prepare_output_stream(&session, out, writer, &data, 4) &&
             ucdr_serialize_int32_t(&data, value) && uxr_run_session_until_confirm_delivery(&session, 2000);
        if (ok) printf("ACK %d\n", (int)value);
    }
    if (ok && generation == 1 && command("PROBE_DOWN\n")) {
        // The fault-injected Agent has already exited. Drop the dead stream
        // and all its sequence state before reconnecting in this same process.
        if (uxr_ping_agent_session(&session, 250, 3)) return false;
        puts("LOST");
        return true;
    }
    ok = ok && generation == 2 && command("CLOSE\n");
    return uxr_delete_session_retries(&session, 3) && ok;
}

int main(int argc, char** argv) {
    if (argc != 2 || !getenv("FASTBEE_XRCE_PRIVATE")) return 2;
    struct if_nameindex* names = if_nameindex();
    if (!names || !names[0].if_name || strcmp(names[0].if_name, "lo") || names[1].if_index) return 2;
    if_freenameindex(names);
    const bool udp = !strcmp(argv[1], "udp");
    int master = -1;
    if (!udp) {
        unsigned int number;
        if (sscanf(argv[1], "pty:%d", &master) != 1 || master < 3 || ioctl(master, TIOCGPTN, &number) != 0) return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    for (unsigned round = 1; round <= 2; ++round) {
        if (!command("CONNECT\n")) return 3;
        bool ok;
        if (udp) {
            uxrUDPTransport t;
            if (!uxr_init_udp_transport(&t, UXR_IPv4, "127.0.0.1", "20888")) return 4;
            ok = exchange(&t.comm, round);
            if (!uxr_close_udp_transport(&t)) return 5;
        } else {
            uxrSerialTransport t;
            int fd = dup(master);
            if (fd < 0 || !uxr_init_serial_transport(&t, fd, 0, 1)) return 6;
            ok = exchange(&t.comm, round);
            if (!uxr_close_serial_transport(&t)) return 7;
        }
        if (!ok) return 8;
    }
    if (master >= 0 && close(master)) return 9;
    puts("CLOSED");
    return 0;
}
