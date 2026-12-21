# Linked SVG documents

## Ownership and failure

The decoder captures the main file once through File Browser Preview.
It leases one Images client for the entire load. A successful ordinary
256 × 256 preview needs no discovery. Only an Unsupported result with
LocalImageReference permits discovery and bounded relative acquisition.
A linked render must then supply the preview and validated fractional
geometry. Cancellation, rejected input or a runtime failure prevents
publication. A failed tentative paste preserves the current view.

Each successful open creates a new shared immutable source containing
the main bytes and a map of unique resource bytes. Its identity changes
even when only a resource changes. SVGs bypass the decoded image cache.
Refresh repeats acquisition. Replacement, failure and shutdown release
the document's ownership. Outstanding operations keep their own references.
Filesystem consistency checks detect observed changes but do not provide
an atomic multi-file snapshot.

## Rendering

An empty map selects ordinary isolated rendering. Linked operations require
`svgLinkedResources: 1`. Viewports additionally require `svgViewport: 1`.
Images checks capabilities and rejects missing support. Older compatible
runtimes can still handle ordinary documents. No filename or parser fallback
exists in the document, canvas or clipboard paths.

The canvas sends the physical viewport and document-to-device transform.
It clears the frame when source identity changes, reprojects it during
interaction and settles the latest request after 16 ms. Only a matching
generation and revision can supply pixels. Unverified worker cleanup remains
a failure even for superseded work.

Copy Image retains the source, intrinsic dimensions, orientation and shared
runtime selection at invocation. Each viewport and copy obtains a client
from that selection so protected generation changes apply between operations.
Clipboard rendering respects the 32,768 axis, 64 million pixel and 256 MiB
limits. Only successfully encoded PNG data replaces the clipboard.

## Qualification

Use a native Release build with the installed Images and File Browser
packages. Run the host lane against disposable protected generations,
including rollback, concurrent linked copying, selector failure and recovery.
Exercise missing, invalid and older runtimes separately. Run installed and
relocated probes. Compare fit, 32× zoom, pan, rotation and resize pixels with
the test-only Qt renderer at 1× and 1.6×. Independent solid-color fixtures
check retained pixels across replacement, deletion and refresh.

Trace caller and helper file operations separately. The two successful
loads in LinkedSvgRetainsPixelsUntilExplicitReload made four resource
opens, one read and one revalidation per load. All ten rendering and
discovery helpers exited successfully without accessing the original paths.

## Native measurements

RealWindowAcceptance and LinkedWindowAcceptance run 20 trials per fixture
and scale in an 800 × 560 offscreen window. The linked fixtures use one
512 × 256 PNG, eight references to that PNG, or eight distinct PNGs.
The first settled frame includes the ordinary preview attempt, discovery,
acquisition, linked preview and viewport. Subsequent zoom, pan and clipboard
operations use one worker each. Timed trials therefore launch seven workers
each, excluding separate rotation, resize and cancellation checks.

Values below are median / p95 milliseconds. Link-time instrumentation in
the local qualification build timed the installed calls. Acquisition excludes
discovery. The viewport column measures the initial render call. Open, zoom
and pan end at frame swap. Copy ends after clipboard publication. Peak is the
largest observed worker scope memory per trial in MiB. Retained bytes count
the parent's immutable XML and unique encoded resources, excluding allocator
overhead and displayed images.

| Scale | Fixture | Capture | Ordinary preview attempt | Discovery | Acquisition | Linked preview | Viewport |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1× | simple | 0.011 / 0.018 | 49.781 / 57.482 | 50.301 / 57.841 | 0.046 / 0.058 | 62.181 / 67.715 | 42.576 / 49.088 |
| 1× | repeated | 0.011 / 0.016 | 50.861 / 55.447 | 51.978 / 58.331 | 0.043 / 0.050 | 70.030 / 85.532 | 84.169 / 90.312 |
| 1× | multi | 0.014 / 0.017 | 50.592 / 54.252 | 50.102 / 57.838 | 0.089 / 0.122 | 72.687 / 79.962 | 83.998 / 93.504 |
| 1.6× | simple | 0.012 / 0.019 | 52.056 / 57.070 | 52.902 / 60.014 | 0.050 / 0.058 | 64.562 / 72.731 | 49.622 / 53.108 |
| 1.6× | repeated | 0.013 / 0.021 | 52.479 / 55.958 | 52.131 / 60.221 | 0.049 / 0.061 | 72.309 / 84.765 | 102.830 / 110.992 |
| 1.6× | multi | 0.011 / 0.017 | 50.386 / 60.152 | 53.539 / 57.844 | 0.094 / 0.116 | 74.158 / 85.865 | 101.891 / 115.223 |

| Scale | Fixture | Open | Zoom | Pan | Copy | Peak MiB | Retained bytes |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1× | simple | 236.51 / 267.13 | 73.54 / 95.99 | 82.36 / 83.55 | 71.95 / 82.37 | 10.205 / 10.715 | 1340 |
| 1× | repeated | 292.13 / 312.20 | 118.14 / 139.60 | 134.88 / 145.38 | 92.45 / 112.77 | 11.883 / 12.254 | 1786 |
| 1× | multi | 294.94 / 311.10 | 118.07 / 139.33 | 135.18 / 145.87 | 102.59 / 113.12 | 11.801 / 12.523 | 10205 |
| 1.6× | simple | 263.50 / 279.30 | 92.12 / 110.47 | 94.16 / 107.74 | 85.03 / 95.82 | 16.711 / 17.480 | 1340 |
| 1.6× | repeated | 317.36 / 345.24 | 145.87 / 161.23 | 148.92 / 159.47 | 94.05 / 105.88 | 16.723 / 17.078 | 1786 |
| 1.6× | multi | 320.71 / 353.83 | 142.37 / 151.56 | 153.37 / 168.60 | 94.44 / 105.50 | 16.869 / 17.484 | 10205 |

The local measurements used a protected runtime and serial test runs.
The self-contained matrix met the existing 250 ms open and 150 ms zoom
and pan gates. Across both scales its highest p95 values were 214.89 ms
for opening, 133.69 ms for zoom and 136.62 ms for pan. Linked timings
are reported separately because opening requires extra isolated operations.
No interaction repeated discovery or filesystem acquisition.
