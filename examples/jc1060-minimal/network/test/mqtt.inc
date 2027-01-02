// Included by session.cpp only. Synchronous deterministic broker events.
using QueueHandle_t = std::deque<std::vector<char>>*;
using esp_mqtt_client_handle_t = int*;
enum { pdTRUE = 1, MQTT_TRANSPORT_OVER_TCP, MQTT_PROTOCOL_V_3_1_1, MQTT_EVENT_ANY,
       MQTT_EVENT_CONNECTED, MQTT_EVENT_DISCONNECTED, MQTT_EVENT_SUBSCRIBED,
       MQTT_EVENT_PUBLISHED, MQTT_EVENT_DATA, MQTT_EVENT_ERROR };
struct Packet {
    int msg_id, data_len, topic_len, total_data_len, current_data_offset, qos;
    bool retain;
    const char *topic, *data;
};
using esp_mqtt_event_handle_t = Packet*;
struct esp_mqtt_client_config_t {
    struct { struct { const char* hostname; int port, transport; } address; } broker;
    struct { const char* client_id; } credentials;
    struct { int protocol_ver, keepalive, message_retransmit_timeout; } session;
    struct { int timeout_ms; bool disable_auto_reconnect; } network;
    struct { int stack_size; } task;
    struct { int size, out_size; } buffer;
    struct { int limit; } outbox;
};
size_t sizeOfNotice;
unsigned seed, liveClients, publications;
Callback mqttEvent;
void* callbackArg;
std::string subscribed, lastBody;
QueueHandle_t xQueueCreate(int count, size_t size) {
    assert(count == 8);
    sizeOfNotice = size;
    return new std::deque<std::vector<char>>;
}
int xQueueSend(QueueHandle_t q, void* data, int) {
    if (q->size() == 8) return 0;
    char* p = static_cast<char*>(data);
    q->emplace_back(p, p + sizeOfNotice);
    return pdTRUE;
}
int xQueueReceive(QueueHandle_t q, void* data, int) {
    if (q->empty()) return 0;
    std::memcpy(data, q->front().data(), sizeOfNotice);
    q->pop_front();
    return pdTRUE;
}
void vQueueDelete(QueueHandle_t q) { delete q; }
unsigned esp_random() { return ++seed; }
int* esp_mqtt_client_init(esp_mqtt_client_config_t* cfg) {
    assert(!liveClients && cfg->network.disable_auto_reconnect && cfg->broker.address.port == 1883);
    assert(!std::strcmp(cfg->broker.address.hostname, "192.168.35.18") && cfg->outbox.limit == 2048);
    ++liveClients;
    return new int;
}
int esp_mqtt_client_register_event(int*, int, Callback cb, void* arg) {
    mqttEvent = cb;
    callbackArg = arg;
    return 0;
}
int esp_mqtt_client_start(int*) { return 0; }
int esp_mqtt_client_stop(int*) { return 0; }
int esp_mqtt_client_destroy(int* client) { delete client; --liveClients; return 0; }
int esp_mqtt_client_subscribe_single(int*, const char* topic, int qos) {
    assert(qos == 1);
    subscribed = topic;
    return 22;
}
int esp_mqtt_client_enqueue(int*, const char* topic, const char* body, int n, int qos, int retain, bool store) {
    assert(subscribed == topic && qos == 1 && !retain && store);
    lastBody.assign(body, n);
    ++publications;
    return 32;
}
void emit(int eventId, int id, const std::string& data = "", bool retain = false) {
    Packet event{id, int(data.size()), int(subscribed.size()), int(data.size()), 0, 1,
                 retain, subscribed.c_str(), data.c_str()};
    mqttEvent(callbackArg, 0, eventId, &event);
}
void exerciseClient() {
    using namespace Jc::Net;
    Metrics m;
    Route route{0xc0a82311, 0xffffff00};
    int64_t now = second;
    auto drive = [&]() { telemetry(Action::None, 0, route, ++now, m); };
    telemetry(Action::StartMqtt, apIp, route, now, m);
    assert(!liveClients && !std::strcmp(m.mqtt, "rejected"));
    telemetry(Action::StartMqtt, route.ip + 1, route, now, m);
    assert(liveClients == 1 && !publications);
    emit(MQTT_EVENT_CONNECTED, 0);
    drive();
    emit(MQTT_EVENT_SUBSCRIBED, 22, std::string(1, char(0x80)));
    drive();
    assert(!liveClients && !publications);
    now += 2 * second;
    drive();
    emit(MQTT_EVENT_CONNECTED, 0);
    drive();
    emit(MQTT_EVENT_SUBSCRIBED, 22, std::string(1, 1));
    drive();
    assert(publications == 1 && !m.ack && !m.echo);
    emit(MQTT_EVENT_DATA, 0, lastBody, true);
    emit(MQTT_EVENT_PUBLISHED, 31);
    drive();
    assert(!m.ack && !m.echo && m.rounds == 0);
    emit(MQTT_EVENT_DATA, 0, lastBody);
    drive();
    assert(!m.ack && m.echo && !m.rounds);
    emit(MQTT_EVENT_PUBLISHED, 32);
    drive();
    assert(m.ack && m.echo && m.rounds == 1);
    const auto first = lastBody, topic = subscribed;
    now += 15 * second;
    drive();
    assert(publications == 2 && first != lastBody && !m.ack && !m.echo);
    emit(MQTT_EVENT_DATA, 0, first);
    drive();
    assert(!m.echo && m.rounds == 1);
    telemetry(Action::None, 0, {}, ++now, m);
    assert(!liveClients);
    drive();
    emit(MQTT_EVENT_CONNECTED, 0);
    drive();
    assert(subscribed != topic && publications == 2);
    for (int n = 0; n < 9; ++n) emit(MQTT_EVENT_PUBLISHED, 32);
    drive();
    assert(!liveClients && m.rounds == 1);
    telemetry(Action::StopMqtt, 0, {}, ++now, m);
    now += 30 * second;
    drive();
    assert(!liveClients && !std::strcmp(m.mqtt, "off"));
    std::puts("PASS MQTT: SUBACK denial, timed retry, retained, stale, QoS1 echo first, link loss, overflow, stop");
}
