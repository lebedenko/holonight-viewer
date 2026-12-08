// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QFutureWatcher>
#include <QtConcurrentRun>

#include <functional>
#include <optional>
#include <utility>

template <typename Request, typename Result>
class Scheduler {
 public:
  using Render = std::function<Result(const Request&, const std::atomic_bool&)>;
  using Present = std::function<void(const Request&, Result, bool)>;
  Scheduler(Render render, Present present) : render_(std::move(render)), present_(std::move(present)) {
    QObject::connect(&watcher_, &QFutureWatcher<Result>::finished, &watcher_, [this] {
      auto completed = std::exchange(active_, std::nullopt);
      auto result = watcher_.result();
      present_(*completed, std::move(result), cancelled_.load());
      start();
    });
  }

  ~Scheduler() {
    cancel();
    watcher_.waitForFinished();
  }

  void cancel() {
    pending_.reset();
    cancelled_.store(true);
  }

  void submit(Request request) {
    cancel();
    pending_ = std::move(request);
    start();
  }

  bool idle() const { return !active_ && !pending_; }

 private:
  void start() {
    if (active_ || !pending_) {
      return;
    }
    active_ = std::exchange(pending_, std::nullopt);
    cancelled_.store(false);
    watcher_.setFuture(QtConcurrent::run([this, request = *active_] { return render_(request, cancelled_); }));
  }

  Render render_;
  Present present_;
  std::optional<Request> pending_;
  std::optional<Request> active_;
  std::atomic_bool cancelled_{false};
  QFutureWatcher<Result> watcher_;
};
