#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <memory>

#include "analysis_runner.h"

class QTimer;

namespace aircraft_knowledge {

enum class EvidenceAction {
  kSignals,
  kWindow,
  kAnalyze,
  kWorkflow,
};

[[nodiscard]] QString evidenceActionId(EvidenceAction action);

struct EvidenceTaskContext {
  QString run_id;
  QString project_id;
  QString project_name;
  QString project_root;
  QString aircraft_id;
  QString aircraft_name;
  QString log_id;
  QString log_title;
  QString log_path;
  qint64 log_size_bytes = 0;
  EvidenceAction action = EvidenceAction::kSignals;
  QStringList signal_ids;
  QJsonObject workflow;
  QJsonArray operations;
  double t0 = 0.0;
  double t1 = 0.0;
  bool has_t0 = false;
  bool has_t1 = false;
};

struct EvidenceOutcome {
  AnalysisOutcomeStatus status = AnalysisOutcomeStatus::kFailed;
  EvidenceTaskContext context;
  QJsonObject response;
  QByteArray request_json;
  QString error;
  QString diagnostics;
  QString cache_key;
  QString cache_state = QStringLiteral("miss");
  bool process_executed = false;
};

class LogEvidenceRunner final : public QObject {
  Q_OBJECT

 public:
  explicit LogEvidenceRunner(QObject* parent = nullptr);
  ~LogEvidenceRunner() override;

  [[nodiscard]] static AnalysisRuntime discoverRuntime();
  [[nodiscard]] static EvidenceTaskContext makeContext(
      const QString& project_root, const QString& project_id,
      const QString& project_name, const QString& aircraft_id,
      const QString& aircraft_name, const QString& log_id,
      const QString& log_title, const QString& log_path,
      EvidenceAction action);
  static bool saveOutcome(
      const EvidenceOutcome& outcome, QString& output_directory,
      QString& error);
  static QString reportMarkdown(const EvidenceOutcome& outcome);

  bool start(
      const EvidenceTaskContext& context, const AnalysisRuntime& runtime,
      int timeout_ms = 120000, bool force_refresh = false);
  void cancel();
  [[nodiscard]] bool isRunning() const;

 signals:
  void stateChanged(const QString& state);
  void finished(aircraft_knowledge::EvidenceOutcome outcome);

 private:
  void onReadyOutput();
  void onReadyError();
  void onProcessError();
  void onFinished(int exit_code, QProcess::ExitStatus exit_status);
  void onTimeout();
  void finish(
      AnalysisOutcomeStatus status, const QString& error = {},
      const QString& cache_state = {});
  void releaseProcess();
  [[nodiscard]] QString writeRequestFile(QByteArray& request_json, QString& error) const;
  [[nodiscard]] QString cacheKey() const;
  [[nodiscard]] QString cachePath(const QString& key) const;
  [[nodiscard]] bool loadCached(const QString& key, QJsonObject& response) const;
  void saveCached(const QString& key, const QJsonObject& response) const;

  std::unique_ptr<QProcess> process_;
  QTimer* timeout_timer_ = nullptr;
  QTimer* cancel_timer_ = nullptr;
  AnalysisRuntime runtime_;
  EvidenceTaskContext context_;
  QByteArray stdout_bytes_;
  QByteArray stderr_bytes_;
  QByteArray request_json_;
  QString request_path_;
  QString cache_key_;
  QString cache_state_ = QStringLiteral("miss");
  QString process_error_;
  bool cancel_requested_ = false;
  bool timeout_requested_ = false;
  bool finish_emitted_ = false;
  bool process_executed_ = false;
};

}  // namespace aircraft_knowledge

Q_DECLARE_METATYPE(aircraft_knowledge::EvidenceOutcome)
