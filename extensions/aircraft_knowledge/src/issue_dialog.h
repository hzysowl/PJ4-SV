#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QDialog>
#include <QStringList>

#include <memory>

QT_BEGIN_NAMESPACE
namespace Ui {
class IssueDialog;
}
QT_END_NAMESPACE

namespace aircraft_knowledge {

/// Structured editor for one problem card. The generated Markdown is appended
/// to the aircraft document; no separate database or sidecar is created.
class IssueDialog final : public QDialog {
  Q_OBJECT

 public:
  explicit IssueDialog(const QStringList& log_titles, QWidget* parent = nullptr);
  ~IssueDialog() override;

  [[nodiscard]] QString title() const;
  [[nodiscard]] QString severity() const;
  [[nodiscard]] QString status() const;
  [[nodiscard]] QString logTitle() const;
  [[nodiscard]] QString observedAt() const;
  [[nodiscard]] QString phenomenon() const;
  [[nodiscard]] QString analysis() const;
  [[nodiscard]] QString conclusion() const;

 private:
  std::unique_ptr<Ui::IssueDialog> ui_;
};

}  // namespace aircraft_knowledge
