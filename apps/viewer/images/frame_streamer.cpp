#include "frame_streamer.h"

#include <utility>

FrameStreamer::FrameStreamer(FrameSourceFactory factory, std::shared_ptr<std::atomic<quint64>> current, Deliver deliver)
    : factory_(std::move(factory)), current_(std::move(current)), deliver_(std::move(deliver)) {}

void FrameStreamer::open(quint64 generation, const QString& path, QImage displayed,
                         std::shared_ptr<std::atomic_bool> cancelled) {
  if (stale(generation)) {
    return;
  }
  close();
  if (!source_) {
    source_ = factory_();
  }
  cancelled_ = std::move(cancelled);
  auto first = source_->open(path, *cancelled_);
  if (stale(generation)) {
    return;
  }
  if (first.status != FrameResult::Status::Ok || first.image.size() != displayed.size()) {
    if (first.status == FrameResult::Status::Ok) {
      first = {};
    }
    fail(generation, std::move(first));
    return;
  }
  if (first.image == displayed) {
    first.image = {};
  }
  displayed = {};
  frames_read_ = 1;
  deliver_({
      .kind = StreamEvent::Kind::Opened,
      .generation = generation,
      .image = std::move(first.image),
      .delay_ms = first.delay_ms,
      .loop_declaration = source_->loopDeclaration(),
  });
  readNext(generation);
}

void FrameStreamer::readNext(quint64 generation) {
  if (cancelled_ && !stale(generation)) {
    deliverFrame(generation, source_->readFrame(*cancelled_));
  }
}

void FrameStreamer::rewind(quint64 generation) {
  if (cancelled_ && !stale(generation)) {
    frames_read_ = 0;
    deliverFrame(generation, source_->restart(*cancelled_));
  }
}

void FrameStreamer::close() {
  if (cancelled_) {
    source_->close();
    cancelled_.reset();
  }
}

void FrameStreamer::retire() {
  close();
  source_.reset();
}

void FrameStreamer::fail(quint64 generation, FrameResult frame) {
  const auto cleanup = source_->close();
  cancelled_.reset();
  if (stale(generation)) {
    return;
  }
  if (cleanup != HolonightImages::RuntimeStatus::Success) {
    frame.status = FrameResult::Status::RuntimeFailure;
    frame.runtime = cleanup;
  }
  deliver_(
      {.kind = StreamEvent::Kind::Failed, .generation = generation, .failure = frame.status, .runtime = frame.runtime});
}

void FrameStreamer::deliverFrame(quint64 generation, FrameResult frame) {
  if (stale(generation)) {
    return;
  }
  switch (frame.status) {
    case FrameResult::Status::Ok:
      ++frames_read_;
      deliver_({
          .kind = StreamEvent::Kind::Frame,
          .generation = generation,
          .image = std::move(frame.image),
          .delay_ms = frame.delay_ms,
      });
      return;
    case FrameResult::Status::EndOfSequence:
      if (frames_read_ == 1) {
        const auto cleanup = source_->close();
        cancelled_.reset();
        if (cleanup != HolonightImages::RuntimeStatus::Success) {
          fail(generation, {.status = FrameResult::Status::RuntimeFailure, .runtime = cleanup});
          return;
        }
      }
      if (!stale(generation)) {
        deliver_({.kind = StreamEvent::Kind::End, .generation = generation, .frame_count = frames_read_});
      }
      return;
    default:
      fail(generation, std::move(frame));
      return;
  }
}
