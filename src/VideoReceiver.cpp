#include "VideoReceiver.h"

#include <QAbstractVideoBuffer>
#include <QQuickWindow>
#include <QThread>
#include <QUrl>
#include <QVideoFrame>
#include <QVideoFrameFormat>

#include <algorithm>
#include <chrono>
#include <memory>
#include <vector>

#include "stamp.hpp"

namespace {

qint64 steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A decoded picture that still lives in the decoder's buffer. Qt maps it when it uploads the
// planes to the GPU; the pixels are never copied on the way from the decoder to the renderer.
class SampleBuffer final : public QAbstractVideoBuffer {
public:
    SampleBuffer(GstSample* sample, const GstVideoInfo& info, const QVideoFrameFormat& format)
        : sample_(gst_sample_ref(sample)), info_(info), format_(format) {}

    ~SampleBuffer() override {
        if (mapped_) gst_video_frame_unmap(&frame_);
        gst_sample_unref(sample_);
    }

    MapData map(QVideoFrame::MapMode mode) override {
        MapData data;
        if (mode != QVideoFrame::ReadOnly) return data;  // the decoder may still use this picture as a reference
        if (!mapped_) {
            if (!gst_video_frame_map(&frame_, &info_, gst_sample_get_buffer(sample_), GST_MAP_READ)) return data;
            mapped_ = true;
        }
        data.planeCount = std::min<int>(static_cast<int>(GST_VIDEO_FRAME_N_PLANES(&frame_)), 4);
        for (int i = 0; i < data.planeCount; ++i) {
            data.data[i] = static_cast<uchar*>(GST_VIDEO_FRAME_PLANE_DATA(&frame_, i));
            data.bytesPerLine[i] = GST_VIDEO_FRAME_PLANE_STRIDE(&frame_, i);
            data.dataSize[i] = data.bytesPerLine[i] * static_cast<int>(GST_VIDEO_FRAME_COMP_HEIGHT(&frame_, i));
        }
        return data;
    }

    void unmap() override {
        if (!mapped_) return;
        gst_video_frame_unmap(&frame_);
        mapped_ = false;
    }

    QVideoFrameFormat format() const override { return format_; }

private:
    GstSample* sample_;
    GstVideoInfo info_;
    GstVideoFrame frame_;
    QVideoFrameFormat format_;
    bool mapped_ = false;
};

QVideoFrameFormat makeFormat(const GstVideoInfo& info) {
    const int width = GST_VIDEO_INFO_WIDTH(&info), height = GST_VIDEO_INFO_HEIGHT(&info);
    QVideoFrameFormat format(QSize(width, height), QVideoFrameFormat::Format_YUV420P);
    switch (info.colorimetry.matrix) {
        case GST_VIDEO_COLOR_MATRIX_BT709: format.setColorSpace(QVideoFrameFormat::ColorSpace_BT709); break;
        case GST_VIDEO_COLOR_MATRIX_BT601: format.setColorSpace(QVideoFrameFormat::ColorSpace_BT601); break;
        case GST_VIDEO_COLOR_MATRIX_BT2020: format.setColorSpace(QVideoFrameFormat::ColorSpace_BT2020); break;
        default: format.setColorSpace(height >= 720 ? QVideoFrameFormat::ColorSpace_BT709 : QVideoFrameFormat::ColorSpace_BT601); break;
    }
    format.setColorRange(info.colorimetry.range == GST_VIDEO_COLOR_RANGE_0_255 ? QVideoFrameFormat::ColorRange_Full
                                                                                : QVideoFrameFormat::ColorRange_Video);
    if (GST_VIDEO_INFO_FPS_N(&info) > 0 && GST_VIDEO_INFO_FPS_D(&info) > 0)
        format.setStreamFrameRate(static_cast<qreal>(GST_VIDEO_INFO_FPS_N(&info)) / GST_VIDEO_INFO_FPS_D(&info));
    return format;
}

// The first element in a (nested) bin that was made by the named factory, with a reference, or null.
GstElement* findByFactory(GstElement* bin, const char* factoryName) {
    GstElement* found = nullptr;
    GstIterator* it = gst_bin_iterate_recurse(GST_BIN(bin));
    GValue item = G_VALUE_INIT;
    bool done = false;
    while (!done) {
        switch (gst_iterator_next(it, &item)) {
            case GST_ITERATOR_OK: {
                auto* element = GST_ELEMENT(g_value_get_object(&item));
                GstElementFactory* factory = gst_element_get_factory(element);
                if (factory != nullptr && g_strcmp0(GST_OBJECT_NAME(factory), factoryName) == 0) {
                    found = GST_ELEMENT(gst_object_ref(element));
                    done = true;
                }
                g_value_reset(&item);
                break;
            }
            case GST_ITERATOR_RESYNC: gst_iterator_resync(it); break;
            default: done = true; break;
        }
    }
    g_value_unset(&item);
    gst_iterator_free(it);
    return found;
}

std::uint64_t packStamp(const stamp::Stamp& s) {
    return (std::uint64_t{1} << 63) | (static_cast<std::uint64_t>(s.sequence) << 32) | s.time_100us;
}

double median(std::vector<float> values) {
    if (values.empty()) return 0.0;
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    return static_cast<double>(*middle);
}

}  // namespace

VideoReceiver::VideoReceiver(QObject* parent) : QObject(parent) {
    gst_video_info_init(&videoInfo_);
    timer_.setInterval(200);
    connect(&timer_, &QTimer::timeout, this, &VideoReceiver::tick);
}

VideoReceiver::~VideoReceiver() {
    if (window_) disconnect(window_, nullptr, this, nullptr);
    teardown();
}

// ---- configuration -----------------------------------------------------------------------------

void VideoReceiver::setUri(const QString& uri) {
    const QString trimmed = uri.trimmed();
    if (trimmed == uri_) return;
    uri_ = trimmed;
    emit configChanged();
    restartIfRunning();
}

void VideoReceiver::setLowLatency(bool on) {
    if (on == lowLatency_) return;
    lowLatency_ = on;
    emit configChanged();
    restartIfRunning();
}

void VideoReceiver::setJitterMs(int ms) {
    ms = std::clamp(ms, 0, 2000);
    if (ms == jitterMs_) return;
    jitterMs_ = ms;
    emit configChanged();
    if (lowLatency_) restartIfRunning();
}

void VideoReceiver::setPaced(bool on) {
    if (on == paced_) return;
    paced_ = on;
    emit configChanged();
    if (lowLatency_) restartIfRunning();
}

void VideoReceiver::setDecoder(const QString& description) {
    const QString trimmed = description.trimmed();
    if (trimmed == decoder_) return;
    decoder_ = trimmed;
    emit configChanged();
    restartIfRunning();
}

void VideoReceiver::setDropOnLatency(bool on) {
    if (on == dropOnLatency_) return;
    dropOnLatency_ = on;
    if (lowLatency_) restartIfRunning();
}

void VideoReceiver::restartIfRunning() {
    if (running()) start();
}

void VideoReceiver::setVideoSink(QVideoSink* sink) {
    if (sinkProperty_ == sink) return;
    if (sinkProperty_) disconnect(sinkProperty_, nullptr, this, nullptr);
    sinkProperty_ = sink;
    {
        QMutexLocker lock(&sinkMutex_);
        sink_ = sink;
    }
    if (sink != nullptr) {
        // Second line of defence. The application stops the receiver before the scene is destroyed
        // (see main.cpp); this covers a sink that goes away on its own while video is flowing.
        connect(sink, &QObject::destroyed, this, [this] {
            QMutexLocker lock(&sinkMutex_);
            sink_ = nullptr;
        }, Qt::DirectConnection);
    }
    emit videoSinkChanged();
}

QString VideoReceiver::describePipeline(const QString& uri, bool lowLatency, int jitterMs, bool paced, const QString& decoderOverride,
                                        QString* error, bool dropOnLatency) {
    const QUrl url(uri);
    const QString scheme = url.scheme().toLower();

    // Depacketise, decode, deliver.
    //
    //   queue ... leaky=downstream     A bounded backlog of compressed frames in front of the decoder,
    //                                  on its own thread. After a stall the decoder works through it
    //                                  several times faster than real time and nothing is damaged. If
    //                                  the machine cannot keep up at all, the backlog stops growing at
    //                                  half a second: the oldest frames are thrown away, the picture
    //                                  is damaged until the next key frame, and the delay stays
    //                                  bounded instead of growing for as long as the stream lasts.
    //   avdec_h264 thread-type=slice   Slice threads decode one picture on several cores and add no
    //                                  delay. Frame threads decode several pictures at once and hold
    //                                  back one picture per thread. (gst-libav already picks slice
    //                                  threads when it detects a live source; this does not depend on
    //                                  the detection.)
    //   appsink sync=false             "Immediate": deliver a picture the moment it is decoded.
    //   appsink sync=true              "Paced": a picture waits for its presentation time, which is
    //                                  its arrival time plus the latency the elements declare: an even
    //                                  cadence at the price of a constant delay. processing-deadline
    //                                  is the sink's own contribution to that delay (20 ms by default).
    //   max-buffers=1 drop=true        If the application ever falls behind, drop; never queue.
    const int threads = std::clamp(QThread::idealThreadCount(), 1, 4);
    const QString sink = !lowLatency ? QStringLiteral("appsink name=sink")
                         : paced     ? QStringLiteral("appsink name=sink sync=true processing-deadline=0 max-buffers=1 drop=true")
                                     : QStringLiteral("appsink name=sink sync=false max-buffers=1 drop=true");
    const QString decoder = !decoderOverride.isEmpty() ? decoderOverride
                            : lowLatency               ? QStringLiteral("avdec_h264 name=dec thread-type=slice max-threads=%1").arg(threads)
                                                       : QStringLiteral("avdec_h264 name=dec");
    // In paced mode decoded frames wait at the sink on purpose, so the backlog must be allowed to
    // hold that much more.
    const qint64 backlogNs = (kBacklogMs + (paced ? jitterMs : 0)) * Q_INT64_C(1000000);
    const QString backlog = lowLatency ? QStringLiteral("queue name=backlog max-size-buffers=0 max-size-bytes=0 max-size-time=%1 leaky=downstream ! ").arg(backlogNs)
                                       : QString();
    const QString decode = QStringLiteral("rtph264depay name=depay ! h264parse ! ") + backlog + decoder +
                           QStringLiteral(" ! videoconvert ! video/x-raw,format=I420 ! ") + sink;

    // The jitter buffer puts packets back in order. `latency` is how long it waits for a packet that
    // is missing before it gives up on it, and it is the latency it declares to the pipeline. Packets
    // that arrive in order pass straight through, so in immediate mode the wait is paid only when the
    // link misbehaves; in paced mode it is added to every frame. GStreamer's default is 200 ms
    // (2000 ms inside rtspsrc).
    //
    // Its drop-on-latency option is deliberately not used. It bounds the delay by discarding the
    // oldest packets whenever the buffer holds more than `latency` of stream, which is what a burst
    // of packets after a stall looks like: the stall has already happened, and now the picture is
    // damaged as well (measured in docs/latency.md, "Recovery after a stall"). The backlog queue
    // above bounds the delay without touching the stream in the normal case. The option can be
    // switched on for that comparison and for nothing else.
    QString jitterOptions = lowLatency ? QStringLiteral(" latency=%1").arg(jitterMs) : QString();
    if (lowLatency && dropOnLatency) jitterOptions += QStringLiteral(" drop-on-latency=true");

    if (scheme == QLatin1String("udp")) {
        QString source = QStringLiteral("udpsrc port=%1").arg(url.port(5600));
        const QString host = url.host();
        if (!host.isEmpty() && host != QLatin1String("0.0.0.0")) source += QStringLiteral(" address=%1").arg(host);  // an interface or a multicast group
        source += QStringLiteral(" caps=\"application/x-rtp,media=video,clock-rate=90000,encoding-name=H264\"");
        return source + QStringLiteral(" ! rtpjitterbuffer name=jb") + jitterOptions + QStringLiteral(" ! ") + decode;
    }
    if (scheme == QLatin1String("rtsp") || scheme == QLatin1String("rtsps")) {
        if (uri.contains(QLatin1Char('"')) || uri.contains(QLatin1Char(' '))) {
            if (error != nullptr) *error = QStringLiteral("The address contains characters that are not allowed");
            return {};
        }
        // rtspsrc has its own jitter buffer and forwards these settings to it.
        return QStringLiteral("rtspsrc name=src location=\"%1\"").arg(uri) + jitterOptions + QStringLiteral(" ! ") + decode;
    }
    if (error != nullptr) *error = QStringLiteral("Use udp://0.0.0.0:5600 or rtsp://host:port/path");
    return {};
}

// ---- life cycle --------------------------------------------------------------------------------

void VideoReceiver::start() {
    teardown();
    retryPending_ = false;
    fps_ = bitrateKbps_ = 0.0;
    lastTickNs_ = 0;
    stalledSinceMs_ = 0;

    QString error;
    const QString description = describePipeline(uri_, lowLatency_, jitterMs_, paced_, decoder_, &error, dropOnLatency_);
    if (description.isEmpty()) {
        pipelineText_.clear();
        timer_.stop();
        setStatus(Failed, error);
        return;
    }
    pipelineText_ = description;
    isRtsp_ = uri_.startsWith(QLatin1String("rtsp"), Qt::CaseInsensitive);

    GError* gerror = nullptr;
    pipeline_ = gst_parse_launch(description.toUtf8().constData(), &gerror);
    if (gerror != nullptr || pipeline_ == nullptr) {
        // Typically a missing plugin: avdec_h264 comes from gst-libav.
        const QString message = gerror != nullptr ? QString::fromUtf8(gerror->message) : QStringLiteral("unknown error");
        g_clear_error(&gerror);
        if (pipeline_ != nullptr) {
            gst_object_unref(pipeline_);
            pipeline_ = nullptr;
        }
        timer_.stop();
        setStatus(Failed, QStringLiteral("GStreamer cannot build the pipeline: %1").arg(message));
        return;
    }

    GstElement* sink = gst_bin_get_by_name(GST_BIN(pipeline_), "sink");
    GstAppSinkCallbacks callbacks = {};
    callbacks.new_sample = &VideoReceiver::on_sample;
    gst_app_sink_set_callbacks(GST_APP_SINK(sink), &callbacks, this, nullptr);
    gst_object_unref(sink);

    if (GstElement* depay = gst_bin_get_by_name(GST_BIN(pipeline_), "depay")) {
        GstPad* pad = gst_element_get_static_pad(depay, "sink");
        gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST),
                          &VideoReceiver::on_packet, this, nullptr);
        gst_object_unref(pad);
        gst_object_unref(depay);
    }
    jitterBuffer_ = gst_bin_get_by_name(GST_BIN(pipeline_), "jb");  // inside rtspsrc it is created later: see tick()

    resetStats();
    timer_.start();
    setStatus(Waiting, isRtsp_ ? QStringLiteral("Connecting to %1").arg(uri_)
                               : QStringLiteral("Waiting for video on UDP port %1").arg(QUrl(uri_).port(5600)));
    if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        pollBus();  // reports the reason, e.g. the port is in use
        if (pipeline_ != nullptr) fail(QStringLiteral("The pipeline could not start"));
    }
}

void VideoReceiver::stop() {
    retryPending_ = false;
    teardown();
    timer_.stop();
    if (sinkProperty_) sinkProperty_->setVideoFrame(QVideoFrame());
    fps_ = bitrateKbps_ = 0.0;
    setStatus(Stopped, QStringLiteral("Stopped"));
    emit statsChanged();
}

void VideoReceiver::teardown() {
    if (pipeline_ == nullptr) return;
    // Going to NULL joins the streaming threads: after this line no callback is running or will run.
    gst_element_set_state(pipeline_, GST_STATE_NULL);
    if (jitterBuffer_ != nullptr) gst_object_unref(jitterBuffer_);
    jitterBuffer_ = nullptr;
    gst_object_unref(pipeline_);
    pipeline_ = nullptr;
    gst_caps_replace(&seenCaps_, nullptr);
    infoValid_ = false;
    lastFrameNs_.store(0);
    handed_.store(0);
}

void VideoReceiver::fail(const QString& message) {
    teardown();
    // A camera that reboots, a link that drops, a port that is still held by another program: all
    // of these fix themselves. Keep trying.
    retryPending_ = true;
    retryAtMs_ = steadyNs() / 1'000'000 + 2000;
    fps_ = bitrateKbps_ = 0.0;
    setStatus(Failed, message + QStringLiteral(" (retrying)"));
    emit statsChanged();
}

void VideoReceiver::setStatus(Status status, const QString& text) {
    if (status == status_ && text == statusText_) return;
    status_ = status;
    statusText_ = text;
    emit statusChanged();
}

void VideoReceiver::resetStats() {
    QMutexLocker lock(&statsMutex_);
    latency_.reset();
    display_.reset();
    stampedCount_ = missingCount_ = damagedCount_ = 0;
    unstampedSinceStamp_ = 0;
    haveSequence_ = false;
    baseFrames_ = frameCount_.load();
    baseBytes_ = byteCount_.load();
    baseLost_ = lostPackets_;
    baseNs_ = steadyNs();
}

void VideoReceiver::attachWindow(QQuickWindow* window) {
    if (window_) disconnect(window_, nullptr, this, nullptr);
    window_ = window;
    if (window == nullptr) return;
    // Both signals are emitted on the render thread. Which frame is about to be drawn is noted before
    // the scene is synchronised (if a newer one slips in, the figure errs on the high side), and the
    // clock is read after the buffers were swapped.
    connect(window, &QQuickWindow::beforeSynchronizing, this, [this] { pendingPresent_ = handed_.load(std::memory_order_relaxed); },
            Qt::DirectConnection);
    connect(window, &QQuickWindow::frameSwapped, this, [this] {
        const std::uint64_t pending = pendingPresent_;
        if (pending == 0 || pending == presented_) return;
        presented_ = pending;
        const double ms = stamp::elapsed_ms(static_cast<std::uint32_t>(pending), stamp::now_100us());
        QMutexLocker lock(&statsMutex_);
        display_.add(ms);
    }, Qt::DirectConnection);
}

// ---- streaming threads -------------------------------------------------------------------------

GstFlowReturn VideoReceiver::on_sample(GstAppSink* sink, gpointer self) {
    GstSample* sample = gst_app_sink_pull_sample(sink);
    if (sample == nullptr) return GST_FLOW_OK;
    static_cast<VideoReceiver*>(self)->handleSample(sample);
    gst_sample_unref(sample);
    return GST_FLOW_OK;
}

GstPadProbeReturn VideoReceiver::on_packet(GstPad*, GstPadProbeInfo* info, gpointer self) {
    gsize bytes = 0;
    if ((GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST) != 0) {
        if (GstBufferList* list = GST_PAD_PROBE_INFO_BUFFER_LIST(info)) bytes = gst_buffer_list_calculate_size(list);
    } else if (GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info)) {
        bytes = gst_buffer_get_size(buffer);
    }
    static_cast<VideoReceiver*>(self)->byteCount_.fetch_add(bytes, std::memory_order_relaxed);
    return GST_PAD_PROBE_OK;
}

void VideoReceiver::handleSample(GstSample* sample) {
    GstBuffer* buffer = gst_sample_get_buffer(sample);
    GstCaps* caps = gst_sample_get_caps(sample);
    if (buffer == nullptr || caps == nullptr) return;

    // The same caps object travels with every sample until the format changes.
    if (caps != seenCaps_) {
        gst_caps_replace(&seenCaps_, caps);
        infoValid_ = gst_video_info_from_caps(&videoInfo_, caps) && GST_VIDEO_INFO_FORMAT(&videoInfo_) == GST_VIDEO_FORMAT_I420;
        if (infoValid_) frameFormat_ = makeFormat(videoInfo_);
    }
    if (!infoValid_) return;
    const int width = GST_VIDEO_INFO_WIDTH(&videoInfo_), height = GST_VIDEO_INFO_HEIGHT(&videoInfo_);

    // Read the timestamp out of the decoded pixels.
    const std::uint32_t now = stamp::now_100us();
    stamp::Stamp mark;
    bool stamped = false, fresh = false;
    GstVideoFrame frame;
    if (gst_video_frame_map(&frame, &videoInfo_, buffer, GST_MAP_READ)) {
        stamped = stamp::decode(static_cast<const std::uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0)),
                                GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0), width, height, mark);
        gst_video_frame_unmap(&frame);
    }

    {
        QMutexLocker lock(&statsMutex_);
        width_ = width;
        height_ = height;
        // A stamp is a measurement only if it is believable and new.
        //   Believable: at most a minute old and not from the future (beyond what two
        //   NTP-disciplined clocks can disagree by). Anything else means the two ends do not share
        //   a clock, and a number would be worse than no number.
        //   New: when a slice is lost the decoder conceals it by repeating the previous picture
        //   there, old timestamp included. A stamp that reads correctly but is not newer than the
        //   last one is a sign of damage.
        const double age = stamped ? stamp::elapsed_ms(mark.time_100us, now) : 0.0;
        const bool believable = stamped && age > -kClockToleranceMs && age < kMaxAgeMs;
        fresh = believable && (!haveSequence_ || static_cast<std::int32_t>(mark.time_100us - lastStampTime_) > 0);
        if (fresh) {
            ++stampedCount_;
            latency_.add(age);
            // Frames that never arrived: the sender numbers its frames, so between two fresh stamps
            // the numbers say how many frames were sent and the counter says how many came.
            const auto step = static_cast<std::uint16_t>(mark.sequence - lastSequence_);
            if (haveSequence_ && step < 3000) {
                const std::uint64_t arrived = 1 + unstampedSinceStamp_;
                if (step > arrived) missingCount_ += step - arrived;
            }  // otherwise: the first stamp, or the sender was restarted
            haveSequence_ = true;
            lastSequence_ = mark.sequence;
            lastStampTime_ = mark.time_100us;
            unstampedSinceStamp_ = 0;
        } else {
            // Delivered, but the corner that holds the stamp is unreadable or stale.
            ++unstampedSinceStamp_;
            if (stampedCount_ >= kStampsToTrust) ++damagedCount_;
        }
    }
    frameCount_.fetch_add(1, std::memory_order_relaxed);
    lastFrameNs_.store(steadyNs(), std::memory_order_relaxed);

    QMutexLocker lock(&sinkMutex_);
    if (sink_ == nullptr) return;
    QVideoFrame videoFrame(std::make_unique<SampleBuffer>(sample, videoInfo_, frameFormat_));
    if (GST_BUFFER_PTS_IS_VALID(buffer)) videoFrame.setStartTime(static_cast<qint64>(GST_BUFFER_PTS(buffer) / 1000));
    handed_.store(fresh ? packStamp(mark) : 0, std::memory_order_relaxed);
    sink_->setVideoFrame(videoFrame);
}

// ---- GUI thread, five times a second -----------------------------------------------------------

void VideoReceiver::pollBus() {
    if (pipeline_ == nullptr) return;
    GstBus* bus = gst_element_get_bus(pipeline_);
    QString error;
    bool ended = false;
    while (GstMessage* message = gst_bus_pop_filtered(bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))) {
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
            GError* e = nullptr;
            gst_message_parse_error(message, &e, nullptr);
            if (error.isEmpty() && e != nullptr) {
                // GStreamer's text for an unreachable server is "Could not open resource for
                // reading and writing": say what it means here.
                const bool unreachable = isRtsp_ && e->domain == GST_RESOURCE_ERROR;
                error = unreachable ? QStringLiteral("Cannot connect to %1").arg(uri_) : QString::fromUtf8(e->message);
            }
            g_clear_error(&e);
        } else {
            ended = true;
        }
        gst_message_unref(message);
    }
    gst_object_unref(bus);
    if (!error.isEmpty()) fail(error);
    else if (ended) fail(QStringLiteral("The stream ended"));
}

void VideoReceiver::tick() {
    const qint64 now = steadyNs();
    if (retryPending_) {
        if (now / 1'000'000 >= retryAtMs_) start();
        return;
    }
    pollBus();
    if (pipeline_ == nullptr) return;

    // Rates.
    const std::uint64_t frames = frameCount_.load(std::memory_order_relaxed);
    const std::uint64_t bytes = byteCount_.load(std::memory_order_relaxed);
    const bool receiving = bytes != lastTickBytes_;
    if (lastTickNs_ != 0 && now > lastTickNs_) {
        const double dt = static_cast<double>(now - lastTickNs_) / 1e9;
        const double fps = static_cast<double>(frames - lastTickFrames_) / dt;
        const double kbps = static_cast<double>(bytes - lastTickBytes_) * 8.0 / 1000.0 / dt;
        fps_ = fps_ <= 0.0 ? fps : fps_ + 0.3 * (fps - fps_);
        bitrateKbps_ = bitrateKbps_ <= 0.0 ? kbps : bitrateKbps_ + 0.3 * (kbps - bitrateKbps_);
    }
    lastTickNs_ = now;
    lastTickFrames_ = frames;
    lastTickBytes_ = bytes;

    // Packets the jitter buffer gave up waiting for.
    if (jitterBuffer_ == nullptr) jitterBuffer_ = findByFactory(pipeline_, "rtpjitterbuffer");
    std::uint64_t lost = 0;
    if (jitterBuffer_ != nullptr) {
        GstStructure* stats = nullptr;
        g_object_get(jitterBuffer_, "stats", &stats, nullptr);
        if (stats != nullptr) {
            guint64 value = 0;
            if (gst_structure_get_uint64(stats, "num-lost", &value)) lost = value;
            gst_structure_free(stats);
        }
    }

    std::vector<float> recent;
    std::uint64_t stampedCount = 0, baseFrames = 0;
    {
        QMutexLocker lock(&statsMutex_);
        if (lost < lostPackets_) baseLost_ = 0;  // a new pipeline starts counting from zero
        lostPackets_ = lost;
        recent = latency_.recent();
        stampedCount = stampedCount_;
        latencyP95_ = latency_.percentile(0.95);
        latencyMax_ = latency_.max();
        displayMs_ = display_.percentile(0.5);
        missingShown_ = missingCount_;
        damagedShown_ = damagedCount_;
        lostShown_ = lostPackets_ - std::min(baseLost_, lostPackets_);
        baseFrames = baseFrames_;
        resolution_ = QSize(width_, height_);
    }
    framesShown_ = frames - baseFrames;
    stamped_ = stampedCount >= kStampsToTrust;
    history_.clear();
    history_.reserve(static_cast<qsizetype>(recent.size()));
    for (const float v : recent) history_.append(static_cast<qreal>(v));
    // The headline figure follows the last second or so.
    const std::size_t window = static_cast<std::size_t>(std::clamp(fps_, 10.0, 120.0));
    if (recent.size() > window) recent.erase(recent.begin(), recent.end() - static_cast<std::ptrdiff_t>(window));
    latencyMs_ = median(std::move(recent));

    // Status.
    const qint64 lastFrame = lastFrameNs_.load(std::memory_order_relaxed);
    const qint64 nowMs = now / 1'000'000;
    if (lastFrame != 0 && now - lastFrame < 1'000'000'000) {
        stalledSinceMs_ = 0;
        setStatus(Live, QStringLiteral("Live"));
    } else {
        fps_ = 0.0;
        if (stalledSinceMs_ == 0) stalledSinceMs_ = nowMs;
        const qint64 stalledFor = nowMs - stalledSinceMs_;
        if (status_ == Live || status_ == NoSignal) {
            setStatus(NoSignal, receiving ? QStringLiteral("Receiving data, but no picture can be decoded")
                                : isRtsp_   ? QStringLiteral("Nothing is arriving from %1").arg(QUrl(uri_).host())
                                            : QStringLiteral("Nothing is arriving on UDP port %1").arg(QUrl(uri_).port(5600)));
            // Packets keep coming but nothing has been decoded for three seconds: the sender was
            // restarted or changed its format mid-stream. A fresh pipeline recovers from anything.
            if (receiving && stalledFor > 3000) {
                start();
                return;
            }
        } else if (status_ == Waiting && !isRtsp_) {
            const int port = QUrl(uri_).port(5600);
            setStatus(Waiting, receiving ? (stalledFor > 5000 ? QStringLiteral("Receiving data on port %1 but cannot decode it (expecting RTP/H.264)").arg(port)
                                                              : QStringLiteral("Receiving data, waiting for a key frame"))
                                         : QStringLiteral("Waiting for video on UDP port %1").arg(port));
        }
    }
    emit statsChanged();
}

VideoReceiver::Report VideoReceiver::report() const {
    Report r;
    QMutexLocker lock(&statsMutex_);
    r.frames = frameCount_.load() - baseFrames_;
    r.bytes = byteCount_.load() - baseBytes_;
    r.seconds = static_cast<double>(steadyNs() - baseNs_) / 1e9;
    r.stamped = stampedCount_;
    r.missing = missingCount_;
    r.damaged = damagedCount_;
    r.lost_packets = lostPackets_ - std::min(baseLost_, lostPackets_);
    r.min = latency_.min();
    r.p50 = latency_.percentile(0.50);
    r.p95 = latency_.percentile(0.95);
    r.p99 = latency_.percentile(0.99);
    r.max = latency_.max();
    r.mean = latency_.mean();
    r.display_p50 = display_.percentile(0.50);
    r.display_p95 = display_.percentile(0.95);
    r.displayed = display_.count();
    r.width = width_;
    r.height = height_;
    return r;
}

std::vector<float> VideoReceiver::recentLatencies() const {
    QMutexLocker lock(&statsMutex_);
    return latency_.recent();
}
