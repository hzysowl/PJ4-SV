// SPDX-License-Identifier: MPL-2.0

#include "log_dialog.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>

#include "ui_log_dialog.h"

namespace aircraft_knowledge {

LogDialog::LogDialog(const QString& project_root, const QString& initial_path, QWidget* parent)
    : QDialog(parent), ui_(std::make_unique<Ui::LogDialog>()), project_root_(project_root) {
  ui_->setupUi(this);
  ui_->pathEdit->setText(QDir::toNativeSeparators(initial_path));
  connect(ui_->browseButton, &QPushButton::clicked, this, &LogDialog::browse);
  connect(ui_->pathEdit, &QLineEdit::textChanged, this, [this]() { updateClassification(); });
  connect(ui_->buttonBox, &QDialogButtonBox::accepted, this, [this]() {
    const QFileInfo selected(ui_->pathEdit->text());
    if (!selected.isFile()) {
      QMessageBox::warning(this, tr("日志文件无效"), tr("请选择一个当前存在的日志文件。"));
      ui_->browseButton->setFocus();
      return;
    }
    if (ui_->titleEdit->text().trimmed().isEmpty()) {
      ui_->titleEdit->setText(selected.fileName());
    }
    accept();
  });
  connect(ui_->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
  ui_->buttonBox->button(QDialogButtonBox::Ok)->setText(tr("保存引用"));
  ui_->buttonBox->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
  updateClassification();
}

LogDialog::~LogDialog() = default;

void LogDialog::browse() {
  const QString selected = QFileDialog::getOpenFileName(
      this, tr("选择要关联的日志文件"), QFileInfo(ui_->pathEdit->text()).absolutePath(),
      tr("日志和 CSV (*.BIN *.bin *.csv *.ulg *.mcap *.log);;所有文件 (*.*)"));
  if (!selected.isEmpty()) {
    ui_->pathEdit->setText(QDir::toNativeSeparators(selected));
    if (ui_->titleEdit->text().trimmed().isEmpty()) {
      ui_->titleEdit->setText(QFileInfo(selected).fileName());
    }
  }
}

void LogDialog::updateClassification() {
  const QString path = ui_->pathEdit->text().trimmed();
  if (path.isEmpty()) {
    ui_->classificationLabel->setText(tr("尚未选择日志。"));
    return;
  }
  const QString root = QDir(project_root_).canonicalPath();
  const QString selected = QFileInfo(path).canonicalFilePath();
  const QString prefix = root.endsWith(u'/') ? root : root + u'/';
  if (!selected.isEmpty() && !root.isEmpty() && selected.startsWith(prefix, Qt::CaseSensitive)) {
    ui_->classificationLabel->setText(
        tr("项目内部引用：移动整个项目后仍可解析。存储为相对路径。"));
  } else {
    ui_->classificationLabel->setText(
        tr("外部引用：只记录原文件位置，不复制或删除原始日志；移动项目后若原位置缺失，可重新关联。"));
  }
}

QString LogDialog::selectedPath() const {
  return ui_->pathEdit->text();
}

QString LogDialog::title() const {
  return ui_->titleEdit->text();
}

QString LogDialog::startTime() const {
  return ui_->startTimeEdit->text().trimmed().isEmpty() ? tr("待补充") : ui_->startTimeEdit->text().trimmed();
}

QString LogDialog::endTime() const {
  return ui_->endTimeEdit->text().trimmed().isEmpty() ? tr("待补充") : ui_->endTimeEdit->text().trimmed();
}

QString LogDialog::notes() const {
  return ui_->notesEdit->toPlainText().trimmed().isEmpty() ? tr("待补充")
                                                          : ui_->notesEdit->toPlainText().trimmed();
}

}  // namespace aircraft_knowledge
