#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

#include <memory>

#include "analysis_runner.h"
#include "log_evidence_runner.h"
#include "pj4_data_provider.h"
#include "project_store.h"

namespace aircraft_knowledge::ai {

/// API connection settings. The API key is intentionally absent: it is either
/// read from Windows Credential Manager or retained only in the UI session.
struct ApiSettings {
  QUrl base_url = QUrl(QStringLiteral("https://api.deepseek.com"));
  QString model = QStringLiteral("deepseek-chat");
  int timeout_ms = 60000;
  int max_tool_rounds = 8;
  int max_tokens = 1800;
};

/// One Chat Completions message. `reasoning_content` is preserved because
/// DeepSeek requires it to be sent back when requests use tools.
struct ChatMessage {
  QString role;
  QString content;
  bool content_is_null = false;
  QString reasoning_content;
  QJsonArray tool_calls;
  QString tool_call_id;

  [[nodiscard]] QJsonObject toJson() const;
  static ChatMessage fromJson(const QJsonObject& object);
};

/// A program-generated source ID. The model may only cite these IDs; it cannot
/// invent arbitrary file paths or run IDs.
struct SourceRecord {
  QString id;
  QString type;
  QString title;
  QString locator;
  QString excerpt;
  QString content_version;
  bool truncated = false;
  QString run_id;

  [[nodiscard]] QJsonObject toJson() const;
};

/// A real execution event emitted by the client, tool router or analysis
/// process. It is never inferred from assistant prose.
struct ExecutionEvent {
  QString event_id;
  QString message_id;
  QDateTime timestamp;
  QString category;
  QString summary;
  QString technical_detail;
  QString request_id;
  QString tool_call_id;
  QString run_id;
  QString status;
  QString cache_state;
  bool process_executed = false;

  [[nodiscard]] QJsonObject toJson() const;
};

/// Auditable record of a requested local tool call and its actual result.
struct ToolCallLog {
  QString call_id;
  QString name;
  QJsonObject arguments;
  QJsonObject result;
  bool ok = false;
  QString error;

  [[nodiscard]] QJsonObject toJson() const;
};

/// Immutable identity captured when an assistant session is created.
struct AssistantContext {
  QString session_id;
  QString project_id;
  QString project_root;
  QString project_name;
  QString aircraft_id;
  QString aircraft_name;
  QString document_relative_path;
  QString document_text;
  QList<LogReference> logs;
  QList<ConfigurationSnapshot> configurations;
  QList<SortieRecord> sorties;
  QList<EvidenceRecord> evidence;
  QList<IssueRecord> issues;
  QList<ModificationRecord> modifications;
  QList<RetestRecord> retests;
  QJsonArray workflow_index;
  std::shared_ptr<Pj4DataProvider> pj4_data;
};

struct AssistantResult {
  QString message_id;
  QString user_prompt;
  QDateTime started_at;
  bool success = false;
  bool cancelled = false;
  bool truncated = false;
  bool has_unknown_citations = false;
  bool has_unsupported_capability_claim = false;
  QString content;
  QString error;
  QString model;
  QString finish_reason;
  QDateTime completed_at;
  int rounds = 0;
  QList<SourceRecord> sources;
  QList<ToolCallLog> tool_calls;
  QList<ExecutionEvent> execution_events;
  QVector<AnalysisOutcome> new_analysis_outcomes;
  QVector<EvidenceOutcome> new_evidence_outcomes;
};

/// User-confirmed material to save. It contains no API key or request headers.
struct AssistantDraftRecord {
  QString record_id;
  AssistantContext context;
  AssistantResult result;
  ApiSettings settings;
  QString user_prompt;
  QString draft_markdown;
  QDateTime created_at;
};

[[nodiscard]] QString boundedText(QString text, int limit, bool& truncated);
[[nodiscard]] QJsonArray sourcesToJson(const QList<SourceRecord>& sources);
[[nodiscard]] QJsonArray toolCallsToJson(const QList<ToolCallLog>& calls);
[[nodiscard]] QJsonArray executionEventsToJson(
    const QList<ExecutionEvent>& events);

}  // namespace aircraft_knowledge::ai

Q_DECLARE_METATYPE(aircraft_knowledge::ai::AssistantDraftRecord)
