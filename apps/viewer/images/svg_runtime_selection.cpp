// SPDX-License-Identifier: GPL-3.0-or-later
#include "svg_runtime_selection.h"

#include <QFile>

#include <cerrno>
#include <utility>

namespace {
bool sameSelector(const struct stat& left, const struct stat& right) {
  return left.st_dev == right.st_dev && left.st_ino == right.st_ino && left.st_ctim.tv_sec == right.st_ctim.tv_sec &&
         left.st_ctim.tv_nsec == right.st_ctim.tv_nsec;
}
}  // namespace

SvgRuntimeSelection::SvgRuntimeSelection(QString directory)
    : directory_(std::move(directory)),
      selector_(QFile::encodeName(directory_ + "/current")),
      generations_(QFile::encodeName(directory_ + "/generations")) {}

std::optional<HolonightImages::IsolatedClient> SvgRuntimeSelection::client(QString& diagnostic) {
  using namespace HolonightImages;
  const std::scoped_lock lock(mutex_);
  struct stat identity{};
  const bool exists = ::lstat(selector_.constData(), &identity) == 0;
  struct stat generations{};
  if (!owner_) {
    if (!exists && errno == ENOENT && ::lstat(generations_.constData(), &generations) != 0 && errno == ENOENT) {
      return IsolatedClient(directory_);
    }
    owner_ = std::make_unique<RuntimeOwner>(directory_);
  } else if (!exists || !identity_ || !sameSelector(identity, *identity_)) {
    owner_->refresh();
  }
  auto generation = owner_->acquire();
  if (!generation) {
    identity_.reset();
    diagnostic = owner_->diagnostic();
    return std::nullopt;
  }
  identity_ = exists ? std::optional(identity) : std::nullopt;
  return IsolatedClient(std::move(generation));
}
