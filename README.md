# lowlatency-video-viewer

[![CI](https://github.com/D-L-Narayana/lowlatency-video-viewer/actions/workflows/ci.yml/badge.svg)](https://github.com/D-L-Narayana/lowlatency-video-viewer/actions/workflows/ci.yml)

A low-latency viewer for a drone's video downlink: RTP/H.264 over UDP or RTSP, received and decoded
with GStreamer, drawn with Qt 6 / QML, written in C++17. It measures its own latency, frame by
frame, from the decoded pixels.

![The viewer showing the test picture; the barcode in the top-left corner is the timestamp](docs/img/viewer.jpg)

## Result

1280 x 720 at 30 frames/s, 4 Mbit/s, sender and viewer on one machine (loopback). Milliseconds from
the frame entering the encoder to the decoded picture being handed to the renderer:

| Configuration | median | 95th percentile | maximum |
|---|---:|---:|---:|
| UDP, GStreamer's default settings | 223.0 | 223.0 | 238.1 |
| **UDP, this viewer** | **5.0** | 6.0 | 33.2 |
| UDP, this viewer, up to the buffer swap (software rendering, no GPU) | 22.5 | 29.0 | - |
| RTSP, `rtspsrc` default settings | 2049.5 | 2052.5 | 2054.2 |
| **RTSP, this viewer** | **33.5** | 34.0 | 47.2 |

The decoder, the network path and the machine are the same in every row; the difference is
buffering policy. Where each millisecond goes, what the settings cost on a bad link, and how to
reproduce every row are in [docs/latency.md](docs/latency.md).

The machine is a shared 2-vCPU cloud VM without a GPU that also runs the encoder, so the maxima
are scheduling noise. The figures do not include the camera sensor or the display panel: the clock
starts when the raw frame enters the encoder.

The same stream through GStreamer's default settings (the `--default-pipeline` switch, or the
"Low latency" button in the window):

![The same picture received with default settings](docs/img/default-pipeline.jpg)

## How the latency is measured

Timestamps in the transport say when a packet was sent, are rewritten by jitter buffers, and know
nothing about queues before the encoder or after the decoder. So the test sender paints the time
into the picture itself, and the viewer reads it back after decoding. Whatever happened in
between is included.

* **The stamp** (`src/stamp.hpp`, header-only, shared by sender, viewer and tests) is a barcode of
  3 x 32 cells in the top-left corner of the luma plane: two reference cells (white, black), 32 bits
  of wall-clock time in units of 100 µs, a 16-bit frame number and a CRC-32. A cell is 16 x 16
  pixels, exactly one H.264 macroblock, so it stays flat and survives heavy compression: in the
  experiment runs over links that lose nothing, 13,205 of 13,205 decoded frames carried a
  readable stamp.
* **The sender** (`tools/sender.cpp`) paints it in a pad probe just before `x264enc`.
* **The viewer** reads it in the decoder's thread the moment a picture comes out, and every sample
  goes into a histogram with 0.5 ms buckets, so the percentiles cover every frame of a run.
* **Up to the display.** With a window, the viewer also notes which frame is about to be drawn
  before Qt Quick synchronises the scene and reads the clock after `frameSwapped`: that is the
  "to display" figure in the overlay. On this machine, which has no GPU
  (software rendering under Xvfb), the median up to the buffer swap was 22.5 ms against 5.0 ms up to the
  decoded picture; the difference is everything between the decoder and the swap: the render thread waking
  up, synchronising the scene and drawing a 1280 x 776 window on the CPU. It was not measured on a GPU.
* Sender and viewer must share a clock: the same machine, or hosts disciplined by NTP or PTP.

Two traps, both found by running it over a lossy link:

* **A stamp can be correct and old.** When a slice is lost, the decoder conceals it by repeating
  that part of the previous picture, old barcode included. The stamp reads correctly and is a
  frame out of date, which showed up as latency samples that were whole frame periods too large.
  A stamp that is not newer than the last one is counted as damage, not as a measurement.
* **A short checksum is not enough.** The first version protected the stamp with a CRC-8. After a
  loss the decoder predicts each picture from a damaged one, so the barcode is a mixture of cells
  from several frames, and one mixture in 256 passed the checksum with wrong values in the time
  or frame-number fields. It was found because the books did not balance: in a 20 s run at 2 % loss
  the viewer reported 594 frames decoded and 26 never arrived, 620 out of the 600 that were sent.
  The checksum is now a CRC-32, a unit test mixes pairs of stamps 20,000 times and requires every
  mixture to be rejected, and `tools/experiments.py` stops if decoded plus missing frames exceed
  what was sent.

A stamp must also be believable (not from the future, less than a minute old), and a stream counts
as stamped only after three stamps; for any other stream the overlay says that latency is not
available. Checked with ffmpeg's `testsrc2`, which has a burnt-in clock in the same corner.

## Where the latency comes from, and what the viewer does about it

| Stage | What happens otherwise | This viewer | Measured effect |
|---|---|---|---|
| Encoder (sender) | x264 looks ahead and runs frame threads | `tune=zerolatency`: no look-ahead, no B-frames, sliced threads | 607 ms -> 4.5 ms |
| Jitter buffer | `latency=200` (2000 inside `rtspsrc`) | `latency` chosen for the link (20 ms by default) | part of the "Sink" row |
| Backlog when the machine falls behind | unbounded: the delay grows for as long as the stream lasts | at most 0.5 s of compressed video waits for the decoder; older frames are dropped | decoder made too slow on purpose: 3875 ms and rising -> 396 ms, bounded |
| Sink | waits for each frame's presentation time: arrival + the latency every element declares, including the sink's own 20 ms processing deadline | `sync=false`: hand the frame over the moment it is decoded | 223.0 ms -> 5.0 ms |
| Decoder threads | frame threads hold back one picture per extra thread | slice threads: same cores, no delay | 37.5 ms with 2 frame threads, 104.0 ms with 4, 5.0 ms with slices |
| Decoder to GPU | copy into a `QImage`, convert to RGB on the CPU | the decoder's own buffer is wrapped (`QAbstractVideoBuffer`) and uploaded as three planes; YUV to RGB happens in a shader | no copy before the texture upload, no CPU conversion (by construction, not timed separately) |
| Renderer | a queue of frames | none: the newest decoded frame replaces the previous one | delay cannot accumulate |

Two things in that table are commonly misunderstood, and the measurements are what settled them:

1. **The jitter buffer does not delay packets that arrive in order.** Its `latency` is how long it
   waits for a *missing* packet, and it is the latency it *declares* to the pipeline. With
   `sync=false` nothing acts on the declaration, so on a clean link a 0 ms and a 20 ms buffer
   measure the same (5.0 ms and 5.0 ms). The wait is paid only when the link
   misbehaves. With a synchronised sink it is added to every frame.
2. **`avdec_h264` already uses slice threads when the source is live.** gst-libav detects a live
   upstream and avoids frame threading by itself, which is why the default row above shows no
   extra frame periods. The explicit setting makes the behaviour independent of that detection.
   The frame-thread rows were measured by forcing them
   (`--decoder 'avdec_h264 thread-type=frame max-threads=2'`).

### Immediate or paced

The viewer has two ways of deciding when a decoded frame is shown:

* **Immediate** (default): as soon as it is decoded. Lowest latency; network jitter becomes
  display jitter.
* **Paced** (`--paced`): at an even cadence, a fixed time behind the sender, set by the jitter
  buffer (median 22.5 ms at 20 ms and 52.5 ms at 50 ms). Smooth motion at the price of a constant delay.

They also differ in how they recover. Freezing the viewer process for 150 ms in the middle of a
stream (`SIGSTOP`, the way a busy machine would):

![Per-frame latency after a 150 ms freeze, immediate and paced playout](docs/img/stall-recovery.png)

| Playout | latency before | worst frame | frames until back to normal | frames damaged or missing |
|---|---:|---:|---:|---:|
| immediate | 4.6 ms | 127 ms | 4 | 0 |
| paced | 22.4 ms | 160 ms | 30 | 0 |

Immediate playout decodes the backlog in a burst, shows only the newest picture, and is back to
normal after 4 frames. Paced playout takes 30 frames, 1.0 s of video: the packets that
piled up arrive later than the jitter buffer was prepared to wait, it concludes that the sender
paused, and it starts its estimate of the sender's clock again (GStreamer's debug log shows the
reset). For piloting, immediate is the right default; paced suits a payload camera whose picture
is watched rather than flown by.

The usual advice for bounding delay, `drop-on-latency=true` on the jitter buffer, is deliberately
not used: after the same freeze it left frames damaged or missing in 3 of 3 runs, against none
without it ([docs/latency.md](docs/latency.md#recovery-after-a-stall)).

## Threads

```
 network thread          jitter buffer thread          decoder thread (+ slice threads)       Qt render thread
 --------------          --------------------          --------------------------------       ----------------
 udpsrc -> jitter buffer -> depacketise -> parse -> queue -> decode -> appsink
                                                                          |
                                                    on_sample(): read the stamp, record the
                                                    latency, wrap the buffer, hand it over
                                                                          |
                                                                          v
                                                             QVideoSink (latest frame) ------> upload, draw, swap

 GUI thread, five times a second: read the counters, poll the pipeline's bus, decide the status,
 restart a pipeline that failed.
```

Shared state is deliberately small: counters are atomics; the two latency histograms are behind
one mutex with short critical sections (a few additions per frame on the decoder thread, one pass
over a histogram five times a second on the GUI thread); the sink pointer has its own mutex so
that a sink can be destroyed while frames are flowing. The frame path never waits for the GUI
thread.

## Behaviour on a bad link

The sender can damage its own output (`--loss`, `--jitter`, `--reorder`, using GStreamer's
`netsim`). 20 s per row, about 600 frames sent; "damaged" counts decoded frames whose stamp
was unreadable or stale, "never arrived" counts frame numbers that were skipped.

| Link and settings | p50 | p95 | max | decoded | damaged | never arrived | packets lost |
|---|---:|---:|---:|---:|---:|---:|---:|
| clean link, immediate, jitter buffer 20 ms | 5.0 | 6.0 | 50.6 | 600 | 0 | 0 | 0 |
| 2 % packet loss, immediate, jitter buffer 20 ms | 5.5 | 39.0 | 78.3 | 597 | 136 | 4 | 210 |
| 0-30 ms delay, order kept, immediate, jitter buffer 20 ms | 34.0 | 36.5 | 91.4 | 600 | 0 | 0 | 0 |
| 0-30 ms delay, reordering, immediate, jitter buffer 0 ms | - | - | - | 2 | 0 | 0 | 4836 |
| 0-30 ms delay, reordering, immediate, jitter buffer 50 ms | 34.0 | 36.5 | 50.1 | 597 | 1 | 3 | 32 |
| 0-30 ms delay, reordering, immediate, jitter buffer 100 ms | 34.0 | 35.5 | 56.6 | 600 | 0 | 0 | 0 |
| 0-30 ms delay, reordering, paced, jitter buffer 50 ms | 53.5 | 54.0 | 85.2 | 596 | 34 | 4 | 37 |

![2 % packet loss: damaged pictures, the median latency stays near 5 ms](docs/img/packet-loss.jpg)

* With 2 % random packet loss nearly every frame still arrives (4 of about 600 did not),
  but 136 of the 597 decoded were damaged: a lost packet costs a slice, and the damage
  propagates until the next key frame (one per second here). The median latency barely moves
  (5.5 ms).
* Delay variation that keeps packets in order costs nothing but the delay itself.
* Reordering is what the jitter buffer is for. With no buffer, packets that were overtaken are
  thrown away and the picture collapses: 2 frames decoded out of about 600. A buffer longer
  than the reordering restores it.

### A machine that cannot keep up

The decoder is slowed to 45 ms per frame on purpose, more than the 33 ms between frames, so it can
never catch up (`--decoder 'avdec_h264 ! identity sleep-time=45000'`).

| Link and settings | p50 | p95 | max | decoded | damaged | never arrived | packets lost |
|---|---:|---:|---:|---:|---:|---:|---:|
| decoder too slow (45 ms per frame), GStreamer defaults | 3875.0 | > 5000 | 6665.1 | 432 | 0 | 0 | 0 |
| decoder too slow (45 ms per frame), this viewer | 396.0 | 565.5 | 582.5 | 432 | 209 | 176 | 0 |

With default settings nothing is ever dropped, so the picture falls further behind for as long as
the stream lasts: the median over these 20 s is 3875 ms and the oldest frame shown was
6665 ms old. The viewer lets at most half a second of compressed video wait for the decoder and
discards the oldest beyond that. The price is visible, 209 of 432 decoded frames damaged,
but the oldest frame whose timestamp could be read was 583 ms old. Dropping whole groups of pictures up to the next key
frame would keep the picture clean at a lower frame rate; that is not implemented.

## Robustness

Each of these was tested by doing it:

* **No signal.** If no picture is decoded for a second the window says so and the last picture is
  dimmed; video resumes by itself.

  ![No signal: the last picture, dimmed](docs/img/no-signal.jpg)
* **Sender restarts.** Killing the sender and starting another with a different picture size and
  frame rate (1280 x 720 at 30, then 640 x 360 at 60): live -> no signal -> live, without touching
  the viewer. If packets arrive for three seconds but nothing can be decoded, the pipeline is
  rebuilt.
* **RTSP.** A refused or dropped connection is retried every two seconds. Starting the viewer
  before the server, and killing and restarting the server mid-stream, both ended with the picture
  back within about two seconds of the server being up.
* **Other senders.** Any RTP/H.264 stream on the port is shown: tried with a plain `gst-launch-1.0`
  pipeline (640 x 480, shown with the right aspect ratio) and with ffmpeg's RTP output
  (1280 x 720). Without `video-sender`'s stamp the overlay shows frame rate and bit rate and says
  that latency is not available.

## Build

Requirements: CMake 3.21+, a C++17 compiler, GStreamer 1.18+ with the base, good, bad, ugly and
libav plugin sets (`x264enc`, `avdec_h264`, `netsim`), optionally gst-rtsp-server, and Qt 6.8 or
newer with the Quick and Multimedia modules. Developed with GStreamer 1.28 and Qt 6.10 on Linux.

```bash
# Ubuntu
sudo apt install cmake g++ pkg-config libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev \
    libgstrtspserver-1.0-dev gstreamer1.0-plugins-{base,good,bad,ugly} gstreamer1.0-libav

# Qt 6.8+: from the distribution where it is new enough (Ubuntu 26.04 has 6.10) ...
sudo apt install qt6-base-dev qt6-declarative-dev qt6-multimedia-dev \
    qml6-module-qtquick qml6-module-qtquick-window qml6-module-qtmultimedia
# ... otherwise from the Qt installer, and add -DCMAKE_PREFIX_PATH=/path/to/Qt/6.x/gcc_64 below

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

Without Qt, only `video-sender` and the unit test are built.

## Run

```bash
./build/video-sender                      # test picture with timestamps to udp://127.0.0.1:5600
./build/video-viewer                      # listens on udp://0.0.0.0:5600

./build/video-sender --rtsp 8554          # or serve it over RTSP
./build/video-viewer --uri rtsp://127.0.0.1:8554/live
```

```text
video-viewer --jitter 50                  wait up to 50 ms for late packets (default 20)
video-viewer --paced                      even cadence, `jitter` ms behind the sender
video-viewer --default-pipeline           GStreamer's default settings, for comparison
video-viewer --decoder vah264dec          another decoder element (hardware decoders: not tested here)
video-viewer --bench 20 [--json]          no window: measure for 20 s, print a report, exit
video-viewer --bench 20 --window          the same with the window, so the display time is included

video-sender --width 1920 --height 1080 --fps 30 --bitrate 8000
video-sender --loss 0.02 --jitter 30 --reorder      a bad link
video-sender --buffered                             an encoder without zero-latency tuning
```

In the window: `F` full screen, `H` hide the overlay, `R` reset the statistics.

## Tests

* `test_stamp`: 8,143 checks. Round trips, rows wider than the picture, distortion like a
  codec's, pictures without a stamp, mixtures of two frames' stamps (what packet loss produces),
  every single-bit error, clock wrap-around, and the latency statistics.
* `loopback`: the real thing end to end. The sender encodes and stamps, the viewer receives and
  decodes without a window, and at least 98 % of the frames must carry a readable stamp.
* Continuous integration builds on Ubuntu, runs both, and prints a latency report from the runner.

## Limits

* Under sustained overload the picture is damaged rather than frozen (see above).
* H.264 only. Software decoding by default; a hardware decoder can be selected with `--decoder`
  but none was available to test, and a decoder that outputs GPU memory would be downloaded to
  system memory by `videoconvert`.
* Latency can be measured only for streams produced by `video-sender`, and only as far as the
  buffer swap: the display panel and a real camera's sensor are outside what software can see.
* Tested on Linux, on one machine over the loopback interface, with impairments simulated by
  `netsim`. Not tested over a real radio link, and not built on Windows or macOS.
* The statistics start again whenever the pipeline is rebuilt (a reconnect, a change of settings).
* No recording and no audio.

## Layout

```
src/VideoReceiver.*     the pipeline, the frame hand-over, statistics, status and recovery
src/stamp.hpp           the timestamp barcode (encode, decode)
src/latency_stats.hpp   histogram and recent-sample window
src/StripChart.*        the overlay's chart, drawn on the scene graph
src/main.cpp            command line, benchmark mode
qml/                    the window
tools/sender.cpp        video-sender: test source over UDP or RTSP, with link impairments
tools/experiments.py    runs every experiment in docs/latency.md
tests/                  unit test and the loopback test
docs/latency.md         every measurement, with the method
docs/data/              the raw reports behind the tables
```

This is the video half of a ground station; the telemetry and operator-interface halves are
[mavlink-telemetry-engine](https://github.com/D-L-Narayana/mavlink-telemetry-engine) and
[mini-gcs](https://github.com/D-L-Narayana/mini-gcs).

MIT licence. The bundled Inter typeface is under the SIL Open Font License
(`assets/fonts/LICENSE.txt`).
