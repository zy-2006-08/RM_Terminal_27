#pragma once

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QProcess>
#include <functional>

namespace rm_terminal
{
    // 重装 CustomByteBlock 的 113..299；主图传仍由 VideoReceiver 独立接收。
    class CameraFrame
    {
    public:
        QImage push(const QByteArray& block, qint64 now_ms);

    private:
        QByteArray jpeg_;
        quint16 id_ = 0;
        int size_ = 0;
        qint64 started_ = 0;
    };

    // D 本机模拟模式的相机流。只把整包交给 push()，包头的合法性由 camera_packet.h 的
    // cameraPayloadOffset() 判断。一帧收齐后 D1 当场解 JPEG，D2/D3/D5 异步交给 ffmpeg 解
    // HEVC（不阻塞调用线程），解出的图经 display 回调给出。丢片/断帧的残帧直接丢弃：
    // D1 下一张完整的图即可恢复，HEVC 要等下一个带 VPS/SPS/PPS 的关键帧，免得解出破图。
    class CameraStream final : public QObject
    {
    public:
        explicit CameraStream(std::function<void(QImage)> display, QObject* parent = nullptr);
        ~CameraStream() override;
        void push(const QByteArray& packet, qint64 now_ms);

    private:
        void resetFrame(bool wait_key);
        void publishFrame();
        void startDecoder();
        void stopDecoder();
        void decoderOutput();

        std::function<void(QImage)> display_;
        QProcess decoder_;
        QByteArray raw_;      // 解码器已吐出的半帧 rawvideo
        QByteArray pending_;  // ffmpeg 还在启动时先攒着，started 信号到了再写进 stdin
        QByteArray frame_;    // 正在重组的帧
        int mode_ = 0;        // D 模式编号，0 = 还没收到过
        int frame_no_ = -1;
        int next_index_ = 0;  // 0 = 当前没有在拼的帧
        int frame_len_ = 0;
        int expected_no_ = -1; // HEVC 下一帧首片应有的帧号(mod 256)；-1 = 还没基准/已断流
        qint64 started_ms_ = 0;
        bool wait_key_ = true;
        bool stopping_ = false;
    };
} // namespace rm_terminal
