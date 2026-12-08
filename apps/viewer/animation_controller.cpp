#include "animation_controller.h"

#include "frame_streamer.h"

#include <QMetaObject>

#include <HolonightFileBrowser/preview/runtime_options.h>
#include <algorithm>

AnimationController::AnimationController(std::unique_ptr<PlaybackClock> clock, FrameSourceFactory factory,
                                         Execution execution, QObject* parent)
    : QObject(parent), clock_(std::move(clock)), execution_(execution) {
  clock_->setWakeHandler([this] { tryAdvance(); });
  streamer_ = std::make_unique<FrameStreamer>(std::move(factory), generation_, [this](StreamEvent event) {
    if (execution_ == Execution::Inline) {
      handle(std::move(event));
      return;
    }
    QMetaObject::invokeMethod(
        this, [this, event = std::move(event)] mutable { handle(std::move(event)); }, Qt::QueuedConnection);
  });
  if (execution_ == Execution::Threaded) {
    context_ = new QObject;
    context_->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, context_, [this] { streamer_->retire(); }, Qt::DirectConnection);
    connect(&thread_, &QThread::finished, context_, &QObject::deleteLater);
  }
}

AnimationController::~AnimationController() {
  cancelSession();
  thread_.quit();
  thread_.wait();
  // A thread that never ran never fired the deleteLater connection.
  delete context_.data();
  if (execution_ == Execution::Inline) {
    streamer_->retire();
  }
}

void AnimationController::command(std::function<void(FrameStreamer&, quint64)> action) {
  const auto generation = generation_->load();
  if (execution_ == Execution::Inline) {
    action(*streamer_, generation);
    return;
  }
  if (!thread_.isRunning()) {
    thread_.start();
  }
  QMetaObject::invokeMethod(
      context_,
      [streamer = streamer_.get(), action = std::move(action), generation] mutable { action(*streamer, generation); },
      Qt::QueuedConnection);
}

void AnimationController::resetSession() {
  clock_->disarm();
  active_ = false;
  animated_ = false;
  failed_ = false;
  finished_ = false;
  user_paused_ = false;
  running_ = false;
  end_pending_ = false;
  loop_ = {};
  frame_count_ = 0;
  frame_index_ = 0;
  read_index_ = 1;
  plays_done_ = 1;
  remaining_ = 0;
  next_.reset();
  notice_.clear();
  publish();
}

void AnimationController::cancelSession() {
  generation_->fetch_add(1);
  if (cancelled_) {
    cancelled_->store(true);
    cancelled_.reset();
  }
}

void AnimationController::start(const QString& path, const QImage& displayed) {
  if (shut_down_) {
    return;
  }
  cancelSession();
  resetSession();
  active_ = true;
  start_ms_ = clock_->nowMs();
  cancelled_ = std::make_shared<std::atomic_bool>(false);
  command([path, displayed = QImage(displayed), cancelled = cancelled_](FrameStreamer& streamer,
                                                                        quint64 generation) mutable {
    streamer.open(generation, path, std::move(displayed), std::move(cancelled));
  });
}

void AnimationController::stop() {
  if (shut_down_) {
    return;
  }
  cancelSession();
  const bool was_active = active_;
  resetSession();
  if (was_active) {
    command([](FrameStreamer& streamer, quint64) { streamer.close(); });
  }
}

void AnimationController::shutdown() {
  if (shut_down_) {
    return;
  }
  shut_down_ = true;
  cancelSession();
  resetSession();
  if (execution_ == Execution::Inline) {
    streamer_->retire();
  }
  if (!thread_.isRunning()) {
    QMetaObject::invokeMethod(this, &AnimationController::shutdownFinished, Qt::QueuedConnection);
    return;
  }
  connect(&thread_, &QThread::finished, this, &AnimationController::shutdownFinished, Qt::QueuedConnection);
  thread_.quit();
}

void AnimationController::setSuspendedByModal(bool suspended) {
  if (suspended_by_modal_ == suspended) {
    return;
  }
  suspended_by_modal_ = suspended;
  recompute();
  publish();
}

void AnimationController::setSuspendedByWindow(bool suspended) {
  if (suspended_by_window_ == suspended) {
    return;
  }
  suspended_by_window_ = suspended;
  recompute();
  publish();
}

void AnimationController::toggle() {
  if (!canToggle()) {
    return;
  }
  if (finished_) {
    // Replay from frame 0; the last frame's delay has already elapsed.
    finished_ = false;
    end_pending_ = false;
    user_paused_ = false;
    plays_done_ = 1;
    read_index_ = 0;
    remaining_ = 0;
    next_.reset();
    command([](FrameStreamer& streamer, quint64 generation) { streamer.rewind(generation); });
  } else {
    user_paused_ = !user_paused_;
  }
  recompute();
  publish();
}

void AnimationController::arm() { clock_->arm(std::max<qint64>(0, deadline_ - clock_->nowMs())); }

void AnimationController::recompute() {
  const bool run = shouldRun();
  if (run == running_) {
    return;
  }
  running_ = run;
  if (run) {
    deadline_ = clock_->nowMs() + remaining_;
    arm();
    tryAdvance();
  } else {
    remaining_ = std::max<qint64>(0, deadline_ - clock_->nowMs());
    clock_->disarm();
  }
}

void AnimationController::fail(const StreamEvent& event) {
  failed_ = true;
  switch (event.failure) {
    case FrameResult::Status::Unavailable:
      notice_ = tr("GIF playback is unavailable");
      break;
    case FrameResult::Status::RuntimeFailure:
      notice_ = HolonightFileBrowser::imageRuntimeError(event.runtime);
      break;
    default:
      notice_ = tr("Playback stopped: damaged frame");
      break;
  }
  next_.reset();
  running_ = false;
  clock_->disarm();
  emit failureNoticeChanged(notice_);
}

void AnimationController::handle(StreamEvent event) {
  if (event.generation != generation_->load() || !active_) {
    return;
  }
  using Kind = StreamEvent::Kind;
  switch (event.kind) {
    case Kind::Opened:
      loop_ = LoopPolicy::fromDeclaration(event.loop_declaration);
      prime_deadline_ = (event.image.isNull() ? start_ms_ : clock_->nowMs()) + clampFrameDelay(event.delay_ms);
      if (!event.image.isNull()) {
        emit frameReady(event.image);
      }
      return;
    case Kind::Frame: {
      next_ = Pending{
          .image = std::move(event.image),
          .delay_ms = clampFrameDelay(event.delay_ms),
          .index = read_index_++,
          .ready_at = clock_->nowMs(),
      };
      if (!animated_) {
        animated_ = true;
        remaining_ = std::max<qint64>(0, prime_deadline_ - clock_->nowMs());
        recompute();
        publish();
      }
      tryAdvance();
      return;
    }
    case Kind::End: {
      frame_count_ = event.frame_count;
      if (!animated_) {
        active_ = false;
        publish();
        return;
      }
      if (loop_.morePlays(plays_done_)) {
        if (!loop_.infinite) {
          ++plays_done_;
        }
        read_index_ = 0;
        command([](FrameStreamer& streamer, quint64 generation) { streamer.rewind(generation); });
      } else {
        end_pending_ = true;
      }
      publish();
      tryAdvance();
      return;
    }
    case Kind::Failed:
      fail(event);
      publish();
      return;
  }
}

void AnimationController::tryAdvance() {
  if (advancing_) {
    advance_again_ = true;
    return;
  }
  advancing_ = true;
  advance_again_ = true;
  while (advance_again_) {
    advance_again_ = false;
    step();
  }
  advancing_ = false;
}

void AnimationController::step() {
  if (!running_ || clock_->nowMs() < deadline_) {
    return;
  }
  const auto now = clock_->nowMs();
  if (next_) {
    auto frame = std::move(*next_);
    next_.reset();
    auto next_deadline = deadline_ + frame.delay_ms;
    if (frame.ready_at > deadline_ || next_deadline < now) {
      next_deadline = now + frame.delay_ms;
    }
    deadline_ = next_deadline;
    frame_index_ = frame.index;
    arm();
    const auto generation = generation_->load();
    emit frameReady(frame.image);
    publish();
    if (generation == generation_->load()) {
      command([](FrameStreamer& streamer, quint64 current) { streamer.readNext(current); });
    }
    return;
  }
  if (end_pending_) {
    finished_ = true;
    end_pending_ = false;
    running_ = false;
    clock_->disarm();
    publish();
  }
}

void AnimationController::publish() {
  const Published current{
      .animated = animated(),
      .playing = playing(),
      .user_paused = userPaused(),
      .can_toggle = canToggle(),
      .frame_count = frameCount(),
      .notice = failureNotice(),
      .modal = suspendedByModal(),
      .window = suspendedByWindow(),
  };
  const bool state_changed = current != published_;
  const bool frame_changed = frame_index_ != published_frame_index_;
  published_ = current;
  published_frame_index_ = frame_index_;
  if (state_changed) {
    emit stateChanged();
  }
  if (frame_changed) {
    emit frameIndexChanged();
  }
}
