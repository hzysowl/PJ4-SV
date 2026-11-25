// SPDX-License-Identifier: MPL-2.0

#include "log_evidence_plot.h"

#include <QColor>
#include <QFontMetrics>
#include <QJsonArray>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace aircraft_knowledge {

LogEvidencePlot::LogEvidencePlot(QWidget* parent) : QWidget(parent) {
  setMinimumHeight(230);
  setObjectName(QStringLiteral("logEvidencePlot"));
}

void LogEvidencePlot::setEvidence(const QJsonObject& response) {
  response_ = response;
  message_.clear();
  update();
}

void LogEvidencePlot::clearEvidence(const QString& message) {
  response_ = {};
  message_ = message.isEmpty()
                 ? QStringLiteral("暂无已加载的日志窗口")
                 : message;
  update();
}

void LogEvidencePlot::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.fillRect(rect(), palette().base());
  const QRectF plot =
      rect().adjusted(56, 34, -18, -38);
  painter.setPen(palette().color(QPalette::Mid));
  painter.drawRect(plot);

  const QJsonArray series =
      response_.value(QStringLiteral("series")).toArray();
  if (series.isEmpty()) {
    painter.setPen(palette().color(QPalette::Text));
    painter.drawText(
        rect().adjusted(18, 18, -18, -18),
        Qt::AlignCenter | Qt::TextWordWrap, message_);
    return;
  }

  double xmin = std::numeric_limits<double>::max();
  double xmax = std::numeric_limits<double>::lowest();
  double ymin = std::numeric_limits<double>::max();
  double ymax = std::numeric_limits<double>::lowest();
  for (const QJsonValue& series_value : series) {
    for (const QJsonValue& point_value :
         series_value.toObject().value(QStringLiteral("points")).toArray()) {
      const QJsonArray point = point_value.toArray();
      if (point.size() != 2) {
        continue;
      }
      const double x = point[0].toDouble();
      const double y = point[1].toDouble();
      if (!std::isfinite(x) || !std::isfinite(y)) {
        continue;
      }
      xmin = std::min(xmin, x);
      xmax = std::max(xmax, x);
      ymin = std::min(ymin, y);
      ymax = std::max(ymax, y);
    }
  }
  if (xmax <= xmin) {
    xmax = xmin + 1.0;
  }
  double ypad = (ymax - ymin) * 0.08;
  if (ypad <= 0.0 || !std::isfinite(ypad)) {
    ypad = std::max(0.1, std::abs(ymax) * 0.05);
  }
  ymin -= ypad;
  ymax += ypad;
  if (ymax <= ymin) {
    ymax = ymin + 1.0;
  }

  painter.setPen(QPen(palette().color(QPalette::Mid), 1, Qt::DashLine));
  for (int line = 1; line < 5; ++line) {
    const qreal y = plot.top() + plot.height() * line / 5.0;
    painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
  }
  painter.setPen(palette().color(QPalette::Text));
  painter.drawText(
      QRectF(4, plot.bottom() - 8, 48, 20), Qt::AlignRight | Qt::AlignVCenter,
      QString::number(ymin, 'g', 4));
  painter.drawText(
      QRectF(4, plot.top() - 10, 48, 20), Qt::AlignRight | Qt::AlignVCenter,
      QString::number(ymax, 'g', 4));
  painter.drawText(
      QRectF(plot.left(), plot.bottom() + 8, 90, 20), Qt::AlignLeft,
      QStringLiteral("%1 s").arg(xmin, 0, 'f', 2));
  painter.drawText(
      QRectF(plot.right() - 90, plot.bottom() + 8, 90, 20), Qt::AlignRight,
      QStringLiteral("%1 s").arg(xmax, 0, 'f', 2));

  static const QColor colors[] = {
      QColor(QStringLiteral("#1f77b4")), QColor(QStringLiteral("#d62728")),
      QColor(QStringLiteral("#2ca02c")), QColor(QStringLiteral("#ff7f0e")),
      QColor(QStringLiteral("#9467bd")), QColor(QStringLiteral("#17becf")),
      QColor(QStringLiteral("#8c564b")), QColor(QStringLiteral("#e377c2")),
  };
  QFontMetrics metrics(font());
  qreal legend_y = 8.0;
  int color_index = 0;
  for (const QJsonValue& series_value : series) {
    const QJsonObject item = series_value.toObject();
    const QColor color = colors[color_index++ % std::size(colors)];
    painter.setPen(QPen(color, 1.6));
    QPointF previous;
    bool has_previous = false;
    for (const QJsonValue& point_value :
         item.value(QStringLiteral("points")).toArray()) {
      const QJsonArray point = point_value.toArray();
      if (point.size() != 2) {
        continue;
      }
      const double x = point[0].toDouble();
      const double y = point[1].toDouble();
      const QPointF mapped(
          plot.left() + (x - xmin) / (xmax - xmin) * plot.width(),
          plot.bottom() - (y - ymin) / (ymax - ymin) * plot.height());
      if (has_previous) {
        painter.drawLine(previous, mapped);
      }
      previous = mapped;
      has_previous = true;
    }
    painter.fillRect(
        QRectF(plot.right() - 300, legend_y - 7, 10, 10), color);
    const QString label =
        QStringLiteral("%1 [%2]%3")
            .arg(
                item.value(QStringLiteral("signal_id")).toString(),
                item.value(QStringLiteral("unit")).toString(),
                item.value(QStringLiteral("downsampled")).toBool()
                    ? QStringLiteral(" ↓")
                    : QString());
    painter.setPen(palette().color(QPalette::Text));
    painter.drawText(
        QPointF(plot.right() - 284, legend_y + 2),
        metrics.elidedText(label, Qt::ElideMiddle, 270));
    legend_y += 18.0;
  }

  painter.setPen(palette().color(QPalette::Text));
  painter.drawText(
      QRectF(plot.left(), 5, plot.width(), 22),
      Qt::AlignLeft | Qt::AlignVCenter,
      QStringLiteral("TimeUS 基准 · 秒；↓ 表示桶内极值降采样"));
}

}  // namespace aircraft_knowledge
