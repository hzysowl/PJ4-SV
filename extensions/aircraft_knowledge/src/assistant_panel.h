#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QWidget>
#include <QJsonObject>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

#include "assistant_controller.h"

QT_BEGIN_NAMESPACE
namespace Ui {
class AssistantPanel;
}
QT_END_NAMESPACE

namespace aircraft_knowledge::ai {

class AssistantPanel final : public QWidget {
  Q_OBJECT

 public:
  explicit AssistantPanel(QWidget* parent = nullptr);
  ~AssistantPanel() override;

  using ContextProvider = std::function<AssistantContext()>;
  void setContextProvider(ContextProvider provider);
  void refreshContext();
  [[nodiscard]] QJsonObject stateJson() const;
  bool restoreState(const QJsonObject& state, QString& error);
  void saveSucceeded(const QString& output_directory);
  void saveFailed(const QString& error);
  void saveCancelled(const QString& reason);

 signals:
  void saveDraftRequested(
      aircraft_knowledge::ai::AssistantDraftRecord draft);
  void showWindowRequested(QJsonObject evidence_response);

 private:
  struct AssistantTurnView;
  void connectUi();
  void loadStoredSettings();
  void openSettings();
  void startNewSession();
  bool ensureSession();
  void sendPrompt();
  void stopRequest();
  void requestSave();
  void onMessageAdded(const ChatMessage& message);
  void onCompleted(const AssistantResult& result);
  void onStateChanged(const QString& state);
  void updateActionState();
  void updateScopePreview(const QString& prompt);
  void appendConversation(const QString& role, const QString& markdown);
  void updateSources(const QList<SourceRecord>& sources);
  void updateExecutionTree(const QList<ExecutionEvent>& events);
  void addTurn(const AssistantResult& result);
  void selectTurn(const QString& message_id);
  void updateDraftFromEditor();
  void updateTurnOptions();
  void updateSidebarVisibility();
  [[nodiscard]] bool sessionMatchesCurrent() const;
  [[nodiscard]] QString effectiveApiKey() const;
  [[nodiscard]] AssistantTurnView* currentTurn();
  [[nodiscard]] const AssistantTurnView* currentTurn() const;

  struct AssistantTurnView {
    AssistantResult result;
    QString draft;
    bool saved = false;
    QString saved_output;
  };

  std::unique_ptr<Ui::AssistantPanel> ui_;
  std::unique_ptr<AssistantController> controller_;
  ContextProvider context_provider_;
  std::optional<AssistantContext> current_context_;
  std::optional<AssistantResult> last_result_;
  std::optional<AssistantDraftRecord> pending_draft_;
  QVector<AssistantTurnView> turns_;
  QString current_message_id_;
  ApiSettings settings_;
  QString session_api_key_;
  QString conversation_markdown_;
  bool draft_saved_ = false;
  bool updating_turn_selector_ = false;
  bool updating_draft_ = false;
  QList<int> last_splitter_sizes_ = {720, 400};
};

}  // namespace aircraft_knowledge::ai
