#include "camera_frame.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QtEndian>
#include <algorithm>
#include <iostream>
#include <utility>

static QByteArray jpeg(int width)
{
    QImage image(width, 192, QImage::Format_RGB32);
    image.fill(Qt::red);
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "JPEG"))
        qFatal("JPEG encoder unavailable");
    return buffer.data();
}

static QByteArray fragment(const QByteArray& image, quint16 frame, int index)
{
    QByteArray block(300, '\0');
    block.replace(0, 113, QByteArray(113, 'x'));
    block.replace(113, 2, "C1");
    qToBigEndian(frame, block.data() + 115);
    block[117] = char(index);
    qToBigEndian<quint16>(image.size(), block.data() + 118);
    const auto part = image.mid(index * 180, 180);
    block.replace(120, part.size(), part);
    return block;
}

// D 包：8 字节头 + 可选 25B arm / 81B radar + 本片数据 + 补零到 packet_size。
static QByteArray dPacket(char mode, quint8 flags, quint8 number, quint8 index, quint16 total,
                          const QByteArray& part, int packet_size)
{
    QByteArray block;
    block.append(char(0x44 | flags));
    block.append(mode);
    block.append(char(0xc0));
    block.append(char(0x7f));
    block.append(char(number));
    block.append(char(index));
    block.append(char(total >> 8));
    block.append(char(total & 0xff));
    block.append(QByteArray((flags & 1) ? 25 : 0, 'a'));
    block.append(QByteArray((flags & 2) ? 81 : 0, 'r'));
    block.append(part);
    if (block.size() > packet_size)
        qFatal("test packet overflow");
    block.append(QByteArray(packet_size - block.size(), '\0'));
    return block;
}

// 像发送端那样一帧拆多片：每片固定 300 字节，arm/radar 槽按 tick 相位出现，所以同帧各片
// 宽度在 186..292 之间变；skip >= 0 时丢掉那一片，step_ms 控制每片的 now_ms。
static void sendD(rm_terminal::CameraStream& stream, char mode, quint8 phase, quint8 number,
                  const QByteArray& frame, int skip, qint64 start_ms, qint64 step_ms = 10)
{
    int pos = 0;
    for (int i = 0; pos < frame.size() || i == 0; ++i)
    {
        const int tick = phase + i;
        const quint8 flags = quint8((tick % 5 == 0 ? 1 : 0) | (tick % 10 == 0 ? 2 : 0));
        const int capacity = 300 - 8 - ((flags & 1) ? 25 : 0) - ((flags & 2) ? 81 : 0);
        const QByteArray part = frame.mid(pos, capacity);
        pos += part.size();
        if (i > 255)
            qFatal("too many fragments for the test");
        if (i != skip)
            stream.push(dPacket(mode, flags, number, quint8(i), quint16(frame.size()), part, 300),
                        start_ms + i * step_ms);
    }
}

static int fragmentCount(const QByteArray& frame, quint8 phase)
{
    int pos = 0;
    int i = 0;
    while (pos < frame.size())
    {
        const int tick = phase + i;
        const quint8 flags = quint8((tick % 5 == 0 ? 1 : 0) | (tick % 10 == 0 ? 2 : 0));
        pos += std::min(int(frame.size()) - pos, 300 - 8 - ((flags & 1) ? 25 : 0) - ((flags & 2) ? 81 : 0));
        ++i;
    }
    return i;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    rm_terminal::CameraFrame camera;
    const QByteArray image = jpeg(256);
    auto send = [&](const QByteArray& data, quint16 id, int skip, qint64 interval) {
        QImage result;
        for (int i = 0; i * 180 < data.size(); ++i)
        {
            if (i == skip)
                continue;
            result = camera.push(fragment(data, id, i), i * interval);
            if (!result.isNull() && (i + 1) * 180 < data.size())
                qFatal("published an incomplete image");
        }
        return result;
    };
    if (!camera.push(QByteArray(113, 'x'), 0).isNull() || !send(image, 7, 1, 20).isNull()
        || !send(image, 8, 0, 20).isNull() || !send(image, 9, -1, 1600).isNull()
        || !send(jpeg(320), 10, -1, 20).isNull() || !send(image.chopped(2), 11, -1, 20).isNull())
        qFatal("accepted a missing, stale, malformed or wrong-size image");
    for (int id : {65535, 0})
    {
        const QImage restored = send(image, id, -1, 20);
        if (restored.size() != QSize(256, 192) || restored.pixelColor(0, 0).red() < 240)
            qFatal("failed to recover a complete image");
    }

    // D 流：D1 解 JPEG。display 回调收集解出来的图。
    QVector<QImage> shown;
    rm_terminal::CameraStream stream([&](QImage frame) { shown.append(std::move(frame)); });
    auto expect = [&](int count, const char* what) {
        if (shown.size() != count)
            qFatal("unexpected display count: %s", what);
        if (count > 0 && (shown.last().size() != QSize(256, 192) || shown.last().pixelColor(0, 0).red() < 240))
            qFatal("displayed a wrong image: %s", what);
    };

    // 1. 片宽可变：同一帧里 arm/radar 槽按 tick 相位出现，各片容量不同；末片补零要按帧长截掉。
    int count = 0;
    qint64 now = 100;
    quint8 number = 0;
    for (quint8 phase = 0; phase < 5; ++phase)
    {
        sendD(stream, '1', phase, number++, image, -1, now);
        expect(++count, "variable fragment width");
        now += 200;
    }

    // 2. 失片/断帧不显示，下一张完整的图恢复；帧号按 mod 256 回绕。
    for (quint8 id : {quint8(255), quint8(0), quint8(1)})
    {
        sendD(stream, '1', 0, id, image, -1, now);
        expect(++count, "frame number wrap");
        now += 200;
    }
    const int last_index = fragmentCount(image, 0) - 1;
    if (last_index < 2)
        qFatal("test image too small for a middle-fragment loss");
    sendD(stream, '1', 0, number++, image, last_index / 2, now); // 丢中间片
    expect(count, "lost middle fragment");
    now += 200;
    sendD(stream, '1', 0, number++, image, 0, now); // 丢首片
    expect(count, "lost first fragment");
    now += 200;
    sendD(stream, '1', 0, number++, image, last_index, now); // 丢末片
    expect(count, "lost last fragment");
    now += 200;
    sendD(stream, '1', 0, number++, image, -1, now, 1500); // 断片超时
    expect(count, "stale partial frame");
    now += 10000;
    sendD(stream, '1', 0, number++, image, -1, now);
    expect(++count, "recovery after loss");
    now += 200;

    // 3. 坏图（尺寸不对、截断、内容不是 JPEG）不显示，随后恢复正常。
    sendD(stream, '1', 0, number++, jpeg(320), -1, now);
    expect(count, "wrong-size JPEG");
    now += 200;
    sendD(stream, '1', 0, number++, image.chopped(2), -1, now);
    expect(count, "truncated JPEG");
    now += 200;
    sendD(stream, '1', 0, number++, QByteArray("\xff\xd8", 2) + QByteArray(500, 'x') + "\xff\xd9", -1, now);
    expect(count, "corrupt JPEG");
    now += 200;
    sendD(stream, '1', 2, number++, image, -1, now);
    expect(++count, "recovery after bad image");
    now += 200;

    // 4. 空闲包和非法包忽略。
    stream.push(dPacket('1', 0, number, 0, 0, QByteArray(), 300), now);
    stream.push(QByteArray(113, 'x'), now);
    stream.push(QByteArray(299, '\0'), now);
    expect(count, "idle or invalid packet");
    now += 200;

    // 5. 切到 HEVC：没有关键帧/参数集或不是 Annex B 的帧不解也不显示；切回 D1 即刻恢复。
    sendD(stream, '2', 0, number++, QByteArray(400, 'x'), -1, now);
    expect(count, "D2 garbage");
    now += 200;
    sendD(stream, '3', 0, number++, QByteArray("\x00\x00\x00\x01\x02\x01", 6) + QByteArray(100, 'p'), -1, now);
    expect(count, "D3 non-key frame");
    now += 200;
    sendD(stream, '1', 0, number++, image, -1, now);
    expect(++count, "D1 after mode switch");
    now += 200;

    // 6. 析构时没有解码器在跑，也应正常退出。
    std::cout << "camera frames: loss, stale, malformed, recovery and wrap ok\n"
                 "camera stream: D1 variable fragments, loss, recovery and mode switch ok\n";
}
