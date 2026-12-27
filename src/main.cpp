// video-viewer: a low-latency RTP/H.264 viewer (UDP or RTSP) that measures its own latency.
//
//   video-viewer                                  listen on udp://0.0.0.0:5600
//   video-viewer --uri rtsp://192.168.1.10:8554/live
//   video-viewer --jitter 50                      how long to wait for late packets, in milliseconds (default 20)
//   video-viewer --paced                          show frames at an even cadence, `jitter` ms behind
//   video-viewer --default-pipeline               GStreamer's default settings, for comparison
//   video-viewer --bench 20 [--json]              no window: measure for 20 s and print a report
//   video-viewer --bench 20 --window              the same with the window, so display time is included
//
// For automated captures: --size WxH, --screenshot FILE@SECONDS[,...], --quit-after SECONDS.

#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTimer>

#include <cstdio>
#include <cstring>
#include <memory>

#include <gst/gst.h>

#include "VideoReceiver.h"

namespace {

bool hasFlag(int argc, char** argv, const char* flag) {
    const std::size_t n = std::strlen(flag);
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], flag, n) == 0 && (argv[i][n] == '\0' || argv[i][n] == '=')) return true;
    }
    return false;
}

// Waits for video, lets it settle, measures for a fixed time, prints, exits.
struct Bench {
    VideoReceiver* receiver = nullptr;
    qint64 warmupMs = 2000, measureMs = 10000;
    bool json = false;
    QString dumpFile;
    enum Phase { WaitingForVideo, WarmingUp, Measuring, Done } phase = WaitingForVideo;
    QElapsedTimer clock;
    qint64 phaseStart = 0;
    QTimer timer;

    void start() {
        clock.start();
        timer.setInterval(50);
        timer.callOnTimeout([this] { poll(); });
        timer.start();
    }

    void poll() {
        const qint64 now = clock.elapsed();
        switch (phase) {
            case WaitingForVideo:
                if (receiver->status() == VideoReceiver::Live) {
                    phase = WarmingUp;
                    phaseStart = now;
                } else if (receiver->status() == VideoReceiver::Failed && !receiver->running()) {
                    // Not something that waiting can fix: a bad address or a missing plugin.
                    std::fprintf(stderr, "%s\n", qPrintable(receiver->statusText()));
                    phase = Done;
                    QCoreApplication::exit(2);
                } else if (now > 20000) {
                    std::fprintf(stderr, "no video on %s after 20 s: %s\n", qPrintable(receiver->uri()), qPrintable(receiver->statusText()));
                    phase = Done;
                    QCoreApplication::exit(1);
                }
                break;
            case WarmingUp:
                if (now - phaseStart >= warmupMs) {
                    receiver->resetStats();
                    phase = Measuring;
                    phaseStart = now;
                }
                break;
            case Measuring:
                if (now - phaseStart >= measureMs) {
                    phase = Done;
                    QCoreApplication::exit(print() ? 0 : 1);
                }
                break;
            case Done: break;
        }
    }

    bool print() const {
        const VideoReceiver::Report r = receiver->report();
        const double fps = r.seconds > 0.0 ? static_cast<double>(r.frames) / r.seconds : 0.0;
        const double mbit = r.seconds > 0.0 ? static_cast<double>(r.bytes) * 8.0 / 1e6 / r.seconds : 0.0;
        if (json) {
            std::printf("{\"uri\":\"%s\",\"low_latency\":%s,\"jitter_ms\":%d,\"paced\":%s,\"width\":%d,\"height\":%d,\"seconds\":%.2f,\"fps\":%.2f,"
                        "\"mbit\":%.3f,\"frames\":%llu,\"stamped\":%llu,\"missing\":%llu,\"damaged\":%llu,\"lost_packets\":%llu,"
                        "\"min\":%.1f,\"p50\":%.1f,\"p95\":%.1f,\"p99\":%.1f,\"max\":%.1f,\"mean\":%.2f,"
                        "\"displayed\":%llu,\"display_p50\":%.1f,\"display_p95\":%.1f}\n",
                        qPrintable(receiver->uri()), receiver->lowLatency() ? "true" : "false", receiver->lowLatency() ? receiver->jitterMs() : -1,
                        receiver->lowLatency() && receiver->paced() ? "true" : "false", r.width, r.height, r.seconds, fps, mbit,
                        static_cast<unsigned long long>(r.frames), static_cast<unsigned long long>(r.stamped),
                        static_cast<unsigned long long>(r.missing), static_cast<unsigned long long>(r.damaged),
                        static_cast<unsigned long long>(r.lost_packets), r.min, r.p50, r.p95, r.p99, r.max, r.mean,
                        static_cast<unsigned long long>(r.displayed), r.display_p50, r.display_p95);
        } else {
            std::printf("source       %s, %s\n", qPrintable(receiver->uri()),
                        receiver->lowLatency() ? qPrintable(QStringLiteral("low-latency pipeline, jitter buffer %1 ms, %2")
                                                                .arg(receiver->jitterMs())
                                                                .arg(receiver->paced() ? QStringLiteral("paced") : QStringLiteral("immediate")))
                                               : "default pipeline");
            std::printf("picture      %dx%d, %.1f frames/s, %.2f Mbit/s over %.1f s\n", r.width, r.height, fps, mbit, r.seconds);
            std::printf("frames       %llu decoded, %llu with a readable timestamp, %llu damaged, %llu never arrived, %llu packets lost\n",
                        static_cast<unsigned long long>(r.frames), static_cast<unsigned long long>(r.stamped),
                        static_cast<unsigned long long>(r.damaged), static_cast<unsigned long long>(r.missing),
                        static_cast<unsigned long long>(r.lost_packets));
            if (r.stamped >= VideoReceiver::kStampsToTrust) {
                std::printf("latency ms   min %.1f  p50 %.1f  p95 %.1f  p99 %.1f  max %.1f  mean %.1f   (stamped before the encoder -> decoded picture)\n",
                            r.min, r.p50, r.p95, r.p99, r.max, r.mean);
            } else {
                std::printf("latency ms   not available: the stream carries no timestamps (use video-sender)\n");
            }
            if (r.displayed > 0) {
                std::printf("display ms   p50 %.1f  p95 %.1f   (stamped before the encoder -> buffer swap, %llu frames drawn)\n", r.display_p50,
                            r.display_p95, static_cast<unsigned long long>(r.displayed));
            }
        }
        std::fflush(stdout);
        if (!dumpFile.isEmpty()) {
            if (std::FILE* f = std::fopen(qPrintable(dumpFile), "w")) {
                for (const float ms : receiver->recentLatencies()) std::fprintf(f, "%.1f\n", static_cast<double>(ms));
                std::fclose(f);
            }
        }
        return r.frames > 0;
    }
};

}  // namespace

int main(int argc, char* argv[]) {
    gst_init(&argc, &argv);

    // The benchmark needs neither a display nor a GPU unless it is asked to draw.
    const bool asksForText = hasFlag(argc, argv, "--help") || hasFlag(argc, argv, "-h") || hasFlag(argc, argv, "--help-all") ||
                             hasFlag(argc, argv, "--version") || hasFlag(argc, argv, "-v");
    const bool headless = asksForText || (hasFlag(argc, argv, "--bench") && !hasFlag(argc, argv, "--window"));
    std::unique_ptr<QCoreApplication> app;
    if (headless) app = std::make_unique<QCoreApplication>(argc, argv);
    else app = std::make_unique<QGuiApplication>(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("video-viewer"));
    QCoreApplication::setApplicationVersion(QStringLiteral(VIEWER_VERSION));

    QCommandLineParser cli;
    cli.setApplicationDescription(QStringLiteral("Low-latency RTP/H.264 viewer (UDP or RTSP) that measures its own latency"));
    cli.addHelpOption();
    cli.addVersionOption();
    cli.addOption({QStringLiteral("uri"), QStringLiteral("udp://0.0.0.0:PORT or rtsp://HOST:PORT/PATH."), QStringLiteral("uri"),
                   QStringLiteral("udp://0.0.0.0:5600")});
    cli.addOption({QStringLiteral("jitter"), QStringLiteral("Jitter buffer: how long to wait for late packets, in milliseconds."),
                   QStringLiteral("ms"), QStringLiteral("20")});
    cli.addOption({QStringLiteral("paced"), QStringLiteral("Show frames at an even cadence, delayed by the jitter buffer, instead of immediately.")});
    cli.addOption({QStringLiteral("decoder"), QStringLiteral("Decoder element instead of the built-in software decoder, e.g. vah264dec."),
                   QStringLiteral("element")});
    cli.addOption({QStringLiteral("default-pipeline"), QStringLiteral("Use GStreamer's default settings instead of the low-latency ones.")});
    cli.addOption({QStringLiteral("drop-on-latency"),
                   QStringLiteral("Experiment: also set drop-on-latency on the jitter buffer (docs/latency.md explains why it is off).")});
    cli.addOption({QStringLiteral("bench"), QStringLiteral("Measure for this many seconds, print a report and exit."), QStringLiteral("seconds")});
    cli.addOption({QStringLiteral("warmup"), QStringLiteral("Benchmark: seconds of video to ignore first."), QStringLiteral("seconds"),
                   QStringLiteral("2")});
    cli.addOption({QStringLiteral("json"), QStringLiteral("Benchmark: print one line of JSON.")});
    cli.addOption({QStringLiteral("dump"), QStringLiteral("Benchmark: write the latency of the last 240 frames, one per line."), QStringLiteral("file")});
    cli.addOption({QStringLiteral("window"), QStringLiteral("Benchmark: show the window, so that display time is measured too.")});
    cli.addOption({QStringLiteral("verbose"), QStringLiteral("Print every change of status.")});
    cli.addOption({QStringLiteral("size"), QStringLiteral("Initial window size."), QStringLiteral("WxH")});
    cli.addOption({QStringLiteral("screenshot"), QStringLiteral("Save window captures: FILE@SECONDS[,...]"), QStringLiteral("list")});
    cli.addOption({QStringLiteral("quit-after"), QStringLiteral("Exit after this many seconds."), QStringLiteral("seconds")});
    cli.process(*app);

    QElapsedTimer uptime;
    uptime.start();
    const auto configure = [&cli, &uptime](VideoReceiver* receiver) {
        if (cli.isSet(QStringLiteral("verbose"))) {
            QObject::connect(receiver, &VideoReceiver::statusChanged, receiver, [receiver, &uptime] {
                static const char* const names[] = {"stopped", "waiting", "live", "no signal", "failed"};
                std::fprintf(stderr, "[%6.1f s] %-9s %s\n", static_cast<double>(uptime.elapsed()) / 1000.0, names[receiver->status()],
                             qPrintable(receiver->statusText()));
            });
        }
        receiver->setLowLatency(!cli.isSet(QStringLiteral("default-pipeline")));
        receiver->setJitterMs(cli.value(QStringLiteral("jitter")).toInt());
        receiver->setPaced(cli.isSet(QStringLiteral("paced")));
        receiver->setDecoder(cli.value(QStringLiteral("decoder")));
        receiver->setDropOnLatency(cli.isSet(QStringLiteral("drop-on-latency")));
        receiver->setUri(cli.value(QStringLiteral("uri")));
    };

    Bench bench;
    if (cli.isSet(QStringLiteral("bench"))) {
        bench.measureMs = static_cast<qint64>(cli.value(QStringLiteral("bench")).toDouble() * 1000.0);
        bench.warmupMs = static_cast<qint64>(cli.value(QStringLiteral("warmup")).toDouble() * 1000.0);
        bench.json = cli.isSet(QStringLiteral("json"));
        bench.dumpFile = cli.value(QStringLiteral("dump"));
    }

    if (headless) {
        if (!cli.isSet(QStringLiteral("bench"))) return 0;
        VideoReceiver receiver;
        configure(&receiver);
        bench.receiver = &receiver;
        receiver.start();
        bench.start();
        return app->exec();
    }

    for (const char* face : {"Regular", "Medium", "SemiBold"}) {
        QFontDatabase::addApplicationFont(QStringLiteral(":/qt/qml/VideoViewer/assets/fonts/Inter-%1.otf").arg(QLatin1String(face)));
    }
    QFont font(QStringLiteral("Inter"));
    font.setPixelSize(13);
    QGuiApplication::setFont(font);

    int width = 1280, height = 776;
    if (cli.isSet(QStringLiteral("size"))) {
        const QStringList parts = cli.value(QStringLiteral("size")).split(QLatin1Char('x'));
        if (parts.size() == 2) {
            width = qMax(640, parts.at(0).toInt());
            height = qMax(400, parts.at(1).toInt());
        }
    }

    int result = 1;
    {
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{QStringLiteral("width"), width}, {QStringLiteral("height"), height}});
        QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, app.get(), [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
        engine.loadFromModule("VideoViewer", "Main");
        if (engine.rootObjects().isEmpty()) return 1;
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        auto* receiver = window != nullptr ? window->property("receiver").value<VideoReceiver*>() : nullptr;
        if (receiver == nullptr) return 1;

        receiver->attachWindow(window);
        configure(receiver);
        receiver->start();
        if (cli.isSet(QStringLiteral("bench"))) {
            bench.receiver = receiver;
            bench.start();
        }

        if (cli.isSet(QStringLiteral("screenshot"))) {
            const QStringList shots = cli.value(QStringLiteral("screenshot")).split(QLatin1Char(','), Qt::SkipEmptyParts);
            for (const QString& shot : shots) {
                const qsizetype at = shot.lastIndexOf(QLatin1Char('@'));
                const QString file = at > 0 ? shot.left(at) : shot;
                const int ms = at > 0 ? static_cast<int>(shot.mid(at + 1).toDouble() * 1000.0) : 5000;
                QTimer::singleShot(ms, window, [window, file] {
                    const QImage image = window->grabWindow();
                    if (!image.save(file)) qWarning("could not save %s", qPrintable(file));
                });
            }
        }
        if (cli.isSet(QStringLiteral("quit-after"))) {
            QTimer::singleShot(static_cast<int>(cli.value(QStringLiteral("quit-after")).toDouble() * 1000.0), app.get(), &QCoreApplication::quit);
        }

        result = app->exec();
        // Stop the streaming threads before the scene (and the sink they deliver to) is destroyed.
        receiver->stop();
    }
    return result;
}
