### Recovery after a 150 ms freeze of the viewer

| Playout | latency before | worst frame | frames until back to normal | frames damaged or missing |
|---|---:|---:|---:|---:|
| immediate | 4.6 ms | 127 ms | 4 | 0 |
| paced | 22.4 ms | 160 ms | 30 | 0 |

### The same freeze with and without drop-on-latency (immediate playout, 3 runs each)

| Jitter buffer | frames damaged | frames that never arrived | packets reported lost |
|---|---:|---:|---:|
| `latency=20` (the viewer's setting) | 0, 0, 0 | 0, 0, 0 | 0, 0, 0 |
| `latency=20 drop-on-latency=true` | 18, 18, 19 | 3, 3, 1 | 0, 0, 0 |

figure written to docs/img/stall-recovery.png
