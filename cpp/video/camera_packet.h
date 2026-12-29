#pragma once

#include <QByteArray>
#include <QtEndian>

namespace rm_terminal
{
    // 仅本地 D 试播。头四字节按旧协议的首个小端 float 读取时必为 NaN，旧版也会拒绝转发。
    inline int cameraPayloadOffset(const QByteArray& packet)
    {
        if (packet.size() != 300 || (packet[0] & 0xfc) != 0x44 ||
            (packet[1] != '1' && packet[1] != '2' && packet[1] != '3' && packet[1] != '5') ||
            quint8(packet[2]) != 0xc0 || packet[3] != 0x7f || qFromBigEndian<quint16>(packet.constData() + 6) > 16384)
            return -1;
        return 8 + ((packet[0] & 1) ? 25 : 0) + ((packet[0] & 2) ? 81 : 0);
    }
}
