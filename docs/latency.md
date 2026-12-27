# Latency: measurements and method

Everything here was measured with the two programs in this repository on one machine: a shared
2-vCPU cloud VM (Intel Xeon at 2.9 GHz, no GPU), Ubuntu 26.04, GStreamer 1.28.2, x264 software
encoding and libavcodec software decoding. Sender and viewer talk over the loopback interface, so
the network itself contributes nothing; impairments, where used, are simulated with `netsim` in
the sender.

```bash
python3 tools/experiments.py              # every table below except the last section, 20 s per row after a 3 s warm-up
python3 tools/experiments.py --stall      # "Recovery after a stall": the freeze experiment and its figure
python3 tools/experiments.py --render docs/data/experiments.json     # print the tables again from the saved reports
```

Each row is a fresh sender and a fresh headless viewer (`video-viewer --bench 20 --json`). The
figures are milliseconds from the raw frame entering the encoder to the decoded picture leaving
the decoder, read from the timestamp painted into every frame (see the README). Percentiles cover
every frame of the run. The viewer's reports behind these tables are in
[data/experiments.json](data/experiments.json).

The same machine runs the encoder, the decoder and the measurement on two shared cores, so how
much do the figures move? The viewer's default configuration is measured in five of the tables, as a separate run each time: its median was between 4.5 and 5.0 ms, its 95th percentile between 6.0 and 6.5 ms, and its maximum between 23.9 and 63.0 ms. Medians and
95th percentiles can be compared between rows; maxima should be read as "this VM stalls for tens
of milliseconds now and then".

## Receiver settings

| Configuration | min | p50 | p95 | p99 | max | frames/s |
|---|---:|---:|---:|---:|---:|---:|
| GStreamer defaults | 214.7 | 223.0 | 223.0 | 223.5 | 238.1 | 30.0 |
| low latency, paced, jitter buffer 50 ms | 52.2 | 52.5 | 53.0 | 53.0 | 62.0 | 30.0 |
| low latency, paced, jitter buffer 20 ms | 21.8 | 22.5 | 27.5 | 84.5 | 87.6 | 30.0 |
| low latency, immediate, jitter buffer 20 ms | 3.3 | 5.0 | 6.0 | 18.0 | 33.2 | 30.0 |
| low latency, immediate, jitter buffer 0 ms | 3.2 | 5.0 | 6.0 | 12.5 | 17.6 | 30.0 |

* **Defaults: 223.0 ms.** 200 ms is the jitter buffer's default `latency`, 20 ms is the sink's
  default `processing-deadline`, and the remaining few milliseconds are the actual work. The sink
  waits until a frame's arrival time plus the sum of what the elements declare.
* **Paced.** The same synchronised sink with the declared latency reduced to the jitter buffer's
  `latency` and nothing else (`processing-deadline=0`). The median is the setting plus 2.5 ms (22.5 ms at 20 ms and 52.5 ms at 50 ms). The 50 ms row is even to its 99th percentile (53.0 ms against a median of 52.5 ms). The 20 ms row has a tail (99th percentile 84.5 ms, maximum 87.6 ms), which is what one of this VM's stalls looks like in paced mode: it takes about a second to recover from one ("Recovery after a stall" below).
* **Immediate.** `sync=false`: nothing waits. The median is the time it takes to encode,
  packetise, receive and decode a frame. The jitter buffer setting does not change it on a clean
  link (5.0 ms at 0 ms, 5.0 ms at 20 ms), because the jitter buffer passes packets that
  arrive in order straight through; its `latency` is how long it waits for a missing one.

## Decoder threading

| Configuration | min | p50 | p95 | p99 | max | frames/s |
|---|---:|---:|---:|---:|---:|---:|
| slice threads (the viewer's setting) | 3.1 | 5.0 | 6.5 | 15.0 | 23.9 | 30.0 |
| frame threads, 2 | 35.8 | 37.5 | 38.5 | 51.5 | 61.0 | 30.0 |
| frame threads, 4 | 87.9 | 104.0 | 105.5 | 114.0 | 142.8 | 30.0 |

libavcodec can use several cores in two ways. Slice threading decodes the slices of one picture in
parallel and returns the picture when it is done. Frame threading decodes several pictures in
parallel and returns each one a fixed number of pictures late: one per extra thread, so
32.5 ms with two threads and 99.0 ms with four at 30
frames/s, which is one and three frame periods (33.3 ms each).

gst-libav chooses slice threading by itself when it detects a live source, so this is not a saving
over the defaults in this pipeline; it is a setting that must not be lost when the pipeline
changes (a different source element, a file, a proxy). The viewer sets it explicitly. The encoder
has to cooperate: slice threads only help if the encoder produced several slices per picture,
which x264's `zerolatency` tuning does.

## Encoder settings

| Configuration | min | p50 | p95 | p99 | max | frames/s |
|---|---:|---:|---:|---:|---:|---:|
| zero-latency encoder, low-latency viewer | 3.0 | 4.5 | 6.0 | 20.0 | 33.2 | 30.0 |
| buffered encoder, low-latency viewer | 602.0 | 607.0 | 612.0 | 623.0 | 672.4 | 30.0 |
| buffered encoder, default viewer | 706.4 | 722.0 | 723.5 | 723.5 | 749.5 | 30.0 |

The largest single contribution is not in the viewer at all. Without `tune=zerolatency`, x264
holds frames back for rate-control look-ahead, B-frames and frame threading: 607 ms through an
otherwise low-latency viewer, about 18 frame periods. A ground station cannot fix that from its
end; it has to be right on the vehicle.

## RTSP

| Configuration | min | p50 | p95 | p99 | max | frames/s |
|---|---:|---:|---:|---:|---:|---:|
| RTSP, rtspsrc defaults | 2019.7 | 2049.5 | 2052.5 | 2052.5 | 2054.2 | 29.9 |
| RTSP, low latency, immediate, 30 frames/s | 29.3 | 33.5 | 34.0 | 39.5 | 47.2 | 30.0 |
| RTSP, low latency, immediate, 60 frames/s | 6.0 | 16.5 | 17.0 | 19.0 | 31.4 | 60.0 |

`rtspsrc` wraps the same jitter buffer with a default `latency` of 2000 ms; the viewer passes its
own value down.

The tuned RTSP figures are one frame period, not the 5.0 ms of raw UDP: 33.5 ms at 30
frames/s (period 33.3 ms) and 16.5 ms at 60 (period 16.7 ms). That points at the test server
rather than at the protocol or the viewer: gst-rtsp-server sends through synchronised sinks and a
live source declares one frame of latency, so each frame would leave the server one frame period
after its timestamp. The 60 frames/s row is there to check that reading: halving the period
halves the figure. A camera's RTSP server has its own behaviour; this one says nothing about it.

## Picture size and frame rate

| Configuration | min | p50 | p95 | p99 | max | frames/s |
|---|---:|---:|---:|---:|---:|---:|
| 640 x 360, 30 frames/s, 1.5 Mbit/s | 1.3 | 2.0 | 2.5 | 15.0 | 29.8 | 30.0 |
| 1280 x 720, 30 frames/s, 4 Mbit/s | 3.4 | 5.0 | 6.5 | 14.0 | 63.0 | 30.0 |
| 1280 x 720, 60 frames/s, 6 Mbit/s | 3.1 | 4.5 | 6.0 | 14.5 | 31.4 | 60.0 |
| 1920 x 1080, 30 frames/s, 8 Mbit/s | 6.0 | 8.5 | 11.0 | 34.0 | 61.0 | 30.0 |

With nothing waiting, latency is processing time: it grows with the number of pixels
(2.0 ms at 640 x 360, 5.0 ms at 1280 x 720, 8.5 ms at 1920 x 1080), and the tails grow
with how busy the two cores are.

## An imperfect link

| Link and settings | p50 | p95 | max | decoded | damaged | never arrived | packets lost |
|---|---:|---:|---:|---:|---:|---:|---:|
| clean link, immediate, jitter buffer 20 ms | 5.0 | 6.0 | 50.6 | 600 | 0 | 0 | 0 |
| 2 % packet loss, immediate, jitter buffer 20 ms | 5.5 | 39.0 | 78.3 | 597 | 136 | 4 | 210 |
| 0-30 ms delay, order kept, immediate, jitter buffer 20 ms | 34.0 | 36.5 | 91.4 | 600 | 0 | 0 | 0 |
| 0-30 ms delay, reordering, immediate, jitter buffer 0 ms | - | - | - | 2 | 0 | 0 | 4836 |
| 0-30 ms delay, reordering, immediate, jitter buffer 50 ms | 34.0 | 36.5 | 50.1 | 597 | 1 | 3 | 32 |
| 0-30 ms delay, reordering, immediate, jitter buffer 100 ms | 34.0 | 35.5 | 56.6 | 600 | 0 | 0 | 0 |
| 0-30 ms delay, reordering, paced, jitter buffer 50 ms | 53.5 | 54.0 | 85.2 | 596 | 34 | 4 | 37 |

"Damaged" counts decoded frames whose timestamp was unreadable or stale (the decoder concealed a
loss in at least the top-left corner; damage elsewhere in the picture is not counted). "Never
arrived" counts frame numbers skipped between two readable stamps, so on a stream with few
readable stamps it is a lower bound. "Packets lost" is the jitter buffer's count of packets it
gave up waiting for; packets that arrive after it has moved on are counted by the jitter buffer as
late, a separate counter that the viewer does not read.

* **Loss.** There is no retransmission in plain RTP over UDP, so 2 % loss damages pictures
  whatever the viewer does: here 136 of 597 decoded frames, because a damaged picture
  is the reference for the following ones until the next key frame. What the viewer controls is
  that the delay stays bounded: the median barely moves (5.5 ms against 5.0 ms on the clean
  link). The 95th percentile rises to 39.0 ms
  because a lost packet makes the jitter buffer hold back the packets behind it while it waits
  (up to its 20 ms), and a frame that lost its final packet is complete, as far as the
  depacketiser can tell, only when the next frame begins (a frame period, 33.3 ms, later).
* **Delay variation, order kept.** Every packet is delayed by a random 0 to 30 ms but none
  overtakes another. Nothing is lost; the latency is the link's delay plus the usual processing.
* **Reordering.** The same delays, but packets may overtake. Without a jitter buffer a packet
  that was overtaken is useless when it finally arrives: only 2 of about 600 frames could be
  decoded. (This row is a collapsed stream; its other columns vary widely from run to run.) With
  a 50 ms buffer the jitter buffer gave up on 32 packets (frames damaged: 1, never arrived: 3);
  with 100 ms on 0 (0, 0); paced at 50 ms on 37 (34, 4), at a median of 53.5 ms.

50 ms is only 20 ms more than the largest delay the simulated link adds, and this VM stalls for
longer than that now and then (see the maxima), which is the likely reason a 50 ms buffer still
gives up on some packets here while 100 ms does not. The practical reading: set the jitter buffer
from the link's reordering, not from its delay, and leave headroom.

## A machine that cannot keep up

| Link and settings | p50 | p95 | max | decoded | damaged | never arrived | packets lost |
|---|---:|---:|---:|---:|---:|---:|---:|
| decoder too slow (45 ms per frame), GStreamer defaults | 3875.0 | > 5000 | 6665.1 | 432 | 0 | 0 | 0 |
| decoder too slow (45 ms per frame), this viewer | 396.0 | 565.5 | 582.5 | 432 | 209 | 176 | 0 |

The decoder is followed by `identity sleep-time=45000`: 45 ms per frame, more than the 33.3 ms
between frames, so the receiver can never catch up. This is what an overloaded ground-station
computer, or one that has started swapping, looks like to the video path.

* **Defaults.** Nothing is ever dropped. Every second the picture falls about a third of a second
  further behind; the median over the run is 3875 ms and the oldest frame shown was 6665 ms
  old. For a pilot this is a dangerous way to fail, because the picture looks perfect.
* **This viewer.** At most 500 ms of compressed video may wait in front of the decoder; beyond
  that the oldest frame is discarded. The oldest frame whose timestamp could be read was 583 ms
  old. The cost is that a discarded frame was a reference for the ones after it: 209 of 432
  decoded frames were damaged and 176 never arrived. Discarding up to the next key frame instead would give clean
  pictures at a lower frame rate; that is the next thing to build.

## Recovery after a stall

The viewer process is stopped for 150 ms with `SIGSTOP` halfway through a run, which is what a
busy ground-station computer does to it for real. Packets pile up in the socket buffer meanwhile.

| Playout | latency before | worst frame | frames until back to normal | frames damaged or missing |
|---|---:|---:|---:|---:|
| immediate | 4.6 ms | 127 ms | 4 | 0 |
| paced | 22.4 ms | 160 ms | 30 | 0 |

![Per-frame latency after a 150 ms freeze](img/stall-recovery.png)

* **Immediate:** the decoder works through the backlog in a burst, each decoded frame replaces
  the previous one, and normal latency is back after 4 frames.
* **Paced:** it takes 30 frames, 1.0 s of video, before the delay is back to normal. The cause
  is in the jitter buffer, and its debug log (`GST_DEBUG=rtpjitterbuffer:5`) shows it: the first
  packet after the freeze arrives later than its output time plus `latency`, the jitter buffer
  concludes that the sender paused ("reset jitterbuffer and discard") and resets its estimate of
  the sender's clock ("reset skew correction"). Until the estimate has settled again, every frame
  is scheduled late. The same reset happens in immediate mode, where nothing reads the schedule.

In both modes nothing was damaged or lost (last column).

### Why `drop-on-latency` is not used

The usual advice for keeping a receiver from falling behind is `drop-on-latency=true` on the
jitter buffer, and the first version of this pipeline had it. It discards the oldest packets
whenever the buffer holds more than `latency` of stream, which is exactly what the burst after a
stall looks like. The same 150 ms freeze, with and without it (`--drop-on-latency` exists only
for this comparison):

| Jitter buffer | frames damaged | frames that never arrived | packets reported lost |
|---|---:|---:|---:|
| `latency=20` (the viewer's setting) | 0, 0, 0 | 0, 0, 0 | 0, 0, 0 |
| `latency=20 drop-on-latency=true` | 18, 18, 19 | 3, 3, 1 | 0, 0, 0 |

With the option, 3 of 3 runs lost frames to the freeze, up to 21 damaged or missing in one run
(how many depends on where in the group of pictures it lands and on thread timing), although
no packet was lost on the link and the jitter buffer reports none: the packets were delivered and
then thrown away. Without it the same freeze costs a moment of delay and nothing else. What
`drop-on-latency` was there to prevent, a delay that grows without bound, is handled by the queue
of compressed frames in front of the decoder (see "A machine that cannot keep up"), which only
acts when half a second has piled up.

## What is not measured

* The camera: exposure, sensor read-out and the ISP happen before the frame reaches the encoder.
* The display: after the buffer swap come the compositor, the scan-out and the panel's response.
  The viewer's "to display" figure stops at the swap, and here it was measured only with software
  rendering.
* A real radio link: loss there is bursty and correlated, not independent per packet as in `netsim`.
* Hardware encoders and decoders, which have their own pipeline delays.
* Two machines: sender and viewer shared one clock and one pair of cores.
