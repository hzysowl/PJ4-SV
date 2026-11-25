// SPDX-License-Identifier: MPL-2.0

#include "assistant_settings_dialog.h"

#include <QDialogButtonBox>
#include <QMessageBox>
#include <QPushButton>
#include <QUrl>

#include "assistant_settings.h"
#include "ui_assistant_settings_dialog.h"

namespace aircraft_knowledge::ai {

AssistantSettingsDialog::AssistantSettingsDialog(
    ApiSettings settings, QString api_key, QWidget* parent)
    : QDialog(parent),
      ui_(std::make_unique<Ui::AssistantSettingsDialog>()),
      test_client_(std::make_unique<DeepSeekClient>()),
      initial_settings_(settings),
      initial_api_key_(std::move(api_key)) {
  ui_->setupUi(this);
  ui_->baseUrlEdit->setText(settings.base_url.toString());
  ui_->modelEdit->setText(settings.model);
  ui_->apiKeyEdit->setText(initial_api_key_);
  ui_->timeoutSpinBox->setValue(settings.timeout_ms / 1000);
  ui_->maxToolRoundsSpinBox->setValue(settings.max_tool_rounds);
  ui_->rememberKeyCheckBox->setChecked(!initial_api_key_.isEmpty());
  ui_->backendLabel->setText(
      QStringLiteral("Key 后端：%1；Key 不会写入项目文件或安装包。")
          .arg(AssistantSettingsStore::credentialBackend()));
  ui_->buttonBox->button(QDialogButtonBox::Save)->setText(tr("保存"));
  ui_->buttonBox->button(QDialogButtonBox::Cancel)->setText(tr("取消"));

  connect(ui_->testButton, &QPushButton::clicked, this, [this]() {
    testConnection();
  });
  connect(ui_->buttonBox, &QDialogButtonBox::accepted, this, [this]() {
    saveSettings();
  });
  connect(ui_->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(
      test_client_.get(), &DeepSeekClient::replyReady, this,
      [this](const DeepSeekReply&) {
        ui_->testButton->setEnabled(true);
        ui_->statusLabel->setText(QStringLiteral("连接测试成功"));
        QMessageBox::information(this, tr("连接测试"), tr("DeepSeek 连接和鉴权成功。"));
      });
  connect(
      test_client_.get(), &DeepSeekClient::requestFailed, this,
      [this](const DeepSeekError& error) {
        ui_->testButton->setEnabled(true);
        ui_->statusLabel->setText(QStringLiteral("连接测试失败"));
        QMessageBox::warning(this, tr("连接测试失败"), error.message);
      });
  connect(
      test_client_.get(), &DeepSeekClient::requestCancelled, this,
      [this]() {
        ui_->testButton->setEnabled(true);
        ui_->statusLabel->setText(QStringLiteral("连接测试已取消"));
      });
}

AssistantSettingsDialog::~AssistantSettingsDialog() = default;

ApiSettings AssistantSettingsDialog::formSettings() const {
  ApiSettings settings = initial_settings_;
  settings.base_url = QUrl(ui_->baseUrlEdit->text().trimmed());
  settings.model = ui_->modelEdit->text().trimmed();
  settings.timeout_ms = ui_->timeoutSpinBox->value() * 1000;
  settings.max_tool_rounds = ui_->maxToolRoundsSpinBox->value();
  return settings;
}

ApiSettings AssistantSettingsDialog::settings() const {
  return formSettings();
}

QString AssistantSettingsDialog::apiKey() const {
  return ui_->apiKeyEdit->text().trimmed();
}

bool AssistantSettingsDialog::rememberKey() const {
  return ui_->rememberKeyCheckBox->isChecked();
}

void AssistantSettingsDialog::testConnection() {
  const ApiSettings settings = formSettings();
  if (!settings.base_url.isValid() || settings.base_url.host().isEmpty()) {
    QMessageBox::warning(this, tr("API 地址无效"), tr("请输入有效的 API 地址。"));
    return;
  }
  if (settings.model.isEmpty()) {
    QMessageBox::warning(this, tr("模型名为空"), tr("请输入模型名。"));
    return;
  }
  if (apiKey().isEmpty()) {
    QMessageBox::warning(this, tr("缺少 API Key"), tr("连接测试需要 API Key。"));
    return;
  }
  ui_->testButton->setEnabled(false);
  ui_->statusLabel->setText(QStringLiteral("正在测试 DeepSeek 连接..."));
  test_client_->testConnection(settings, apiKey());
}

void AssistantSettingsDialog::saveSettings() {
  const ApiSettings settings = formSettings();
  if (!settings.base_url.isValid() || settings.base_url.host().isEmpty()) {
    QMessageBox::warning(this, tr("API 地址无效"), tr("请输入有效的 API 地址。"));
    return;
  }
  if (settings.model.isEmpty()) {
    QMessageBox::warning(this, tr("模型名为空"), tr("请输入模型名。"));
    return;
  }
  QString key_error;
  if (!AssistantSettingsStore::saveApiKey(
          apiKey(), rememberKey(), key_error) &&
      !key_error.isEmpty()) {
    QMessageBox::warning(
        this, tr("Key 未持久化"),
        key_error + tr("\n本次运行仍会在内存中使用该 Key。"));
  }
  AssistantSettingsStore::saveApiSettings(settings);
  accept();
}

}  // namespace aircraft_knowledge::ai
