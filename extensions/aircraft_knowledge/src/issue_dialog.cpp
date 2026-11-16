// SPDX-License-Identifier: MPL-2.0

#include "issue_dialog.h"

#include <QPushButton>

#include "ui_issue_dialog.h"

namespace aircraft_knowledge {

IssueDialog::IssueDialog(const QStringList& log_titles, QWidget* parent)
    : QDialog(parent), ui_(std::make_unique<Ui::IssueDialog>()) {
  ui_->setupUi(this);
  ui_->logCombo->addItems(log_titles);
  connect(ui_->buttonBox, &QDialogButtonBox::accepted, this, [this]() {
    if (ui_->titleEdit->text().trimmed().isEmpty()) {
      ui_->titleEdit->setFocus();
      ui_->titleEdit->setPlaceholderText(tr("请先填写问题标题"));
      return;
    }
    accept();
  });
  connect(ui_->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
  ui_->buttonBox->button(QDialogButtonBox::Ok)->setText(tr("追加问题卡"));
  ui_->buttonBox->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
}

IssueDialog::~IssueDialog() = default;

QString IssueDialog::title() const {
  return ui_->titleEdit->text();
}

QString IssueDialog::severity() const {
  return ui_->severityCombo->currentText();
}

QString IssueDialog::status() const {
  return ui_->statusCombo->currentText();
}

QString IssueDialog::logTitle() const {
  return ui_->logCombo->currentText();
}

QString IssueDialog::observedAt() const {
  return ui_->observedAtEdit->text();
}

QString IssueDialog::phenomenon() const {
  return ui_->phenomenonEdit->toPlainText();
}

QString IssueDialog::analysis() const {
  return ui_->analysisEdit->toPlainText();
}

QString IssueDialog::conclusion() const {
  return ui_->conclusionEdit->toPlainText();
}

}  // namespace aircraft_knowledge
