#pragma once

#include "image_information.h"

#include <QImage>
#include <QUrl>
#include <QtTypes>

#include <list>
#include <optional>

struct FileIdentity {
  quint64 device = 0;
  quint64 inode = 0;
  qint64 size = -1;
  qint64 modified = 0;
  qint64 nanoseconds = 0;
  bool operator==(const FileIdentity&) const = default;
};

struct CachedImage {
  QUrl url;
  FileIdentity identity;
  QImage image;
  ImageInformation information;
};

// Used only on the decode worker. The front is the most recently used entry.
class DecodedImageCache {
 public:
  static constexpr qint64 byteLimit = 128 * 1024 * 1024;
  static CachedImage metadata(const QUrl& url);
  static bool valid(const CachedImage& entry);
  std::optional<CachedImage> take(const QUrl& url);
  void put(CachedImage entry);
  // Lowers or restores the byte budget (clamped to [0, byteLimit]) and evicts least recently used entries to fit.
  void setLimit(qint64 bytes);
  void clear();
  [[nodiscard]] qsizetype count() const { return static_cast<qsizetype>(entries_.size()); }
  [[nodiscard]] qint64 bytes() const { return bytes_; }
  [[nodiscard]] qint64 limit() const { return limit_; }

 private:
  std::list<CachedImage> entries_;
  qint64 bytes_ = 0;
  qint64 limit_ = byteLimit;
};
