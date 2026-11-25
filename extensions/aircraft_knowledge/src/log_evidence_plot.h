#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QJsonObject>
#include <QWidget>

namespace aircraft_knowledge {

/// Plugin-owned evidence plot. It draws only worker-returned points and makes
/// downsampling explicit in the legend; it never invents a host plot.
class LogEvidencePlot final : public QWidget {
  Q_OBJECT

 public:
  explicit LogEvidencePlot(QWidget* parent = nullptr);

  void setEvidence(const QJsonObject& response);
  void clearEvidence(const QString& message = {});

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  QJsonObject response_;
  QString message_ = QStringLiteral("选择日志和流程，运行后在真实窗口内绘制曲线。");
};

}  // namespace aircraft_knowledge
