// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <holonight_images/isolated.h>
#include <memory>
#include <mutex>
#include <optional>
#include <sys/stat.h>

// Only SVG dispatch workers resolve the runtime. Each client owns its lease
// independently of later selections by the document.
class SvgRuntimeSelection {
 public:
  explicit SvgRuntimeSelection(QString directory);
  std::optional<HolonightImages::IsolatedClient> client(QString& diagnostic);

 private:
  QString directory_;
  QByteArray selector_;
  QByteArray generations_;
  std::mutex mutex_;
  std::unique_ptr<HolonightImages::RuntimeOwner> owner_;
  std::optional<struct stat> identity_;
};
