# Viewer architecture improvements

## Intent

Keep direct opening responsive and predictable while the user navigates, validates a
clipboard path, or waits for a desktop picker. Preserve the installed provider
contracts, image limits, visual design, and shortcuts. All interfaces below are
private to Viewer.

## Scheduling and ownership

The GUI thread assigns independent foreground and validation IDs. The loader runs
one decode at a time. A foreground submission cancels active work and replaces
all queued work. A paste supersedes validation and speculation while preserving
an active or pending foreground. Prefetch may occupy the foreground slot only
when neither higher priority has work. The completion signal runs with the worker
marked idle and dispatch inhibited. After all handlers return, the loader starts
the foreground first, then validation. Shutdown cancels and drains the active
worker. Cleanup failure takes precedence over ordinary cancellation.

Only a current successful paste starts a document transition. Its result supplies
the pixels without another decode. The worker records device, inode, size and
high-resolution modification time before validation. Adoption queues a new cache
epoch, verifies that identity on the worker and skips changed sources. Cache hits
recheck the same identity. The two-entry LRU stays within 128 MiB and shares the
512 MiB budget with displayed pixels and GIF look-ahead. Directory scans pass
their owning cancellation token through to the provider.

## Interaction and presentation

ViewerController gates grid input on mode, modal state and scan status, and
cancels validation for accepted input. GridSelectionController computes moves,
retains the URL across scans and falls back to the nearest available row.
An explicit reveal request scrolls an unchanged boundary selection into view.
The picker watches owner changes for the lifetime of one portal call. Losing the
owner before acknowledgement opens the fallback. Losing it afterwards ends the
request through the recovery dialog. A healthy picker has no response deadline.

ImageDocument clears old pixels before committing new ones, including equal-sized
replacements. Selection, state, information, browsing and orientation have separate
notifications. Decoded dimensions also notify transformed bindings. Frame swaps
notify pixel and frame consumers only. Directory changes and grid entry reconcile
the grid. The aggregate change signal remains for private consumers. Information
sections and rows are formatted lazily per metadata revision. QML owns persistent
strip items, conditional visibility, wrapping and popup lifetime.

ImageDocument owns SVG source identity, runtime selection and errors. ImageCanvas
takes a shared runtime reference for each render and owns transforms, viewport
requests and painting. Unchanged pan and zoom leave the request revision alone.
Leaving fit mode is a change even at equal scale. Explicit refresh, resizing,
orientation, display scale, 16 ms debounce, cancellation, stale reply rejection
and fallback reprojection retain their existing behavior.

## Acceptance

- Block the first decode, replace it, then fail or cancel a paste. The replacement
  reaches Ready. Verify single-decode adoption and a cache miss after replacement.
- Test pointer and key cancellation, rescan selection, boundary scrolling, portal
  disappearance, replacement, delayed responses and a successful retry.
- Count notifications, verify equal-sized resets and check that frame, playback
  and zoom changes preserve metadata objects both visible and hidden.
- Verify clamped pan and zoom, fitted SVG revision stability, real pixel changes,
  linked SVGs, cancellation and shutdown in portable, isolated and sanitizer lanes.
- Compare separate Release runs for navigation, folders, large images and GIFs.
  Require profiling and a separate design review before changing worker lifetime,
  extracting a renderer, switching to the scene graph or indexing folder URLs.
  Native Wayland pointer and focus checks remain manual.
