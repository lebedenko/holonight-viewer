#pragma once

#include <QImage>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <holonight_images/isolated.h>
#include <memory>
#include <optional>

struct FrameResult {
  enum class Status : std::uint8_t { Ok, EndOfSequence, Damaged, Unavailable, RuntimeFailure };
  Status status = Status::Damaged;
  QImage image = {};
  int delay_ms = 0;
  HolonightImages::RuntimeStatus runtime = HolonightImages::RuntimeStatus::Success;
};

// Sequential access to one captured GIF. All operations run on the animation thread.
class FrameSource {
 public:
  FrameSource() = default;
  FrameSource(const FrameSource&) = delete;
  FrameSource& operator=(const FrameSource&) = delete;
  FrameSource(FrameSource&&) = delete;
  FrameSource& operator=(FrameSource&&) = delete;
  virtual ~FrameSource() = default;
  virtual FrameResult open(const QString& path, const std::atomic_bool& cancelled) = 0;
  virtual FrameResult readFrame(const std::atomic_bool& cancelled) = 0;
  virtual FrameResult restart(const std::atomic_bool& cancelled) = 0;
  [[nodiscard]] virtual std::optional<quint16> loopDeclaration() const = 0;
  virtual HolonightImages::RuntimeStatus close() = 0;
};

using FrameSourceFactory = std::function<std::unique_ptr<FrameSource>()>;
std::unique_ptr<FrameSource> makeGifFrameSource(const QString& runtimeDirectory);

// Browsers treat delays of 10 ms or less as 100 ms.
constexpr int clampFrameDelay(int rawMs) { return rawMs <= 10 ? 100 : rawMs; }

struct LoopPolicy {
  static LoopPolicy fromDeclaration(std::optional<quint16> declaration) {
    return {.infinite = declaration == 0, .total_plays = 1 + declaration.value_or(0)};
  }
  bool infinite = false;
  int total_plays = 1;
  [[nodiscard]] bool morePlays(int playsDone) const { return infinite || playsDone < total_plays; }
};
