#include "mqtt_intake.h"
#include "camera_packet.h"
#include "clock.h"
#include "decoder.h"
#include "radar_intel.h"
#include "rm_terminal.pb.h"
#include <mosquitto.h>
#include <atomic>

namespace rm_terminal
{
    // `connected` 是 atomic:mosquitto 的回调跑在它自己的网络线程上,而 GUI 的定时
    // tick 在主线程读它。加锁没必要,但普通 bool 的跨线程读写是数据竞争。
    // 计数和时间戳同理:网络线程写,GUI tick 读。-1 表示还没发生过。
    struct MqttIntake::Impl
    {
        MqttIntake* owner;
        Store& store;
        QString host;
        int port;
        int keepalive_s = 5;
        bool camera_demo = false;
        mosquitto* client{};
        Decoder decoder;
        std::atomic<bool> connected{false};
        std::atomic<std::uint64_t> messages{0};
        std::atomic<MonotonicMs> last_message_at{-1};
        std::atomic<MonotonicMs> connected_at{-1};
        std::atomic<std::uint64_t> custom_bytes{0};
        std::atomic<MonotonicMs> last_custom_bytes_at{-1};
        std::function<void(const QString&, const QByteArray&)> observer;
        QString client_id;
        Impl(MqttIntake* o, Store& s, QString h, int p, int self_id) : owner(o), store(s), host(std::move(h)), port(p), decoder(s, RobotId{static_cast<std::uint32_t>(self_id)}), client_id(QString::number(self_id)) {}
    };
    MqttIntake::MqttIntake(Store& s, QString h, int p, int self_id, QObject* parent) : QObject(parent), impl_(new Impl{this, s, std::move(h), p, self_id}) {}
    MqttIntake::~MqttIntake()
    {
        if (impl_->client)
        {
            mosquitto_loop_stop(impl_->client, true);
            mosquitto_destroy(impl_->client);
        }
        delete impl_;
        mosquitto_lib_cleanup();
    }
    bool MqttIntake::connected() const { return impl_->connected.load(); }
    void MqttIntake::setKeepAlive(int seconds) { impl_->keepalive_s = seconds; }
    void MqttIntake::enableCameraDemo() { impl_->camera_demo = true; }
    MqttIntake::LinkStats MqttIntake::linkStats() const
    {
        LinkStats stats;
        stats.connected = impl_->connected.load();
        stats.messages = impl_->messages.load();
        if (const MonotonicMs at = impl_->last_message_at.load(); at >= 0)
            stats.last_message_at = at;
        if (const MonotonicMs at = impl_->connected_at.load(); at >= 0)
            stats.connected_at = at;
        stats.custom_bytes = impl_->custom_bytes.load();
        if (const MonotonicMs at = impl_->last_custom_bytes_at.load(); at >= 0)
            stats.last_custom_bytes_at = at;
        return stats;
    }
    static void on_connect(mosquitto* c, void* data, int rc)
    {
        auto* i = static_cast<MqttIntake::Impl*>(data);
        if (rc == 0)
        {
            for (const std::string& topic : Decoder::topics())
                mosquitto_subscribe(c, nullptr, topic.c_str(), 0);
            mosquitto_subscribe(c, nullptr, "CustomByteBlock", 0);
            // 订阅成功之后才算连上:连上但还没订阅时一条消息都收不到,那段时间里报「已连接」
            // 会让战术提醒以为数据只是暂时没到,而不是根本没在听。
            i->connected_at.store(monotonic_now());
            i->connected.store(true);
            Q_EMIT i->owner->connectionChanged(true);
            Q_EMIT i->owner->diagnostic(QStringLiteral("MQTT subscribed"));
        }
        else
            Q_EMIT i->owner->diagnostic(QStringLiteral("MQTT reconnect pending"));
    }
    static void on_disconnect(mosquitto*, void* data, int rc)
    {
        auto* i = static_cast<MqttIntake::Impl*>(data);
        // 断线必须报出去。战术提醒据此暂停本局:看不见比赛时继续按最后已知的倒计时播报,
        // 会在错误的时刻喊出战术。
        const bool was = i->connected.exchange(false);
        if (was)
            Q_EMIT i->owner->connectionChanged(false);
        Q_EMIT i->owner->diagnostic(rc == 0 ? QStringLiteral("MQTT disconnected") : QStringLiteral("MQTT connection lost"));
    }
    static void on_message(mosquitto*, void* data, const mosquitto_message* m)
    {
        auto* i = static_cast<MqttIntake::Impl*>(data);
        i->messages.fetch_add(1);
        i->last_message_at.store(monotonic_now());
        const std::string topic = m->topic;
        const std::string bytes(static_cast<const char*>(m->payload), m->payloadlen);
        if (i->observer)
            i->observer(QString::fromStdString(topic), QByteArray(static_cast<const char*>(m->payload), m->payloadlen));
        if (topic == "CustomByteBlock")
        {
            rm::CustomByteBlock block;
            if (block.ParseFromString(bytes))
            {
                i->custom_bytes.fetch_add(1);
                i->last_custom_bytes_at.store(monotonic_now());
                const auto data = QByteArray::fromStdString(block.data());
                if (i->camera_demo)
                {
                    const int offset = cameraPayloadOffset(data);
                    if (offset < 0)
                        return;
                    if (data[0] & 1)
                        Q_EMIT i->owner->customBytes(data.mid(8, 25));
                    if (data[0] & 2)
                    {
                        std::string intel(kRadarIntelOffset, '\0');
                        intel.append(block.data(), offset - kRadarIntelBytes, kRadarIntelBytes);
                        if (const auto parsed = parse_radar_intel(intel))
                            i->store.apply(*parsed, monotonic_now());
                    }
                    if (data[6] || data[7])
                        Q_EMIT i->owner->cameraPacket(data);
                    return;
                }
                Q_EMIT i->owner->customBytes(data);
                i->decoder.accept(topic, bytes, monotonic_now());
            }
            else
                Q_EMIT i->owner->diagnostic(QStringLiteral("ignored malformed MQTT message: CustomByteBlock"));
            return;
        }
        const bool ok = i->decoder.accept(topic, bytes, monotonic_now());
        if (!ok)
            Q_EMIT i->owner->diagnostic(QStringLiteral("ignored malformed, stale, invalid, or unknown MQTT message: ") + QString::fromStdString(topic));
    }
    void MqttIntake::setMessageObserver(std::function<void(const QString&, const QByteArray&)> observer) { impl_->observer = std::move(observer); }
    // libmosquitto 2.1 的 connect_async 会当场连一次;网络线程还没起来时这次经常失败(Mac 上实测),
    // 失败后不会再重连,界面就一直「裁判:重连中」。先 loop_start 再连:失败或 Broker 晚起都由网络线程重连。
    bool MqttIntake::start()
    {
        mosquitto_lib_init();
        impl_->client = mosquitto_new(impl_->client_id.toUtf8().constData(), true, impl_);
        if (!impl_->client)
            return false;
        mosquitto_connect_callback_set(impl_->client, on_connect);
        mosquitto_disconnect_callback_set(impl_->client, on_disconnect);
        mosquitto_message_callback_set(impl_->client, on_message);
        return mosquitto_loop_start(impl_->client) == MOSQ_ERR_SUCCESS && mosquitto_connect_async(impl_->client, impl_->host.toUtf8().constData(), impl_->port, impl_->keepalive_s) == MOSQ_ERR_SUCCESS;
    }
    // 断线时直接返回 false,不排队:等重连后再补发的是几秒前的旧姿态,车上的机械臂
    // 会突然去追一个早已过去的位置。libmosquitto 的 publish 可以在网络线程之外调用。
    bool MqttIntake::publish(const char* topic, const std::string& payload)
    {
        if (!impl_->client || !impl_->connected.load())
            return false;
        return mosquitto_publish(impl_->client, nullptr, topic, static_cast<int>(payload.size()), payload.data(), 0, false) == MOSQ_ERR_SUCCESS;
    }
} // namespace rm_terminal
