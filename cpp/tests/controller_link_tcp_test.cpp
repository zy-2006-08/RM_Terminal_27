// 回环 TCP 假机械臂链路:Windows 模拟器不需要虚拟串口驱动,终端用 tcp:// 地址连它。
// 用 QTcpServer 当假机械臂,跨平台跑。

#include "controller_link.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>

#include <cstdio>
#include <cstring>
#include <functional>

namespace
{

    int failures = 0;

    void check(bool condition, const char* label)
    {
        if (condition)
            return;
        std::fprintf(stderr, "FAIL %s\n", label);
        ++failures;
    }

    bool wait_until(const std::function<bool()>& done, int timeout_ms)
    {
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < timeout_ms)
        {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (done())
                return true;
            QThread::msleep(5);
        }
        return done();
    }

    QByteArray joint_frame(float first, std::uint8_t seq)
    {
        const float joints[6] = {first, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f};
        QByteArray data(rm_terminal::kCustomControllerDataBytes, '\0');
        std::memcpy(data.data(), joints, sizeof(joints));
        return rm_terminal::encode_referee_frame(rm_terminal::kCustomControllerCmd, data, seq);
    }

    void invalid_address_reports_error()
    {
        rm_terminal::ControllerLink link(QStringLiteral("tcp://127.0.0.1:0"), 115200);
        link.start();
        check(link.stats().configured, "a tcp path is configured");
        check(!link.stats().open, "an invalid tcp address never opens");
        check(link.stats().error.contains(QStringLiteral("地址无效")), "invalid tcp address explains itself");
    }

    void tcp_arm_round_trip_and_reconnect()
    {
        QTcpServer server;
        check(server.listen(QHostAddress::LocalHost, 0), "fake arm listens on loopback");
        const QString path = QStringLiteral("tcp://127.0.0.1:%1").arg(server.serverPort());

        rm_terminal::ControllerLink link(path, 115200);
        int signalled = 0;
        QByteArray last;
        QObject::connect(&link, &rm_terminal::ControllerLink::frameReceived, [&](const QByteArray& data) {
            ++signalled;
            last = data;
        });
        const QByteArray feedback = rm_terminal::encode_referee_frame(
            rm_terminal::kArmFeedbackCmd, QByteArray(rm_terminal::kArmFeedbackBytes, '\x11').left(rm_terminal::kArmFeedbackBytes), 1);
        link.start();
        check(!link.send(feedback), "nothing is written before the tcp arm connects");

        check(wait_until([&] { return server.hasPendingConnections();
              }, 1000), "the link connects to the tcp arm");
        QTcpSocket* peer = server.nextPendingConnection();
        check(peer != nullptr, "fake arm accepted the link");
        if (!peer)
            return;
        check(wait_until([&] { return link.stats().open;
              }, 1000), "the link reports open after tcp connect");
        check(link.stats().path == path, "tcp path is kept in stats");

        // 半帧 + 半帧 + 一整帧:解析器要跨 read 边界拼帧。
        const QByteArray frame1 = joint_frame(0.3f, 1);
        const QByteArray frame2 = joint_frame(0.6f, 2);
        peer->write(frame1.left(10));
        peer->write(frame1.mid(10) + frame2);
        peer->flush();
        check(wait_until([&] { return signalled == 2;
              }, 1000), "chunked tcp frames are forwarded");
        check(link.stats().frames == 2, "two frames are counted");
        check(last.size() == rm_terminal::kCustomControllerDataBytes, "the 30-byte payload is forwarded");
        check(link.stats().joints[0] > 0.59f && link.stats().joints[0] < 0.61f, "joints come from the newest frame");

        // 坏帧丢、计数,后面的好帧照收
        QByteArray bad = joint_frame(0.9f, 3);
        bad[10] = static_cast<char>(bad[10] ^ 0x55);
        peer->write(bad);
        peer->flush();
        check(wait_until([&] { return link.stats().bad_frames >= 1;
              }, 1000), "a corrupt tcp frame is counted as bad");
        check(signalled == 2, "a corrupt tcp frame is not forwarded");
        peer->write(joint_frame(0.7f, 4));
        peer->flush();
        check(wait_until([&] { return signalled == 3;
              }, 1000), "a good frame after a bad one is still forwarded");

        // 终端 -> 假机械臂:0x0309 反馈帧字节完整到达
        check(link.send(feedback), "feedback is written to the tcp arm");
        check(wait_until([&] { return peer->bytesAvailable() >= feedback.size();
              }, 1000), "the fake arm receives feedback bytes");
        check(peer->readAll() == feedback, "feedback bytes match the encoded frame");
        check(link.stats().sent == 1, "sent feedback is counted");

        // 拔线 = 假机械臂断开连接;链路应报断开并每 500ms 自动重连
        peer->disconnectFromHost();
        check(wait_until([&] { return !link.stats().open;
              }, 1000), "tcp disconnect closes the link");
        check(link.stats().error.contains(QStringLiteral("断开")), "tcp disconnect records a reason");
        check(wait_until([&] { return server.hasPendingConnections();
              }, 2000), "the link reconnects to the tcp arm");
        QTcpSocket* peer2 = server.nextPendingConnection();
        check(peer2 != nullptr, "fake arm accepted the reconnected link");
        if (peer2)
        {
            check(wait_until([&] { return link.stats().open;
                  }, 1000), "the reconnected link is open again");
            peer2->write(joint_frame(0.4f, 5));
            peer2->flush();
            check(wait_until([&] { return signalled == 4;
                  }, 1000), "frames flow again after reconnect");
            peer2->disconnectFromHost();
        }
    }

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    invalid_address_reports_error();
    tcp_arm_round_trip_and_reconnect();
    if (failures != 0)
    {
        std::fprintf(stderr, "controller_link_tcp_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("controller_link_tcp_test: all checks passed\n");
    return 0;
}
