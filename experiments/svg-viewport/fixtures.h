// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QBuffer>
#include <QPainter>

#include <array>
#include <stdexcept>

namespace SvgViewportFixtures {
struct Fixture {
  QByteArray name;
  QByteArray bytes;
};

inline auto fixtures() {
  const QByteArray start =
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="631" height="397" viewBox="1.25 -2.5 631.5 397.25">)";
  const QByteArray end = "</svg>";
  const QByteArray shapes =
      R"(<rect x="12.6" y="12" width="603" height="373" rx="45" fill="#4eac83"/><path d="M 4,190 Q 270,2 626,212 T 12,322" stroke="#e4c0f9" stroke-width="3" fill="none"/>)";
  QImage embedded(12, 12, QImage::Format_ARGB32_Premultiplied);
  embedded.fill(Qt::transparent);
  {
    QPainter painter(&embedded);
    painter.fillRect(0, 0, 12, 6, Qt::cyan);
    painter.fillRect(0, 6, 7, 6, QColor(230, 20, 120, 140));
  }
  QByteArray png;
  QBuffer output(&png);
  output.open(QIODevice::WriteOnly);
  if (!embedded.save(&output, "PNG")) {
    throw std::runtime_error("cannot generate embedded fixture");
  }
  QByteArray complex = shapes;
  for (int index = 0; index < 2400; ++index) {
    complex += "<path fill='#a15ea8' fill-opacity='.16' d='M " + QByteArray::number((index * 37) % 620) + "," +
               QByteArray::number((index * 53) % 380) + " q 12,-16 24,0 t 16,13 z'/>";
  }
  return std::array{
      Fixture{.name = "fractional", .bytes = start + shapes + end},
      Fixture{
          .name = "embedded",
          .bytes = start + shapes + "<image x='50' y='34' width='495' height='320' xlink:href='data:image/png;base64," +
                   png.toBase64() + "'/>" + end,
      },
      Fixture{.name = "complex", .bytes = start + complex + end},
  };
}

}  // namespace SvgViewportFixtures
