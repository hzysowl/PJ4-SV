#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QDialog>

#include <memory>

#include "assistant_deepseek_client.h"
#include "assistant_types.h"

QT_BEGIN_NAMESPACE
namespace Ui {
class AssistantSettingsDialog;
}
QT_END_NAMESPACE

namespace aircraft_knowledge::ai {

class AssistantSettingsDialog final : public QDialog {
  Q_OBJECT

 public:
  AssistantSettingsDialog(
      ApiSettings settings, QString api_key, QWidget* parent = nullptr);
  ~AssistantSettingsDialog() override;

  [[nodiscard]] ApiSettings settings() const;
  [[nodiscard]] QString apiKey() const;
  [[nodiscard]] bool rememberKey() const;

 private:
  void testConnection();
  void saveSettings();
  [[nodiscard]] ApiSettings formSettings() const;

  std::unique_ptr<Ui::AssistantSettingsDialog> ui_;
  std::unique_ptr<DeepSeekClient> test_client_;
  ApiSettings initial_settings_;
  QString initial_api_key_;
};

}  // namespace aircraft_knowledge::ai
