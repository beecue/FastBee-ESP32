#include "network.h"
#include "core/MemoryBudget.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "mqtt_client.h"
#include <atomic>
#include <cstdio>

namespace Jc::Net {
namespace {
// Deep-copy only small complete probe messages. The event task never calls a
// blocking MQTT API. One owner creates, drains, stops and destroys each client.
struct Notice {
    int type, id, grade;
    int tn, n;
    char topic[52], body[96];
};

struct Client {
    esp_mqtt_client_handle_t handle = nullptr;
    QueueHandle_t notices = nullptr;
    std::atomic<bool> failed{false};
    uint32_t broker = 0, local = 0;
    char name[24]{}, topic[52]{}, body[96]{}, host[16]{};
    Probe probe;
    Retry reconnect;
    int64_t deadline = 0, next = 0;
    unsigned serial = 0;
    bool running = false;
    bool blocked = false;

    static void event(void* ctx, esp_event_base_t, int32_t id, void* data) {
        auto& self = *static_cast<Client*>(ctx);
        auto* e = static_cast<esp_mqtt_event_handle_t>(data);
        Notice item{};
        item.type = id;
        item.id = e->msg_id;
        switch (id) {
            case MQTT_EVENT_ERROR:
            case MQTT_EVENT_DISCONNECTED:
                self.failed = true;
                return;
            case MQTT_EVENT_CONNECTED:
            case MQTT_EVENT_PUBLISHED:
                break;
            case MQTT_EVENT_SUBSCRIBED:
                item.grade = e->data && e->data_len == 1 ? uint8_t(e->data[0]) : -1;
                break;
            case MQTT_EVENT_DATA:
                if (e->retain || e->qos != 1 || e->current_data_offset || e->data_len != e->total_data_len ||
                    !e->data || !e->topic || e->data_len <= 0 || size_t(e->data_len) >= sizeof(item.body) ||
                    e->topic_len <= 0 || size_t(e->topic_len) >= sizeof(item.topic)) return;
                item.n = e->data_len;
                item.tn = e->topic_len;
                std::memcpy(item.body, e->data, item.n);
                std::memcpy(item.topic, e->topic, item.tn);
                break;
            default:
                return;
        }
        if (xQueueSend(self.notices, &item, 0) != pdTRUE) self.failed = true;
    }

    bool start(int64_t now, Metrics& m) {
        using Budget = FastBee::MemoryBudget;
        if (Budget::dram8Free() < Budget::GUARD_WARN_DRAM_FREE + 16384 ||
            Budget::dram8Largest() < 12288) {
            m.mqtt = "low";
            return false;
        }
        if (!notices) notices = xQueueCreate(8, sizeof(Notice));
        if (!notices) return false;
        std::snprintf(host, sizeof(host), "%u.%u.%u.%u", unsigned(broker >> 24),
                      unsigned((broker >> 16) & 255), unsigned((broker >> 8) & 255), unsigned(broker & 255));
        std::snprintf(name, sizeof(name), "jc-%08x%08x", unsigned(esp_random()), unsigned(esp_random()));
        std::snprintf(topic, sizeof(topic), "fastbee/%s/probe", name);
        esp_mqtt_client_config_t cfg{};
        cfg.broker.address.hostname = host;
        cfg.broker.address.port = 1883;
        cfg.broker.address.transport = MQTT_TRANSPORT_OVER_TCP;
        cfg.credentials.client_id = name;
        cfg.session.protocol_ver = MQTT_PROTOCOL_V_3_1_1;
        cfg.session.keepalive = 30;
        cfg.session.message_retransmit_timeout = 15000;
        cfg.network.disable_auto_reconnect = true;
        cfg.network.timeout_ms = 3500;
        cfg.task.stack_size = 6144;
        cfg.buffer.size = cfg.buffer.out_size = 1024;
        cfg.outbox.limit = 2048;
        handle = esp_mqtt_client_init(&cfg);
        if (!handle || esp_mqtt_client_register_event(handle, MQTT_EVENT_ANY, event, this) != ESP_OK ||
            esp_mqtt_client_start(handle) != ESP_OK) return false;
        running = true;
        m.mqtt = "connecting";
        deadline = now + 10 * second;
        return true;
    }

    bool close(Metrics& m) {
        m.ack = m.echo = false;
        if (handle) {
            if (running) esp_mqtt_client_stop(handle);
            if (esp_mqtt_client_destroy(handle) != ESP_OK) {
                blocked = true;  // Callback ownership uncertain. Do not reuse or free the queue.
                return false;
            }
            handle = nullptr;
        }
        running = false;
        if (notices) {
            vQueueDelete(notices);
            notices = nullptr;
        }
        failed = false;
        probe = {};
        next = deadline = 0;
        return true;
    }

    bool pump(int64_t now, Metrics& m) {
        Notice n;
        for (int i = 0; i < 8 && xQueueReceive(notices, &n, 0) == pdTRUE; ++i) {
            switch (n.type) {
                case MQTT_EVENT_CONNECTED:
                    probe.subscribeId = esp_mqtt_client_subscribe_single(handle, topic, 1);
                    if (probe.subscribeId <= 0) return false;
                    m.mqtt = "subscribing";
                    deadline = now + 8 * second;
                    break;
                case MQTT_EVENT_SUBSCRIBED:
                    if (!probe.suback(n.id, n.grade)) return false;
                    next = now;
                    break;
                case MQTT_EVENT_PUBLISHED:
                    probe.puback(n.id);
                    break;
                case MQTT_EVENT_DATA:
                    probe.receive(false, 1, 0, n.n, n.topic, n.tn, n.body, n.n, topic, body);
                    break;
            }
        }
        if (failed || (deadline && now >= deadline)) return false;
        if (probe.subscribed && next && now >= next) {
            int len = std::snprintf(body, sizeof(body), "{\"seq\":%u,\"dram\":%u}", ++serial,
                                    unsigned(FastBee::MemoryBudget::dram8Free()));
            if (len <= 0 || size_t(len) >= sizeof(body)) return false;
            probe.sent(esp_mqtt_client_enqueue(handle, topic, body, len, 1, 0, true));
            if (probe.publishId <= 0) return false;
            next = 0;
            deadline = now + 10 * second;
            m.mqtt = "probing";
        }
        m.ack = probe.ack;
        m.echo = probe.echoed;
        if (!next && probe.success()) {
            ++m.rounds;
            deadline = 0;
            next = now + 15 * second;
            reconnect = {};
            m.mqtt = "verified";
        }
        return true;
    }
};
Client client;
}  // namespace

void telemetry(Action command, uint32_t broker, Route route, int64_t now, Metrics& m) {
    auto& c = client;
    if (c.blocked) {
        m.mqtt = "failed";
        return;
    }
    if (command == Action::End || command == Action::StopMqtt || command == Action::StartMqtt) {
        c.broker = 0;
        c.reconnect = {};
        if (!c.close(m)) {
            m.mqtt = "failed";
            return;
        }
        m.mqtt = "off";
        if (command != Action::StartMqtt) return;
        if (!route.broker(broker)) {
            m.mqtt = "rejected";
            return;
        }
        c.broker = broker;
        c.local = route.ip;
        m.rounds = 0;
    }
    if (!c.broker) return;
    if (!route.valid()) {
        m.mqtt = c.close(m) ? "waiting" : "failed";
        return;
    }
    if (!route.broker(c.broker) || c.local != route.ip) {
        c.broker = 0;
        m.mqtt = c.close(m) ? "rejected" : "failed";
        return;
    }
    if (c.reconnect.due && !c.reconnect.take(now)) return;
    if (c.handle ? c.pump(now, m) : c.start(now, m)) return;
    if (c.close(m) && c.reconnect.later(now)) {
        m.mqtt = "retry";
    } else {
        c.broker = 0;
        m.mqtt = "failed";
    }
}
}  // namespace Jc::Net
