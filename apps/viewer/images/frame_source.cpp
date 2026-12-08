#include "frame_source.h"

#include <QFile>
#include <QFileInfo>

#include <HolonightFileBrowser/preview/image_limits.h>
#include <utility>

namespace {
using namespace HolonightImages;

class GifFrameSource final : public FrameSource {
 public:
  explicit GifFrameSource(QString runtimeDirectory) : runtime_directory_(std::move(runtimeDirectory)) {}

  FrameResult open(const QString& path, const std::atomic_bool& cancelled) override {
    if (!owner_) {
      // Construction selects the first generation. Each later open reselects it.
      owner_.emplace(runtime_directory_);
    } else {
      owner_->refresh();
    }
    auto lease = owner_->acquire();
    if (owner_->launchesDisabled()) {
      return {.status = FrameResult::Status::RuntimeFailure, .runtime = RuntimeStatus::CleanupFailure};
    }
    if (!lease && !runtime_directory_.isEmpty() && QFileInfo::exists(runtime_directory_ + "/current")) {
      return {.status = FrameResult::Status::RuntimeFailure, .runtime = RuntimeStatus::Unavailable};
    }
    if (!lease.supportsGifSessions()) {
      return {.status = FrameResult::Status::Unavailable};
    }
    QFile file(path);
    if (cancelled.load() || !QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly)) {
      return {};
    }
    session_ = std::make_unique<GifSession>(std::move(lease));
    return readFirst(session_->open(file, kRasterLimits, cancelled), cancelled);
  }

  FrameResult readFrame(const std::atomic_bool& cancelled) override {
    auto reply = session_->nextFrame(cancelled);
    if (reply.runtime != RuntimeStatus::Success) {
      return {.status = FrameResult::Status::RuntimeFailure, .runtime = reply.runtime};
    }
    if (!reply.result) {
      return {};
    }
    switch (reply.result->status) {
      case GifFrameStatus::Frame:
        reply.result->image.convertTo(QImage::Format_ARGB32_Premultiplied);
        return {
            .status = FrameResult::Status::Ok,
            .image = std::move(reply.result->image),
            .delay_ms = reply.result->delayMilliseconds,
        };
      case GifFrameStatus::End:
        return {.status = FrameResult::Status::EndOfSequence};
      case GifFrameStatus::Damaged:
        return {};
    }
    Q_UNREACHABLE();
  }

  FrameResult restart(const std::atomic_bool& cancelled) override {
    return readFirst(session_->restart(cancelled), cancelled);
  }

  [[nodiscard]] std::optional<quint16> loopDeclaration() const override { return loop_declaration_; }

  RuntimeStatus close() override {
    if (!session_) {
      return RuntimeStatus::Success;
    }
    const auto status = session_->close().runtime;
    session_.reset();
    return status;
  }

 private:
  FrameResult readFirst(const IsolatedResult<GifInfo>& reply, const std::atomic_bool& cancelled) {
    if (reply.runtime != RuntimeStatus::Success) {
      return {.status = FrameResult::Status::RuntimeFailure, .runtime = reply.runtime};
    }
    if (!reply.result || reply.result->outcome != Outcome::Success) {
      return {};
    }
    loop_declaration_ = reply.result->loopDeclaration;
    auto first = readFrame(cancelled);
    if (first.status == FrameResult::Status::EndOfSequence) {
      return {};
    }
    return first;
  }

  QString runtime_directory_;
  std::optional<RuntimeOwner> owner_;
  std::unique_ptr<GifSession> session_;
  std::optional<quint16> loop_declaration_;
};
}  // namespace

std::unique_ptr<FrameSource> makeGifFrameSource(const QString& runtimeDirectory) {
  return std::make_unique<GifFrameSource>(runtimeDirectory);
}
