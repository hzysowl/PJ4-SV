#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QVector>

#include <memory>
#include <optional>

#include "analysis_runner.h"
#include "assistant_types.h"
#include "log_evidence_runner.h"

namespace aircraft_knowledge::ai {

struct ToolExecution {
  QString call_id;
  QString name;
  QJsonObject arguments;
  QJsonObject result;
  bool ok = false;
  QString error;
  QList<SourceRecord> sources;
};

/// Validates and executes the nine assistant tools inside the immutable
/// session context. It cannot read arbitrary paths or access another aircraft.
class AssistantToolRouter final : public QObject {
  Q_OBJECT

 public:
  explicit AssistantToolRouter(AssistantContext context, QObject* parent = nullptr);
  ~AssistantToolRouter() override;

  [[nodiscard]] QJsonArray toolDefinitions() const;
  void executeRaw(
      const QString& call_id, const QString& name,
      const QString& arguments_json);
  void cancel();
  [[nodiscard]] bool isRunning() const;
  [[nodiscard]] const QVector<AnalysisOutcome>& newAnalysisOutcomes() const;
  [[nodiscard]] const QVector<EvidenceOutcome>& newEvidenceOutcomes() const;

 signals:
  void executionFinished(aircraft_knowledge::ai::ToolExecution execution);
  void executionEvent(aircraft_knowledge::ai::ExecutionEvent event);
  void showWindowRequested(QJsonObject evidence_response);
  void stateChanged(const QString& state);
  void cancelled();

 private:
  void execute(const QString& call_id, const QString& name, const QJsonObject& arguments);
  void finish(
      const QString& call_id, const QString& name, const QJsonObject& arguments,
      bool ok, const QString& error, QJsonObject result,
      QList<SourceRecord> sources = {});
  void executeReadAircraftContext(
      const QString& call_id, const QString& name, const QJsonObject& arguments);
  void executeReadAnalysisReport(
      const QString& call_id, const QString& name, const QJsonObject& arguments);
  void executeAnalysis(
      const QString& call_id, const QString& name, const QJsonObject& arguments,
      AnalysisAction action);
  void executeEvidence(
      const QString& call_id, const QString& name,
      const QJsonObject& arguments, EvidenceAction action,
      const QJsonObject& workflow = {});
  void executeWorkflow(
      const QString& call_id, const QString& name,
      const QJsonObject& arguments);
  void executePj4Catalog(
      const QString& call_id, const QString& name,
      const QJsonObject& arguments);
  void executePj4Load(
      const QString& call_id, const QString& name,
      const QJsonObject& arguments);
  void executePj4Window(
      const QString& call_id, const QString& name,
      const QJsonObject& arguments, const QString& operation);
  void executePj4Compare(
      const QString& call_id, const QString& name,
      const QJsonObject& arguments);
  void executePythonTransform(
      const QString& call_id, const QString& name,
      const QJsonObject& arguments);
  void onAnalysisFinished(const AnalysisOutcome& outcome);
  void onEvidenceFinished(const EvidenceOutcome& outcome);
  void finishAnalysisFailure(const QString& message);
  void finishEvidenceFailure(const QString& message);

  [[nodiscard]] const LogReference* registeredLog(const QString& id) const;
  [[nodiscard]] QJsonObject safePj4Catalog() const;
  [[nodiscard]] std::optional<QJsonObject> pj4DatasetForLog(
      qint64 dataset_id, const QString& log_id) const;
  [[nodiscard]] QStringList linkedAnalysisRuns() const;
  [[nodiscard]] QStringList linkedAssistantRuns() const;
  [[nodiscard]] std::optional<QJsonObject> existingAnalysisResult(
      const LogReference& log, AnalysisAction action,
      const AnalysisRuntime& runtime, QString& run_id,
      QString& cache_reason) const;
  [[nodiscard]] QJsonObject analysisSummary(
      const QJsonObject& response, const AnalysisAction action,
      const QString& source_id, bool reused) const;
  [[nodiscard]] QString reportMarkdown(const QString& run_id) const;
  [[nodiscard]] QString assistantReportMarkdown(const QString& run_id) const;
  [[nodiscard]] QString redactSensitivePaths(QString text) const;
  [[nodiscard]] SourceRecord addSource(
      const QString& key, const QString& type, const QString& title,
      const QString& locator, QString excerpt, int limit,
      const QString& content_version = {});
  void emitEvent(
      const QString& category, const QString& summary,
      const QString& technical_detail, const QString& status,
      const QString& tool_call_id = {}, const QString& run_id = {},
      const QString& cache_state = {}, bool process_executed = false);

  AssistantContext context_;
  std::unique_ptr<AnalysisRunner> analysis_runner_;
  std::unique_ptr<LogEvidenceRunner> evidence_runner_;
  QVector<AnalysisOutcome> new_analysis_outcomes_;
  QVector<EvidenceOutcome> new_evidence_outcomes_;
  QHash<QString, QString> source_ids_;
  QHash<QString, QString> source_versions_;
  int next_source_index_ = 1;
  bool busy_ = false;
  bool cancelled_ = false;
  QString pending_call_id_;
  QString pending_name_;
  QJsonObject pending_arguments_;
  QString pending_run_id_;
  LogReference pending_log_;
  AnalysisAction pending_action_ = AnalysisAction::kQuality;
  bool pending_force_refresh_ = false;
  QString pending_cache_reason_;
  QString pending_evidence_call_id_;
  QString pending_evidence_name_;
  QJsonObject pending_evidence_arguments_;
  EvidenceTaskContext pending_evidence_context_;
  bool pending_evidence_show_ = false;
  bool pending_evidence_force_refresh_ = false;
  bool pending_pj4_load_ = false;
  QString pending_pj4_call_id_;
  QString pending_pj4_name_;
  QJsonObject pending_pj4_arguments_;
  qint64 pending_pj4_request_id_ = 0;
  int pending_pj4_generation_ = 0;
  int next_pj4_generation_ = 1;
};

}  // namespace aircraft_knowledge::ai

Q_DECLARE_METATYPE(aircraft_knowledge::ai::ToolExecution)
