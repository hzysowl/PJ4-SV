#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QDialog>

#include <memory>

QT_BEGIN_NAMESPACE
namespace Ui {
class LogDialog;
}
QT_END_NAMESPACE

namespace aircraft_knowledge {

/// Registers a log by reference. The original file is never copied, moved or
/// deleted; the dialog only records its path and user-entered context.
class LogDialog final : public QDialog {
  Q_OBJECT

 public:
  explicit LogDialog(const QString& project_root, const QString& initial_path, QWidget* parent = nullptr);
  ~LogDialog() override;

  [[nodiscard]] QString selectedPath() const;
  [[nodiscard]] QString title() const;
  [[nodiscard]] QString startTime() const;
  [[nodiscard]] QString endTime() const;
  [[nodiscard]] QString notes() const;

 private:
  void browse();
  void updateClassification();

  std::unique_ptr<Ui::LogDialog> ui_;
  QString project_root_;
};

}  // namespace aircraft_knowledge
