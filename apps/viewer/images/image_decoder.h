#pragma once

#include "image_information.h"
#include "svg_runtime_selection.h"

#include <QImage>
#include <QUrl>

#include <HolonightFileBrowser/preview/runtime_options.h>
#include <HolonightFileBrowser/preview/svg_source_capture.h>
#include <atomic>
#include <functional>
#include <optional>

struct DecodeResult {
  QImage image;
  QString error;
  ImageInformation information;
  HolonightFileBrowser::SvgSourcePtr svg_data;
  std::optional<HolonightImages::Outcome> outcome = std::nullopt;
  QSizeF svg_size = {};
  QImage svg_preview = {};
  HolonightImages::RuntimeStatus runtime = HolonightImages::RuntimeStatus::Success;

  [[nodiscard]] bool cancelled() const {
    return runtime == HolonightImages::RuntimeStatus::Cancelled ||
           (runtime == HolonightImages::RuntimeStatus::Success && outcome == HolonightImages::Outcome::Cancelled);
  }
  [[nodiscard]] bool successful() const {
    return runtime == HolonightImages::RuntimeStatus::Success && error.isEmpty() &&
           (!outcome || outcome == HolonightImages::Outcome::Success) && (!image.isNull() || svg_data);
  }
  [[nodiscard]] bool cacheable() const { return successful() && !image.isNull(); }
};

QString rasterError(HolonightImages::Outcome outcome);

DecodeResult decodeImageWithRuntime(const QUrl& url, const std::atomic_bool& cancelled,
                                    const HolonightFileBrowser::ImageRuntimeOptions& runtime,
                                    SvgRuntimeSelection* svgRuntime = nullptr);

// Private adapter seam: synchronous operations retain caller ownership of the device.
struct RasterOperations {
  std::function<HolonightImages::IsolatedResult<HolonightImages::MetadataResult>(QIODevice&, const std::atomic_bool&)>
      metadata;
  std::function<HolonightImages::IsolatedResult<HolonightImages::DecodeResult>(QIODevice&, const std::atomic_bool&)>
      decode;
};
DecodeResult decodeImageWithOperations(const QUrl& url, const std::atomic_bool& cancelled,
                                       const RasterOperations& operations, SvgRuntimeSelection* svgRuntime = nullptr);
HolonightFileBrowser::ImageRuntimeOptions viewerImageRuntimeOptions();
