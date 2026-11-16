#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QObject>
#include <QString>

#include <memory>

class QProcess;
class QTimer;

namespace aircraft_knowledge {

/// The two whole-log analyses exposed by the v0.2 UI.
enum class AnalysisAction {
  kQuality,
  kFft,
};

[[nodiscard]] QString analysisActionId(AnalysisAction action);
[[nodiscard]] QString analysisActionDisplayName(AnalysisAction action);

/// Identity captured before QProcess starts. The result remains attached to
/// these IDs even if the user switches aircraft or logs while it runs.
struct AnalysisTaskContext {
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
  QDateTime log_modified_at;
  AnalysisAction action = AnalysisAction::kQuality;
  QDateTime started_at;
};

enum class AnalysisOutcomeStatus {
  kSuccess,
  kFailed,
  kCancelled,
};

/// Complete result of one asynchronous analysis attempt. `response_json`
/// preserves the exact worker stdout for the traceable result.json.
struct AnalysisOutcome {
  AnalysisOutcomeStatus status = AnalysisOutcomeStatus::kFailed;
  AnalysisTaskContext context;
  QJsonObject response;
  QByteArray response_json;
  QByteArray request_json;
  QString error;
  QString diagnostics;
};

/// Locates a self-contained packaged Python runtime or a development fallback.
/// Widget scripts are materialized from the plugin resource, so commands never
/// contain repo-relative paths or shell-built strings.
struct AnalysisRuntime {
  QString python_program;
  QString worker_script;
  QString smarttune_path;
  QString python_home;
  QString source_description;
  QString error;

  [[nodiscard]] bool available() const;
};

/// Asynchronous QProcess owner for one local SmartTune analysis. It never uses
/// a shell, preserves stdout/stderr separately, and emits exactly one outcome.
class AnalysisRunner final : public QObject {
  Q_OBJECT

 public:
  explicit AnalysisRunner(QObject* parent = nullptr);
  ~AnalysisRunner() override;

  [[nodiscard]] static AnalysisRuntime discoverRuntime();
  [[nodiscard]] static AnalysisTaskContext makeContext(
      const QString& project_root, const QString& project_id, const QString& project_name, const QString& aircraft_id,
      const QString& aircraft_name, const QString& log_id, const QString& log_title,
      const QString& log_path, AnalysisAction action);

  bool start(const AnalysisTaskContext& context, const AnalysisRuntime& runtime, int timeout_ms = 300000);
  void cancel();
  [[nodiscard]] bool isRunning() const;

 signals:
  void stateChanged(const QString& state);
  void finished(aircraft_knowledge::AnalysisOutcome outcome);

 private:
  void onReadyOutput();
  void onReadyError();
  void onProcessError();
  void onFinished(int exit_code, int exit_status);
  void onTimeout();
  void finish(AnalysisOutcomeStatus status, const QString& error = {});
  void releaseProcess();
  [[nodiscard]] bool writeRequestFile(QString& path, QByteArray& request_json, QString& error) const;

  std::unique_ptr<QProcess> process_;
  QTimer* timeout_timer_ = nullptr;
  QTimer* cancel_timer_ = nullptr;
  AnalysisRuntime runtime_;
  AnalysisTaskContext context_;
  QByteArray stdout_bytes_;
  QByteArray stderr_bytes_;
  QByteArray request_json_;
  QString request_path_;
  QString process_error_;
  bool cancel_requested_ = false;
  bool timeout_requested_ = false;
  bool finish_emitted_ = false;
};

}  // namespace aircraft_knowledge

Q_DECLARE_METATYPE(aircraft_knowledge::AnalysisOutcome)
