#include "decoded_image_cache.h"

#include "local_url.h"

#include <QFile>

#include <algorithm>
#include <sys/stat.h>

CachedImage DecodedImageCache::metadata(const QUrl& url) {
  const auto normalized = normalizedLocalUrl(url);
  CachedImage entry;
  entry.url = normalized;
  struct stat info{};
  if (::stat(QFile::encodeName(normalized.toLocalFile()).constData(), &info) == 0 && S_ISREG(info.st_mode)) {
    entry.identity = {
        .device = info.st_dev,
        .inode = info.st_ino,
        .size = info.st_size,
        .modified = info.st_mtim.tv_sec,
        .nanoseconds = info.st_mtim.tv_nsec,
    };
  }
  return entry;
}
bool DecodedImageCache::valid(const CachedImage& entry) {
  return entry.identity.size >= 0 && metadata(entry.url).identity == entry.identity;
}
std::optional<CachedImage> DecodedImageCache::take(const QUrl& url) {
  const auto normalized = normalizedLocalUrl(url);
  for (auto it = entries_.begin(); it != entries_.end(); ++it) {
    if (it->url == normalized) {
      bytes_ -= it->image.sizeInBytes();
      auto entry = std::move(*it);
      entries_.erase(it);
      if (valid(entry)) {
        return entry;
      }
      return {};
    }
  }
  return {};
}
void DecodedImageCache::put(CachedImage entry) {
  const auto length = entry.image.sizeInBytes();
  if (entry.image.isNull() || length > limit_ || !valid(entry)) {
    return;
  }
  // Remove a duplicate without retaining a second copy of its storage.
  take(entry.url);
  while (!entries_.empty() && (entries_.size() >= 2 || bytes_ + length > limit_)) {
    bytes_ -= entries_.back().image.sizeInBytes();
    entries_.pop_back();
  }
  bytes_ += length;
  entries_.push_front(std::move(entry));
}
void DecodedImageCache::clear() {
  entries_.clear();
  bytes_ = 0;
}
void DecodedImageCache::setLimit(qint64 bytes) {
  limit_ = std::clamp<qint64>(bytes, 0, byteLimit);
  while (!entries_.empty() && bytes_ > limit_) {
    bytes_ -= entries_.back().image.sizeInBytes();
    entries_.pop_back();
  }
}
