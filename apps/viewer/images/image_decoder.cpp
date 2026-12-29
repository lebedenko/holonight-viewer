#include "image_decoder.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>

#include <HolonightFileBrowser/preview/image_limits.h>
#include <utility>

namespace {
DecodeResult decodeSvg(const QString& path, const std::atomic_bool& cancelled, ImageInformation facts,
                       SvgRuntimeSelection* svgRuntime) {
  HolonightFileBrowser::SvgSourceCapture capture;
  const auto outcome = capture.capture(QFile::encodeName(path), cancelled);
  DecodeResult result;
  result.information = std::move(facts);
  if (outcome == HolonightImages::Outcome::ResourceLimit) {
    result.error = QCoreApplication::translate("ImageDocument", "The SVG file exceeds the 10 MiB size limit.");
    return result;
  }
  if (outcome != HolonightImages::Outcome::Success) {
    result.outcome = outcome;
    return result;
  }
  const auto unsupported = [] {
    return QCoreApplication::translate("ImageDocument", "The SVG contains unsupported resource references.");
  };
  const QSize previewBound(256, 256);
  if (svgRuntime == nullptr) {
    result.runtime = HolonightImages::RuntimeStatus::Unavailable;
    result.error = HolonightFileBrowser::imageRuntimeError(result.runtime);
    return result;
  }
  using namespace HolonightImages;
  QString diagnostic;
  const auto client = svgRuntime->client(diagnostic);
  if (!client) {
    result.runtime = RuntimeStatus::Unavailable;
    result.error = HolonightFileBrowser::imageRuntimeError(result.runtime);
    return result;
  }
  QBuffer captured;
  captured.setData(capture.bytes());
  captured.open(QIODevice::ReadOnly);
  auto reply = client->rasterizeSvg(captured, {.bound = previewBound}, cancelled);
  HolonightFileBrowser::SvgSourcePtr source;
  if (reply.runtime == RuntimeStatus::Success && reply.result->inspection.outcome == Outcome::Unsupported &&
      reply.result->inspection.resourceReason == SvgResourceReason::LocalImageReference) {
    const auto acquired = capture.acquire(*client, cancelled);
    if (acquired.runtime != RuntimeStatus::Success) {
      result.runtime = acquired.runtime;
      result.error = HolonightFileBrowser::imageRuntimeError(result.runtime);
      return result;
    }
    if (acquired.result->outcome != Outcome::Success) {
      if (acquired.result->outcome == Outcome::Unsupported) {
        result.error = unsupported();
      } else if (acquired.result->outcome == Outcome::ResourceLimit) {
        result.error = QCoreApplication::translate("ImageDocument", "The SVG exceeds the linked resource limits.");
      } else {
        result.outcome = acquired.result->outcome;
      }
      return result;
    }
    source = acquired.result->source;
    captured.seek(0);
    reply = client->rasterizeLinkedSvg(captured, source->resources, {.bound = previewBound}, cancelled);
  }
  result.runtime = reply.runtime;
  if (reply.runtime != RuntimeStatus::Success) {
    result.error = HolonightFileBrowser::imageRuntimeError(reply.runtime);
    return result;
  }
  if (cancelled.load()) {
    result.outcome = Outcome::Cancelled;
    return result;
  }
  const auto& inspection = reply.result->inspection;
  if (inspection.outcome == Outcome::Success) {
    result.svg_size = inspection.facts.documentSize;
    result.information.format = QStringLiteral("SVG");
    result.information.decoded_size = result.svg_size.toSize().expandedTo(QSize(1, 1));
    result.svg_data = source
                          ? std::move(source)
                          : std::make_shared<const HolonightFileBrowser::CapturedSvg>(capture.bytes(), SvgResources{});
    result.svg_preview = std::move(reply.result->image);
    return result;
  }

  if (inspection.outcome == Outcome::Unsupported) {
    result.error = unsupported();
  } else {
    result.outcome = inspection.outcome;
  }
  return result;
}
QString limitError() {
  return QCoreApplication::translate("ImageDocument",
                                     "This image exceeds the viewing limit (64 million pixels or 256 MiB decoded).");
}
}  // namespace

QString rasterError(HolonightImages::Outcome outcome) {
  using HolonightImages::Outcome;
  switch (outcome) {
    case Outcome::Success:
    case Outcome::Cancelled:
      return {};
    case Outcome::Unsupported:
      return QCoreApplication::translate("ImageDocument", "The image format is not recognized.");
    case Outcome::Damaged:
      return QCoreApplication::translate("ImageDocument", "The image is damaged or could not be decoded.");
    case Outcome::ResourceLimit:
      return limitError();
    case Outcome::IoFailure:
      return QCoreApplication::translate("ImageDocument", "The image could not be read.");
  }
  Q_UNREACHABLE();
}
HolonightFileBrowser::ImageRuntimeOptions viewerImageRuntimeOptions() {
  return {.directory = QString::fromUtf8(VIEWER_IMAGE_RUNTIME)};
}

DecodeResult decodeImageWithRuntime(const QUrl& url, const std::atomic_bool& cancelled,
                                    const HolonightFileBrowser::ImageRuntimeOptions& runtime,
                                    SvgRuntimeSelection* svgRuntime) {
  std::optional<SvgRuntimeSelection> selection;
  if (svgRuntime == nullptr) {
    svgRuntime = &selection.emplace(runtime.directory);
  }
  const HolonightImages::IsolatedClient client(runtime.directory);
  return decodeImageWithOperations(url, cancelled,
                                   {
                                       .metadata =
                                           [&client](QIODevice& file, const std::atomic_bool& cancel) {
                                             return client.readMetadata(file, kRasterLimits, cancel);
                                           },
                                       .decode =
                                           [&client](QIODevice& file, const std::atomic_bool& cancel) {
                                             return client.decode(file, {.limits = kRasterLimits, .bound = {}}, cancel);
                                           },
                                   },
                                   svgRuntime);
}

DecodeResult decodeImageWithOperations(const QUrl& url, const std::atomic_bool& cancelled,
                                       const RasterOperations& operations, SvgRuntimeSelection* svgRuntime) {
  if (cancelled.load()) {
    return {};
  }
  const QFileInfo info(url.toLocalFile());
  ImageInformation facts;
  if (info.isFile()) {
    facts.encoded_size = info.size();
    facts.modified = info.lastModified();
  }
  if (!info.exists()) {
    return {
        .image = {},
        .error = QCoreApplication::translate("ImageDocument", "The file no longer exists."),
        .information = facts,
        .svg_data = {},
    };
  }
  if (!info.isFile()) {
    return {
        .image = {},
        .error =
            QCoreApplication::translate("ImageDocument", "Choose a regular image file, not a folder or special file."),
        .information = facts,
        .svg_data = {},
    };
  }
  if (info.suffix().compare(QLatin1String("svg"), Qt::CaseInsensitive) == 0) {
    return decodeSvg(info.absoluteFilePath(), cancelled, facts, svgRuntime);
  }
  QFile file(info.absoluteFilePath());
  if (!file.open(QIODevice::ReadOnly)) {
    return {
        .image = {},
        .error = QCoreApplication::translate("ImageDocument", "The file could not be opened for reading."),
        .information = facts,
        .svg_data = {},
    };
  }

  if (file.size() > kFileLimitBytes) {
    return {
        .image = {},
        .error = QCoreApplication::translate("ImageDocument", "The file exceeds the 256 MiB input limit."),
        .information = facts,
        .svg_data = {},
    };
  }
  const auto metadata = operations.metadata(file, cancelled);
  if (metadata.runtime != HolonightImages::RuntimeStatus::Success) {
    DecodeResult failed;
    failed.information = std::move(facts);
    failed.runtime = metadata.runtime;
    failed.error = HolonightFileBrowser::imageRuntimeError(metadata.runtime);
    return failed;
  }
  facts.exif = ExifMetadata::format(metadata.result->facts, metadata.result->outcome);
  if (cancelled.load() || metadata.result->outcome == HolonightImages::Outcome::Cancelled) {
    DecodeResult stopped;
    stopped.outcome = HolonightImages::Outcome::Cancelled;
    return stopped;
  }
  // Each operation captures from zero and validates the runtime independently.
  // The same open device is retained, but these captures are not an atomic snapshot.
  auto reply = operations.decode(file, cancelled);
  DecodeResult decoded;
  decoded.information = facts;
  decoded.runtime = reply.runtime;
  if (reply.runtime != HolonightImages::RuntimeStatus::Success) {
    decoded.error = HolonightFileBrowser::imageRuntimeError(reply.runtime);
    return decoded;
  }
  decoded.outcome = reply.result->outcome;
  decoded.image = std::move(reply.result->image);
  decoded.information.format = QString::fromLatin1(reply.result->inspection.format).toUpper();
  if (decoded.outcome != HolonightImages::Outcome::Success || cancelled.load()) {
    decoded.image = {};
    if (cancelled.load()) {
      decoded.outcome = HolonightImages::Outcome::Cancelled;
    }
    return decoded;
  }
  if (decoded.image.isNull()) {
    return decoded;
  }
  auto image = std::move(decoded.image);
  facts = std::move(decoded.information);
  if (!acceptableImage(image)) {
    return {.image = {}, .error = limitError(), .information = facts, .svg_data = {}};
  }
  image.convertTo(QImage::Format_ARGB32_Premultiplied);
  if (image.isNull()) {
    return {
        .image = {},
        .error = QCoreApplication::translate("ImageDocument", "There is not enough memory to display this image."),
        .information = facts,
        .svg_data = {},
    };
  }
  image.setDevicePixelRatio(1);
  facts.decoded_size = image.size();
  return {
      .image = std::move(image),
      .error = {},
      .information = facts,
      .svg_data = {},
      .outcome = HolonightImages::Outcome::Success,
  };
}
