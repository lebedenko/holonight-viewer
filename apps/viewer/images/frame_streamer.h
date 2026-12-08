#pragma once

#include "frame_source.h"

struct StreamEvent {
  enum class Kind : std::uint8_t { Opened, Frame, End, Failed };
  Kind kind = Kind::Failed;
  quint64 generation = 0;
  QImage image = {};  // Opened carries a replacement only when frame zero differs.
  int delay_ms = 0;
  std::optional<quint16> loop_declaration = std::nullopt;
  int frame_count = 0;  // Known at clean exhaustion.
  FrameResult::Status failure = FrameResult::Status::Damaged;
  HolonightImages::RuntimeStatus runtime = HolonightImages::RuntimeStatus::Success;
};

// Executes commands against one FrameSource on the animation thread.
class FrameStreamer {
 public:
  using Deliver = std::function<void(StreamEvent)>;
  FrameStreamer(FrameSourceFactory factory, std::shared_ptr<std::atomic<quint64>> current, Deliver deliver);
  void open(quint64 generation, const QString& path, QImage displayed, std::shared_ptr<std::atomic_bool> cancelled);
  void readNext(quint64 generation);
  void rewind(quint64 generation);
  void close();
  void retire();

 private:
  [[nodiscard]] bool stale(quint64 generation) const { return current_->load() != generation; }
  void deliverFrame(quint64 generation, FrameResult frame);
  void fail(quint64 generation, FrameResult frame);
  FrameSourceFactory factory_;
  std::shared_ptr<std::atomic<quint64>> current_;
  Deliver deliver_;
  std::unique_ptr<FrameSource> source_;
  std::shared_ptr<std::atomic_bool> cancelled_;
  int frames_read_ = 0;
};
