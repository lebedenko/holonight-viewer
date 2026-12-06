#pragma once

#include <QDragEnterEvent>

namespace viewer_test {
inline QDragEnterEvent makeDragEnterEvent(const QPoint& point, const QMimeData& mime) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
  return {QPointF(point), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier};
#else
  return {point, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier};
#endif
}
}  // namespace viewer_test
