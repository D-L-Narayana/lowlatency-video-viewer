// video-sender: a synthetic H.264 video downlink, for testing and for measuring latency.
//
//   video-sender                         RTP/H.264 to udp://127.0.0.1:5600 (the usual drone video port)
//   video-sender --host 192.168.1.20 --port 5600 --width 1920 --height 1080 --fps 60 --bitrate 8000
//   video-sender --rtsp 8554             serve rtsp://<this host>:8554/live instead
//   video-sender --loss 0.02             drop 2 % of the RTP packets, like a marginal radio link
//   video-sender --jitter 30 [--reorder] delay every packet by a random 0..30 ms (and let packets overtake)
//   video-sender --buffered              encoder without zero-latency tuning (for the comparison in docs/latency.md)
//
// Every frame carries its capture time as a barcode in the picture (see src/stamp.hpp); the viewer
// reads it back after decoding and reports the true end-to-end latency.

#include <gst/gst.h>
#include <gst/video/video.h>

#ifdef HAVE_RTSP_SERVER
#include <gst/rtsp-server/rtsp-server.h>
#endif

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "stamp.hpp"

namespace {

struct Options {
    std::string host = "127.0.0.1";
    int port = 5600;
    int width = 1280, height = 720, fps = 30;
    int bitrate = 4000;  // kbit/s
    double loss = 0.0;
    int jitter_ms = 0;
    bool reorder = false;
    bool buffered = false;
    int rtsp_port = 0;
    int seconds = 0;  // 0 = until interrupted
};

std::atomic<unsigned> g_sequence{0};

// Paints the capture time into each raw frame, just before it enters the encoder.
GstPadProbeReturn stamp_probe(GstPad* pad, GstPadProbeInfo* info, gpointer) {
    GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (buffer == nullptr) return GST_PAD_PROBE_OK;
    buffer = gst_buffer_make_writable(buffer);
    GST_PAD_PROBE_INFO_DATA(info) = buffer;

    GstCaps* caps = gst_pad_get_current_caps(pad);
    GstVideoInfo video;
    const bool ok = caps != nullptr && gst_video_info_from_caps(&video, caps);
    if (caps != nullptr) gst_caps_unref(caps);
    if (!ok) return GST_PAD_PROBE_OK;

    GstVideoFrame frame;
    if (gst_video_frame_map(&frame, &video, buffer, GST_MAP_WRITE)) {
        stamp::Stamp s;
        s.time_100us = stamp::now_100us();
        s.sequence = static_cast<std::uint16_t>(g_sequence.fetch_add(1));
        stamp::encode(static_cast<std::uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0)), GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0),
                      GST_VIDEO_FRAME_WIDTH(&frame), GST_VIDEO_FRAME_HEIGHT(&frame), s);
        gst_video_frame_unmap(&frame);
    }
    return GST_PAD_PROBE_OK;
}

void attach_stamp(GstElement* pipeline) {
    GstElement* element = gst_bin_get_by_name(GST_BIN(pipeline), "stamp");
    if (element == nullptr) return;
    GstPad* pad = gst_element_get_static_pad(element, "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, stamp_probe, nullptr, nullptr);
    gst_object_unref(pad);
    gst_object_unref(element);
}

// Source and encoder, up to and including the RTP payloader.
std::string encode_chain(const Options& o, const char* payloader_name) {
    char buf[1024];
    // tune=zerolatency: no B-frames, no look-ahead, no frame threads: a frame leaves the encoder
    // as soon as it is compressed. Without it x264 holds frames back to compress better: about
    // 0.6 s at these settings (docs/latency.md, "Encoder settings").
    const char* tuning = o.buffered ? "speed-preset=veryfast" : "tune=zerolatency speed-preset=ultrafast";
    std::snprintf(buf, sizeof(buf),
                  "videotestsrc is-live=true pattern=smpte horizontal-speed=3 ! "
                  "video/x-raw,format=I420,width=%d,height=%d,framerate=%d/1 ! identity name=stamp ! "
                  "x264enc %s bitrate=%d key-int-max=%d ! video/x-h264,profile=%s ! "
                  "rtph264pay name=%s pt=96 config-interval=1 mtu=1200",
                  o.width, o.height, o.fps, tuning, o.bitrate, o.fps, o.buffered ? "high" : "constrained-baseline", payloader_name);
    return buf;
}

[[noreturn]] void usage(int code) {
    std::printf("usage: video-sender [--host H] [--port P] [--width W] [--height H] [--fps N] [--bitrate KBIT]\n"
                "                    [--loss FRACTION] [--jitter MS] [--reorder] [--buffered] [--seconds N] [--rtsp PORT]\n");
    std::exit(code);
}

#ifdef HAVE_RTSP_SERVER
void on_media_configure(GstRTSPMediaFactory*, GstRTSPMedia* media, gpointer) {
    GstElement* element = gst_rtsp_media_get_element(media);
    attach_stamp(element);
    gst_object_unref(element);
}
#endif

}  // namespace

int main(int argc, char** argv) {
    gst_init(&argc, &argv);
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto value = [&]() -> const char* {
            if (i + 1 >= argc) usage(2);
            return argv[++i];
        };
        if (a == "--host") o.host = value();
        else if (a == "--port") o.port = std::atoi(value());
        else if (a == "--width") o.width = std::atoi(value());
        else if (a == "--height") o.height = std::atoi(value());
        else if (a == "--fps") o.fps = std::atoi(value());
        else if (a == "--bitrate") o.bitrate = std::atoi(value());
        else if (a == "--loss") o.loss = std::atof(value());
        else if (a == "--jitter") o.jitter_ms = std::atoi(value());
        else if (a == "--reorder") o.reorder = true;
        else if (a == "--seconds") o.seconds = std::atoi(value());
        else if (a == "--rtsp") o.rtsp_port = std::atoi(value());
        else if (a == "--buffered") o.buffered = true;
        else usage(a == "--help" ? 0 : 2);
    }
    if (o.width < stamp::kWidth || o.height < stamp::kHeight || o.fps < 1) {
        std::printf("the picture must be at least %d x %d\n", stamp::kWidth, stamp::kHeight);
        return 2;
    }

    GMainLoop* loop = g_main_loop_new(nullptr, FALSE);
    if (o.seconds > 0) {
        g_timeout_add_seconds(static_cast<guint>(o.seconds), [](gpointer l) -> gboolean {
            g_main_loop_quit(static_cast<GMainLoop*>(l));
            return G_SOURCE_REMOVE;
        }, loop);
    }

    if (o.rtsp_port > 0) {
#ifdef HAVE_RTSP_SERVER
        GstRTSPServer* server = gst_rtsp_server_new();
        const std::string service = std::to_string(o.rtsp_port);
        gst_rtsp_server_set_service(server, service.c_str());
        GstRTSPMountPoints* mounts = gst_rtsp_server_get_mount_points(server);
        GstRTSPMediaFactory* factory = gst_rtsp_media_factory_new();
        const std::string launch = "( " + encode_chain(o, "pay0") + " )";
        gst_rtsp_media_factory_set_launch(factory, launch.c_str());
        gst_rtsp_media_factory_set_shared(factory, TRUE);
        g_signal_connect(factory, "media-configure", G_CALLBACK(on_media_configure), nullptr);
        gst_rtsp_mount_points_add_factory(mounts, "/live", factory);
        g_object_unref(mounts);
        if (gst_rtsp_server_attach(server, nullptr) == 0) {
            std::printf("cannot listen on port %d\n", o.rtsp_port);
            return 1;
        }
        std::printf("serving rtsp://127.0.0.1:%d/live  (%dx%d@%d, %d kbit/s)\n", o.rtsp_port, o.width, o.height, o.fps, o.bitrate);
        std::fflush(stdout);
        g_main_loop_run(loop);
        return 0;
#else
        std::printf("built without gst-rtsp-server\n");
        return 2;
#endif
    }

    std::string launch = encode_chain(o, "pay");
    // An imperfect link, simulated after the packetiser: loss, delay variation, reordering.
    if (o.loss > 0.0 || o.jitter_ms > 0) {
        launch += " ! netsim drop-probability=" + std::to_string(o.loss);
        if (o.jitter_ms > 0) {
            launch += " delay-probability=1.0 min-delay=0 max-delay=" + std::to_string(o.jitter_ms) +
                      " allow-reordering=" + (o.reorder ? "true" : "false");
        }
    }
    launch += " ! udpsink host=" + o.host + " port=" + std::to_string(o.port) + " sync=false async=false";

    GError* error = nullptr;
    GstElement* pipeline = gst_parse_launch(launch.c_str(), &error);
    if (pipeline == nullptr) {
        std::printf("cannot build the pipeline: %s\n", error != nullptr ? error->message : "?");
        return 1;
    }
    attach_stamp(pipeline);
    std::printf("sending %dx%d@%d H.264 %s, %d kbit/s, to udp://%s:%d%s\n", o.width, o.height, o.fps,
                o.buffered ? "(buffered encoder)" : "(zero-latency encoder)", o.bitrate, o.host.c_str(), o.port,
                o.loss > 0.0 || o.jitter_ms > 0 ? " through a simulated bad link" : "");
    std::fflush(stdout);

    GstBus* bus = gst_element_get_bus(pipeline);
    gst_bus_add_watch(bus, [](GstBus*, GstMessage* message, gpointer l) -> gboolean {
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
            GError* e = nullptr;
            gst_message_parse_error(message, &e, nullptr);
            std::printf("error: %s\n", e->message);
            g_error_free(e);
            g_main_loop_quit(static_cast<GMainLoop*>(l));
        }
        return TRUE;
    }, loop);
    gst_object_unref(bus);

    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    g_main_loop_run(loop);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    std::printf("sent %u frames\n", g_sequence.load());
    return 0;
}
