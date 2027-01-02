#include "image_loader.h"

#include <QFileInfo>
#include <QMetaObject>

#include <utility>

ImageLoader::ImageLoader(Decoder decoder, qint64 retainedBytes, QObject* parent)
    : QObject(parent), worker_(new QObject), decoder_(std::move(decoder)), retained_budget_(retainedBytes) {
  worker_->moveToThread(&thread_);
  connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
  connect(&thread_, &QThread::finished, this, &ImageLoader::shutdownFinished);
  thread_.start();
}

ImageLoader::~ImageLoader() {
  cancel();
  thread_.quit();
  thread_.wait();
}

void ImageLoader::submit(Request request) {
  if (stopping_) {
    return;
  }
  switch (request.kind) {
    case Kind::Foreground:
      cancel();
      pending_ = std::move(request);
      break;
    case Kind::Tentative:
      if (pending_ && pending_->kind == Kind::Prefetch) {
        pending_.reset();
      }
      if (cancellation_ && active_ != Kind::Foreground) {
        cancellation_->store(true);
      }
      tentative_ = std::move(request);
      break;
    case Kind::Prefetch:
      if (hasPending() || (busy_ && active_ != Kind::Prefetch)) {
        return;
      }
      pending_ = std::move(request);
      break;
  }
  startPending();
}

void ImageLoader::cancel() {
  pending_.reset();
  tentative_.reset();
  if (cancellation_) {
    cancellation_->store(true);
  }
}

void ImageLoader::cancelTentative() {
  tentative_.reset();
  if (cancellation_ && active_ == Kind::Tentative) {
    cancellation_->store(true);
  }
}

void ImageLoader::startPending() {
  if (busy_ || delivering_ || !hasPending() || stopping_) {
    return;
  }
  auto& next = pending_ ? pending_ : tentative_;
  const auto request = std::move(*next);
  next.reset();
  busy_ = true;
  active_ = request.kind;
  cancellation_ = std::make_shared<std::atomic_bool>(false);
  const auto cancel = cancellation_;
  QMetaObject::invokeMethod(worker_, [this, request, cancel] { decodeRequest(request, cancel); }, Qt::QueuedConnection);
}

void ImageLoader::decodeRequest(Request request, const std::shared_ptr<std::atomic_bool>& cancel) {
  if (request.kind == Kind::Tentative) {
    DecodeResult result;
    const QFileInfo info(request.url.toLocalFile());
    if (!cancel->load() && info.isFile() && info.isReadable()) {
      request.identity = DecodedImageCache::metadata(request.url).identity;
      result = decoder_(request.url, *cancel);
    }
    QMetaObject::invokeMethod(
        this,
        [this, request, result = std::move(result), cancelled = cancel->load()] mutable {
          complete(request, std::move(result), cancelled);
        },
        Qt::QueuedConnection);
    return;
  }
  if (worker_cache_epoch_ != request.cache_epoch) {
    cache_.clear();
    displayed_.reset();
    worker_cache_epoch_ = request.cache_epoch;
  }
  auto entry = cache_.take(request.url);
  if (request.kind != Kind::Prefetch && displayed_) {
    cache_.put(std::move(*displayed_));
    displayed_.reset();
  }
  DecodeResult result;
  if (entry) {
    result.outcome = HolonightImages::Outcome::Success;
    result.image = entry->image;
    result.information = entry->information;
  } else {
    entry = DecodedImageCache::metadata(request.url);
    result = decoder_(request.url, *cancel);
    entry->image = result.image;
    entry->information = result.information;
  }
  const bool gif = result.information.format == QLatin1String("GIF");
  if (request.kind != Kind::Prefetch) {
    // Playback holds the displayed frame and one look-ahead; the cache gets what remains of the shared budget.
    // A neighbor's format and size must never change the foreground reservation.
    cache_.setLimit(retained_budget_ - ((gif ? 2 : 1) * result.image.sizeInBytes()));
  }
  if (!cancel->load() && result.cacheable()) {
    if (request.kind == Kind::Prefetch || gif) {
      // Frame zero may be reused, but it must fit in the LRU rather than stay alive as an extra displayed frame.
      cache_.put(std::move(*entry));
    } else {
      displayed_ = std::move(entry);
    }
  }
  if (request.kind == Kind::Prefetch && result.runtime == HolonightImages::RuntimeStatus::Success) {
    result = {};
  }
  QMetaObject::invokeMethod(
      this,
      [this, request, result = std::move(result), cancelled = cancel->load()] mutable {
        complete(request, std::move(result), cancelled);
      },
      Qt::QueuedConnection);
}

void ImageLoader::retainTentative(const Request& request, const DecodeResult& result, quint64 epoch) {
  if (stopping_ || !result.successful()) {
    return;
  }
  CachedImage entry{
      .url = request.url,
      .identity = request.identity,
      .image = result.image,
      .information = result.information,
  };
  QMetaObject::invokeMethod(
      worker_,
      [this, epoch, entry = std::move(entry)] mutable {
        cache_.clear();
        displayed_.reset();
        worker_cache_epoch_ = epoch;
        const bool gif = entry.information.format == QLatin1String("GIF");
        cache_.setLimit(retained_budget_ - ((gif ? 2 : 1) * entry.image.sizeInBytes()));
        if (!entry.image.isNull() && DecodedImageCache::valid(entry)) {
          if (gif) {
            cache_.put(std::move(entry));
          } else {
            displayed_ = std::move(entry);
          }
        }
      },
      Qt::QueuedConnection);
}

void ImageLoader::complete(const Request& request, DecodeResult result, bool cancelled) {
  busy_ = false;
  cancelled = cancelled || (cancellation_ && cancellation_->load());
  cancellation_.reset();
  if (stopping_) {
    thread_.quit();
    return;
  }
  cancelled = cancelled || result.cancelled();
  if (cancelled && result.runtime != HolonightImages::RuntimeStatus::CleanupFailure) {
    result = {};
    result.outcome = HolonightImages::Outcome::Cancelled;
  }
  delivering_ = true;
  emit completed(request, std::move(result));
  delivering_ = false;
  startPending();
}

void ImageLoader::shutdown() {
  if (stopping_) {
    return;
  }
  stopping_ = true;
  cancel();
  if (!busy_) {
    thread_.quit();
  }
}
