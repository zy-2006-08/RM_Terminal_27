#include "camera_frame.h"
#include "camera_packet.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QImageReader>
#include <QStandardPaths>
#include <QtEndian>
#include <algorithm>
#include <cstring>
#include <utility>

namespace rm_terminal
{
    namespace
    {
        constexpr int kFrameTimeoutMs = 1000;
        // ffmpeg 消费不过来时积压的上限。每帧最多 16 KB。
        constexpr qint64 kMaxQueuedBytes = 256 * 1024;

        std::pair<int, int> hevcSize(int mode)
        {
            if (mode == 5)
                return {640, 480};
            if (mode == 2)
                return {320, 240};
            return {480, 360};
        }

        struct HevcSummary
        {
            bool annex_b = false;
            bool vps = false;
            bool sps = false;
            bool pps = false;
            bool key = false;
        };

        // 扫 Annex B 起始码（00 00 01 或 00 00 00 01），记下 VPS/SPS/PPS 和 IRAP 关键帧
        // （NAL 类型 16..21）。NAL 载荷经防竞争字节处理，里面不会再出现 00 00 01。
        HevcSummary summarizeHevc(const QByteArray& frame)
        {
            HevcSummary s;
            int pos = 0;
            while (pos + 3 <= frame.size())
            {
                int start = -1;
                for (int i = pos; i + 3 <= frame.size(); ++i)
                {
                    if (frame.at(i) == 0 && frame.at(i + 1) == 0 && frame.at(i + 2) == 1)
                    {
                        start = i + 3;
                        break;
                    }
                }
                if (start < 0 || start >= frame.size())
                    break;
                s.annex_b = true;
                const int type = (quint8(frame.at(start)) >> 1) & 0x3f;
                if (type == 32)
                    s.vps = true;
                else if (type == 33)
                    s.sps = true;
                else if (type == 34)
                    s.pps = true;
                else if (type >= 16 && type <= 21)
                    s.key = true;
                pos = start + 1;
            }
            return s;
        }
    } // namespace

    QImage CameraFrame::push(const QByteArray& block, qint64 now_ms)
    {
        constexpr int chunk = 180;
        if (block.size() != 300 || block[113] != 'C' || block[114] != '1')
            return {};
        const auto id = qFromBigEndian<quint16>(block.constData() + 115);
        const int offset = static_cast<quint8>(block[117]) * chunk;
        const int size = qFromBigEndian<quint16>(block.constData() + 118);
        if (size > 9000 || offset >= size)
            return {};

        // 每张图独立编码。缺片就等下一张的第 0 片，不用旧图补洞。
        if (offset == 0)
        {
            jpeg_.clear();
            id_ = id;
            size_ = size;
            started_ = now_ms;
        }
        if (id != id_ || size != size_ || offset != jpeg_.size() || now_ms - started_ > 1500)
            return {};
        jpeg_.append(block.constData() + 120, std::min(chunk, size - offset));
        if (jpeg_.size() != size || !jpeg_.startsWith("\xff\xd8") || !jpeg_.endsWith("\xff\xd9"))
            return {};

        QBuffer buffer(&jpeg_);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer, "jpeg");
        reader.setAutoDetectImageFormat(false);
        if (reader.size() != QSize(256, 192))
            return {};
        return reader.read();
    }

    CameraStream::CameraStream(std::function<void(QImage)> display, QObject* parent)
        : QObject(parent), display_(std::move(display))
    {
        connect(&decoder_, &QProcess::readyReadStandardOutput, this, [this] { decoderOutput(); });
        connect(&decoder_, &QProcess::started, this, [this] {
            if (!pending_.isEmpty() && decoder_.write(pending_) < 0)
                wait_key_ = true;
            pending_.clear();
        });
        // 只看 `-loglevel error` 的错误输出：必须排空，否则管道写满会卡住 ffmpeg。
        connect(&decoder_, &QProcess::readyReadStandardError, this, [this] { decoder_.readAllStandardError(); });
        connect(&decoder_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
            if (stopping_)
                return;
            raw_.clear();
            pending_.clear();
            wait_key_ = true;
        });
        connect(&decoder_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this](int, QProcess::ExitStatus) {
            if (stopping_)
                return;
            // 解码器没了：已经喂进去的帧可能没有下文，等下一个关键帧再拉起新进程。
            raw_.clear();
            pending_.clear();
            wait_key_ = true;
        });
    }

    CameraStream::~CameraStream() { stopDecoder(); }

    void CameraStream::resetFrame(bool wait_key)
    {
        frame_.clear();
        frame_no_ = -1;
        next_index_ = 0;
        frame_len_ = 0;
        started_ms_ = 0;
        if (wait_key)
        {
            wait_key_ = true;
            expected_no_ = -1;
        }
    }

    void CameraStream::push(const QByteArray& packet, qint64 now_ms)
    {
        const int offset = cameraPayloadOffset(packet);
        if (offset < 0)
            return;
        const int total = qFromBigEndian<quint16>(packet.constData() + 6);
        if (total == 0) // 空闲包，没有视频
            return;
        const int mode = packet.at(1) - '0';
        if (mode != mode_)
        {
            // 先停旧解码器再换尺寸：停的过程中可能读出旧模式的帧。
            stopDecoder();
            mode_ = mode;
            resetFrame(true);
        }
        const int number = quint8(packet.at(4));
        const int index = quint8(packet.at(5));
        if (index == 0)
        {
            // 没收完就来了新帧，或帧号对不上（整帧丢失/重复）：残帧丢掉；HEVC 少了一帧，
            // 后面要等带参数集的关键帧，不能拿 P 帧接着解。
            if (next_index_ > 0 || (mode_ != 1 && expected_no_ >= 0 && number != expected_no_))
                resetFrame(true);
            frame_.clear();
            frame_no_ = number;
            frame_len_ = total;
            started_ms_ = now_ms;
            next_index_ = 0;
        }
        else if (next_index_ == 0 || frame_no_ != number || index != next_index_ || frame_len_ != total
                 || now_ms - started_ms_ > kFrameTimeoutMs)
        {
            if (next_index_ > 0)
                resetFrame(true);
            return;
        }
        // 每片数据区 = 包尾到 offset；包固定长、遥测槽随 flags 变，所以各片的容量不一定
        // 相同，按顺序紧挨着拼。整帧长度以包头为准，末片补的零正好被截掉。
        const int take = std::min(packet.size() - offset, frame_len_ - frame_.size());
        if (take <= 0)
        {
            resetFrame(true);
            return;
        }
        frame_.append(packet.constData() + offset, take);
        next_index_ = index + 1;
        if (frame_.size() == frame_len_)
        {
            publishFrame();
            resetFrame(false);
        }
    }

    void CameraStream::publishFrame()
    {
        if (mode_ == 1)
        {
            if (!frame_.startsWith("\xff\xd8") || !frame_.endsWith("\xff\xd9"))
                return;
            QBuffer buffer(&frame_);
            buffer.open(QIODevice::ReadOnly);
            QImageReader reader(&buffer, "jpeg");
            reader.setAutoDetectImageFormat(false);
            if (reader.size() != QSize(256, 192))
                return;
            QImage image = reader.read();
            if (!image.isNull() && display_)
                display_(std::move(image));
            return;
        }

        const HevcSummary s = summarizeHevc(frame_);
        if (!s.annex_b)
        {
            wait_key_ = true;
            return;
        }
        if (wait_key_)
        {
            // x265 在关键帧上随帧重发 VPS/SPS/PPS；三样齐全的 IRAP 帧才能重新起解。
            if (!(s.vps && s.sps && s.pps && s.key))
                return;
            wait_key_ = false;
        }
        if (decoder_.state() == QProcess::NotRunning)
            startDecoder();
        if (decoder_.state() == QProcess::NotRunning)
        {
            wait_key_ = true;
            return;
        }
        if (decoder_.bytesToWrite() + pending_.size() + frame_.size() > kMaxQueuedBytes)
        {
            // 管线积压说明 ffmpeg 跟不上，丢掉积压帧并等下一个关键帧，否则后续 P 帧缺参考。
            stopDecoder();
            wait_key_ = true;
            return;
        }
        if (decoder_.state() == QProcess::Starting)
        {
            // 还没启动完就写 stdin 会被 QProcess 拒掉，所以先攒着，started 到了再写。
            pending_.append(frame_);
            expected_no_ = (frame_no_ + 1) & 0xff;
            return;
        }
        if (decoder_.write(frame_) < 0)
        {
            wait_key_ = true;
            return;
        }
        expected_no_ = (frame_no_ + 1) & 0xff;
    }

    void CameraStream::startDecoder()
    {
        const auto [width, height] = hevcSize(mode_);
        // 打包版(Mac 的 .app)把 ffmpeg 放在程序旁边,先找那里:从访达双击打开时 PATH 里没有 Homebrew。
        QString executable;
        if (QCoreApplication::instance())
            executable = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"), {QCoreApplication::applicationDirPath()});
        if (executable.isEmpty())
            executable = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
        if (executable.isEmpty())
            return;
        decoder_.setProgram(executable);
        // 不要加 -fflags nobuffer:实测它会让 D2 的 HEVC 解丢参考帧(30 帧只出 15 帧)。
        decoder_.setArguments({"-hide_banner", "-loglevel", "error", "-flags", "low_delay",
                               "-threads", "1", "-probesize", "32", "-analyzeduration", "0", "-f", "hevc", "-c:v", "hevc",
                               "-i", "pipe:0", "-vf", QStringLiteral("scale=%1:%2").arg(width).arg(height), "-threads", "1",
                               "-fps_mode", "passthrough", "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1"});
        raw_.clear();
        pending_.clear();
        decoder_.start();
    }

    void CameraStream::stopDecoder()
    {
        raw_.clear();
        pending_.clear();
        if (decoder_.state() == QProcess::NotRunning)
            return;
        stopping_ = true;
        decoder_.closeWriteChannel();
        if (!decoder_.waitForFinished(1000))
        {
            decoder_.terminate();
            if (!decoder_.waitForFinished(500))
            {
                decoder_.kill();
                decoder_.waitForFinished(1000);
            }
        }
        stopping_ = false;
    }

    void CameraStream::decoderOutput()
    {
        if (stopping_)
            return;
        const auto [width, height] = hevcSize(mode_);
        const qsizetype frame_bytes = qsizetype(width) * height * 3;
        while (decoder_.bytesAvailable() > 0)
        {
            raw_.append(decoder_.read(frame_bytes - raw_.size()));
            if (raw_.size() < frame_bytes)
                continue;
            QImage image(width, height, QImage::Format_RGB888);
            std::memcpy(image.bits(), raw_.constData(), size_t(frame_bytes));
            raw_.clear();
            if (display_)
                display_(std::move(image));
        }
    }
} // namespace rm_terminal
