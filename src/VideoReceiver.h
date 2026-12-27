#pragma once
// VideoReceiver: receives RTP/H.264 over UDP or RTSP with GStreamer, decodes it, and hands every
// decoded picture to Qt Quick without copying it and without queueing it.
//
// Threads
//   GStreamer streaming threads   network, jitter buffer, depacketiser, decoder. The decoder's
//                                 thread ends in on_sample(): read the timestamp painted into the
//                                 picture, wrap the decoder's buffer in a QVideoFrame, give it to
//                                 the QVideoSink. Nothing in this path waits for the GUI.
//   Qt render thread              draws the most recent frame. If two frames arrive between two
//                                 display refreshes the older one is never drawn: "latest wins",
//                                 so delay cannot accumulate.
//   GUI thread                    five times a second: read counters, poll the pipeline's bus,
//                                 decide the status, restart a dead pipeline.
//
// Shared state is three things: counters (atomics), the latency histograms (one mutex with short
// critical sections: a few additions per frame on the streaming thread, one pass over a histogram
// five times a second on the GUI thread) and the sink pointer (one mutex, so a sink can be
// destroyed safely while frames are flowing).

#include <QList>
#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QSize>
#include <QString>
#include <QTimer>
#include <QVideoFrameFormat>
#include <QVideoSink>
#include <QtQml/qqmlregistration.h>

#include <atomic>
#include <cstdint>
#include <vector>

#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "latency_stats.hpp"

class QQuickWindow;

class VideoReceiver : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QString uri READ uri WRITE setUri NOTIFY configChanged)
    Q_PROPERTY(bool lowLatency READ lowLatency WRITE setLowLatency NOTIFY configChanged)
    Q_PROPERTY(int jitterMs READ jitterMs WRITE setJitterMs NOTIFY configChanged)
    Q_PROPERTY(bool paced READ paced WRITE setPaced NOTIFY configChanged)
    Q_PROPERTY(QString decoder READ decoder WRITE setDecoder NOTIFY configChanged)
    Q_PROPERTY(QVideoSink* videoSink READ videoSink WRITE setVideoSink NOTIFY videoSinkChanged)

    Q_PROPERTY(Status status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)
    Q_PROPERTY(QString pipelineText READ pipelineText NOTIFY statusChanged)
    Q_PROPERTY(bool running READ running NOTIFY statusChanged)

    // Refreshed five times a second.
    Q_PROPERTY(QSize resolution READ resolution NOTIFY statsChanged)
    Q_PROPERTY(double fps READ fps NOTIFY statsChanged)
    Q_PROPERTY(double bitrateKbps READ bitrateKbps NOTIFY statsChanged)
    Q_PROPERTY(bool stamped READ stamped NOTIFY statsChanged)          ///< the stream carries timestamps
    Q_PROPERTY(double latencyMs READ latencyMs NOTIFY statsChanged)    ///< median of the last second
    Q_PROPERTY(double latencyP95 READ latencyP95 NOTIFY statsChanged)  ///< since the last reset
    Q_PROPERTY(double latencyMax READ latencyMax NOTIFY statsChanged)
    Q_PROPERTY(double displayMs READ displayMs NOTIFY statsChanged)    ///< median, timestamp to buffer swap
    Q_PROPERTY(qulonglong frames READ frames NOTIFY statsChanged)
    Q_PROPERTY(qulonglong missingFrames READ missingFrames NOTIFY statsChanged)   ///< sent but never decoded
    Q_PROPERTY(qulonglong damagedFrames READ damagedFrames NOTIFY statsChanged)   ///< decoded, timestamp unreadable or stale
    Q_PROPERTY(qulonglong lostPackets READ lostPackets NOTIFY statsChanged)
    Q_PROPERTY(QList<qreal> latencyHistory READ latencyHistory NOTIFY statsChanged)

public:
    enum Status { Stopped, Waiting, Live, NoSignal, Failed };
    Q_ENUM(Status)

    /// The most compressed video that may wait in front of the decoder before the oldest is dropped.
    static constexpr int kBacklogMs = 500;

    /// A stream counts as carrying timestamps once this many have been read.
    static constexpr std::uint64_t kStampsToTrust = 3;
    /// A stamp from more than this far in the future, or older than kMaxAgeMs, is not a measurement.
    static constexpr double kClockToleranceMs = 50.0;
    static constexpr double kMaxAgeMs = 60000.0;

    /// Everything measured since the last reset.
    struct Report {
        std::uint64_t frames = 0, stamped = 0, missing = 0, damaged = 0, bytes = 0, lost_packets = 0;
        double seconds = 0.0;
        double min = 0.0, p50 = 0.0, p95 = 0.0, p99 = 0.0, max = 0.0, mean = 0.0;
        double display_p50 = 0.0, display_p95 = 0.0;
        std::uint64_t displayed = 0;
        int width = 0, height = 0;
    };

    explicit VideoReceiver(QObject* parent = nullptr);
    ~VideoReceiver() override;

    QString uri() const { return uri_; }
    void setUri(const QString& uri);
    bool lowLatency() const { return lowLatency_; }
    void setLowLatency(bool on);
    int jitterMs() const { return jitterMs_; }
    void setJitterMs(int ms);
    bool paced() const { return paced_; }
    void setPaced(bool on);
    /// A GStreamer element description that replaces the built-in software decoder, for example
    /// "vah264dec" or "avdec_h264 thread-type=frame max-threads=4". Empty: the built-in choice.
    QString decoder() const { return decoder_; }
    void setDecoder(const QString& description);
    /// For the comparison in docs/latency.md only: also sets `drop-on-latency` on the jitter buffer.
    void setDropOnLatency(bool on);
    QVideoSink* videoSink() const { return sinkProperty_; }
    void setVideoSink(QVideoSink* sink);

    Status status() const { return status_; }
    QString statusText() const { return statusText_; }
    QString pipelineText() const { return pipelineText_; }
    bool running() const { return pipeline_ != nullptr || retryPending_; }

    QSize resolution() const { return resolution_; }
    double fps() const { return fps_; }
    double bitrateKbps() const { return bitrateKbps_; }
    bool stamped() const { return stamped_; }
    double latencyMs() const { return latencyMs_; }
    double latencyP95() const { return latencyP95_; }
    double latencyMax() const { return latencyMax_; }
    double displayMs() const { return displayMs_; }
    qulonglong frames() const { return framesShown_; }
    qulonglong missingFrames() const { return missingShown_; }
    qulonglong damagedFrames() const { return damagedShown_; }
    qulonglong lostPackets() const { return lostShown_; }
    QList<qreal> latencyHistory() const { return history_; }

    Q_INVOKABLE void start();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void resetStats();

    /// Measures up to the buffer swap of this window, not only up to the decoder.
    void attachWindow(QQuickWindow* window);

    Report report() const;
    std::vector<float> recentLatencies() const;  ///< the last few seconds, one value per frame, oldest first

    /// The pipeline description for a URI and a set of options ("" if the URI is not understood).
    static QString describePipeline(const QString& uri, bool lowLatency, int jitterMs, bool paced, const QString& decoder = {},
                                    QString* error = nullptr, bool dropOnLatency = false);

signals:
    void configChanged();
    void videoSinkChanged();
    void statusChanged();
    void statsChanged();

private:
    static GstFlowReturn on_sample(GstAppSink* sink, gpointer self);
    static GstPadProbeReturn on_packet(GstPad* pad, GstPadProbeInfo* info, gpointer self);
    void handleSample(GstSample* sample);  // streaming thread

    void tick();  // GUI thread, 5 Hz
    void pollBus();
    void teardown();
    void fail(const QString& message);
    void setStatus(Status status, const QString& text);
    void restartIfRunning();

    // Configuration (GUI thread).
    QString uri_ = QStringLiteral("udp://0.0.0.0:5600");
    bool lowLatency_ = true;
    int jitterMs_ = 20;
    bool paced_ = false;
    bool dropOnLatency_ = false;
    QString decoder_;
    QPointer<QVideoSink> sinkProperty_;

    // Pipeline (GUI thread).
    GstElement* pipeline_ = nullptr;
    GstElement* jitterBuffer_ = nullptr;
    QTimer timer_;
    bool retryPending_ = false;
    qint64 retryAtMs_ = 0;
    bool isRtsp_ = false;

    // Status and published statistics (GUI thread).
    Status status_ = Stopped;
    QString statusText_ = QStringLiteral("Stopped");
    QString pipelineText_;
    QSize resolution_;
    double fps_ = 0.0, bitrateKbps_ = 0.0, latencyMs_ = 0.0, latencyP95_ = 0.0, latencyMax_ = 0.0, displayMs_ = 0.0;
    bool stamped_ = false;
    qulonglong framesShown_ = 0, missingShown_ = 0, damagedShown_ = 0, lostShown_ = 0;
    QList<qreal> history_;
    qint64 lastTickNs_ = 0;
    std::uint64_t lastTickFrames_ = 0, lastTickBytes_ = 0;
    qint64 stalledSinceMs_ = 0;

    // Written by the streaming threads.
    std::atomic<std::uint64_t> frameCount_{0};
    std::atomic<std::uint64_t> byteCount_{0};
    std::atomic<qint64> lastFrameNs_{0};
    std::atomic<std::uint64_t> handed_{0};  ///< timestamp and sequence of the frame most recently given to the sink

    mutable QMutex statsMutex_;  // guards the block below
    LatencyStats latency_;
    LatencyStats display_;
    std::uint64_t stampedCount_ = 0, missingCount_ = 0, damagedCount_ = 0, unstampedSinceStamp_ = 0;
    std::uint32_t lastStampTime_ = 0;
    std::uint64_t baseFrames_ = 0, baseBytes_ = 0, baseLost_ = 0;
    qint64 baseNs_ = 0;
    bool haveSequence_ = false;
    std::uint16_t lastSequence_ = 0;
    int width_ = 0, height_ = 0;
    std::uint64_t lostPackets_ = 0;

    QMutex sinkMutex_;  // guards sink_
    QVideoSink* sink_ = nullptr;

    // Streaming thread only.
    GstCaps* seenCaps_ = nullptr;
    GstVideoInfo videoInfo_;
    QVideoFrameFormat frameFormat_;
    bool infoValid_ = false;

    // Render thread only.
    std::uint64_t pendingPresent_ = 0, presented_ = 0;
    QPointer<QQuickWindow> window_;
};
