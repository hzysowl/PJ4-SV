#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QJsonObject>
#include <QHash>
#include <QObject>
#include <QQueue>
#include <QString>

#include <memory>

#include "assistant_deepseek_client.h"
#include "assistant_tool_router.h"
#include "assistant_types.h"

namespace aircraft_knowledge::ai {

/// Reusable business orchestrator for one aircraft-bound assistant session.
/// The DeepSeek client performs HTTP, the tool router executes allowed local
/// operations, and this class owns the bounded tool-call loop.
class AssistantController final : public QObject {
  Q_OBJECT

 public:
  AssistantController(
      AssistantContext context, ApiSettings settings, QString api_key,
      QObject* parent = nullptr);
  ~AssistantController() override;

  bool startTurn(const QString& user_prompt);
  void setForceRefresh(bool force_refresh);
  void cancel();
  [[nodiscard]] bool isRunning() const;
  [[nodiscard]] const AssistantContext& context() const;
  [[nodiscard]] const QVector<ChatMessage>& conversation() const;
  [[nodiscard]] QString currentUserPrompt() const;
  [[nodiscard]] QString currentMessageId() const;
  [[nodiscard]] QString draftMarkdown(const AssistantResult& result) const;

 signals:
  void stateChanged(const QString& state);
  void messageAdded(const aircraft_knowledge::ai::ChatMessage& message);
  void showWindowRequested(QJsonObject evidence_response);
  void completed(aircraft_knowledge::ai::AssistantResult result);

 private:
  void sendConversation();
  void onReply(const DeepSeekReply& reply);
  void processNextTool();
  void onToolFinished(const ToolExecution& execution);
  void finishSuccess(const DeepSeekReply& reply);
  void fail(const QString& message);
  void finishCancelled();
  [[nodiscard]] QJsonArray requestMessages() const;
  [[nodiscard]] QString validateCitations(QString content, bool& unknown_found) const;
  void addSources(const QList<SourceRecord>& sources);
  void addEvent(ExecutionEvent event);

  AssistantContext context_;
  ApiSettings settings_;
  QString api_key_;
  std::unique_ptr<DeepSeekClient> client_;
  std::unique_ptr<AssistantToolRouter> router_;
  QVector<ChatMessage> conversation_;
  QQueue<QJsonObject> pending_tool_calls_;
  QList<SourceRecord> sources_;
  QHash<QString, SourceRecord> source_registry_;
  QStringList turn_source_ids_;
  QList<ToolCallLog> tool_call_logs_;
  QList<ExecutionEvent> execution_events_;
  QString current_message_id_;
  QDateTime current_started_at_;
  QString current_api_request_id_;
  QString current_server_request_id_;
  QString current_user_prompt_;
  QString current_model_;
  QString current_finish_reason_;
  int rounds_ = 0;
  int emitted_tool_messages_ = 0;
  bool running_ = false;
  bool cancel_requested_ = false;
  bool force_refresh_ = false;
};

}  // namespace aircraft_knowledge::ai

Q_DECLARE_METATYPE(aircraft_knowledge::ai::AssistantResult)
