#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace aircraft_knowledge {

/// Current on-disk project schema. Readers reject unknown newer schemas rather
/// than silently dropping fields they do not understand.
inline constexpr int kProjectSchemaVersion = 2;

/// A log file is referenced in place. Internal references are relative to the
/// project root; external references are absolute and explicitly marked.
struct LogReference {
  QString id;
  QString title;
  QString path;
  bool external = false;
  QString start_time;
  QString end_time;
  QString notes;
};

/// An immutable, user-authored configuration snapshot. Parameters stay in a
/// JSON object so ordinary ArduPilot parameter names do not need schema
/// changes; unknown information remains absent instead of being fabricated.
struct ConfigurationSnapshot {
  QString id;
  QString name;
  QString created_at;
  QString firmware;
  QString power_and_energy;
  QString sensors;
  QString channel_functions;
  QString notes;
  QJsonObject parameters;
};

/// A sortie binds the environment and one historical configuration snapshot.
struct SortieRecord {
  QString id;
  QString title;
  QString started_at;
  QString environment;
  QString configuration_id;
  QString notes;
  QStringList log_ids;
  QStringList tags;
};

/// A persisted evidence run. The body and raw JSON also live under
/// evidence/<id>/; this index keeps identity, provenance and review state.
struct EvidenceRecord {
  QString id;
  QString type;
  QString title;
  QString created_at;
  QString log_id;
  QString run_id;
  QString report_path;
  QString time_basis;
  QString window_start;
  QString window_end;
  QString coverage;
  QString parser_version;
  QString algorithm_version;
  QString workflow_id;
  QString workflow_version;
  QString review_status = QStringLiteral("待复核");
  QStringList signal_ids;
  QStringList tags;
  QJsonObject result;
};

struct ModificationRecord {
  QString id;
  QString title;
  QString created_at;
  QString description;
  QString configuration_id;
  QString implemented_version;
  QStringList issue_ids;
  QStringList tags;
};

struct RetestRecord {
  QString id;
  QString title;
  QString created_at;
  QString sortie_id;
  QString configuration_id;
  QString result;
  QString notes;
  QStringList evidence_ids;
  QStringList tags;
};

/// One structured issue card. Evidence lists are separated into support and
/// contradiction, not collapsed into a single confidence score.
struct IssueRecord {
  QString id;
  QString title;
  QString created_at;
  QString updated_at;
  QString status = QStringLiteral("待复核");
  QString observation;
  QString hypothesis;
  QStringList supporting_evidence_ids;
  QStringList opposing_evidence_ids;
  QStringList modification_ids;
  QStringList retest_ids;
  QStringList tags;
  /// Audit-only history. Entries are {status, at, note}; only a user action may
  /// append or undo one.
  QJsonArray status_history;
};

/// One aircraft owns one Markdown document. Issues and analysis cards live in
/// that document; project.json stores only identity, routing and log metadata.
struct AircraftRecord {
  QString id;
  QString name;
  QString document;
  QList<LogReference> logs;
  QList<ConfigurationSnapshot> configurations;
  QList<SortieRecord> sorties;
  QList<EvidenceRecord> evidence;
  QList<IssueRecord> issues;
  QList<ModificationRecord> modifications;
  QList<RetestRecord> retests;
};

/// An open project. All document and internal-log paths are relative so the
/// complete folder can be moved or copied without rewriting project.json.
struct Project {
  int schema_version = kProjectSchemaVersion;
  QString project_id;
  QString name;
  QString created_at;
  QString updated_at;
  QList<AircraftRecord> aircraft;
  /// Absolute runtime path of the selected project folder. Not serialized.
  QString root_path;
};

struct ProjectLoadResult {
  std::optional<Project> project;
  QString error;
};

/// Filesystem and schema operations for the aircraft knowledge base. Methods
/// return false and fill `error` on failure; no operation silently overwrites a
/// project or aircraft document.
class ProjectStore {
 public:
  static ProjectLoadResult loadProject(const QString& root_path);
  static bool createProject(
      const QString& root_path, const QString& name, Project& project, QString& error);
  static bool saveProject(Project& project, const QString& root_path, QString& error);

  static bool createAircraft(
      Project& project, const QString& root_path, const QString& name, AircraftRecord& aircraft, QString& error);
  static bool loadAircraftDocument(
      const Project& project, const AircraftRecord& aircraft, QString& document, QString& error);
  static bool saveAircraftDocument(
      const Project& project, const AircraftRecord& aircraft, const QString& document, QString& error);

  static QString documentPath(const QString& root_path, const AircraftRecord& aircraft);
  static QString resolveLogPath(const QString& root_path, const LogReference& log);
  static bool logExists(const QString& root_path, const LogReference& log);
  /// Builds a project-relative reference when `selected_path` is inside the
  /// project, otherwise an absolute external reference.
  static LogReference makeLogReference(
      const QString& root_path, const QString& selected_path, const QString& title = {});

  static QString recoveryPath(const QString& root_path, const AircraftRecord& aircraft);
  static bool saveRecoveryDraft(
      const QString& root_path, const AircraftRecord& aircraft, const QString& document, QString& error);
  static std::optional<QString> loadRecoveryDraft(const QString& root_path, const AircraftRecord& aircraft);
  static bool clearRecoveryDraft(const QString& root_path, const AircraftRecord& aircraft);

  static bool transitionIssue(
      Project& project, const QString& root_path, const QString& aircraft_id,
      const QString& issue_id, const QString& target_status,
      const QString& note, QString& error);
  static bool undoIssueStatus(
      Project& project, const QString& root_path, const QString& aircraft_id,
      const QString& issue_id, QString& error);
  static QJsonObject searchRecords(
      const AircraftRecord& aircraft, const QString& query,
      int limit = 40);
  static bool addConfiguration(
      Project& project, const QString& root_path, const QString& aircraft_id,
      ConfigurationSnapshot& configuration, QString& error);
  static bool addSortie(
      Project& project, const QString& root_path, const QString& aircraft_id,
      SortieRecord& sortie, QString& error);
  static bool addEvidence(
      Project& project, const QString& root_path, const QString& aircraft_id,
      EvidenceRecord& evidence, QString& error);
  static bool addIssueRecord(
      Project& project, const QString& root_path, const QString& aircraft_id,
      IssueRecord& issue, QString& error);
  static bool addModification(
      Project& project, const QString& root_path, const QString& aircraft_id,
      ModificationRecord& modification, QString& error);
  static bool addRetest(
      Project& project, const QString& root_path, const QString& aircraft_id,
      RetestRecord& retest, QString& error);

  static QString makeAircraftDocument(
      const QString& aircraft_name, const QString& stable_id, const QDateTime& created_at = QDateTime::currentDateTime());
  static QString makeIssueMarkdown(
      const QString& title, const QString& severity, const QString& status, const QString& log_title,
      const QString& observed_at, const QString& phenomenon, const QString& analysis, const QString& conclusion);

  /// QSaveFile-backed UTF-8 write. An existing target is first copied to
  /// `<path>.bak`; the live file is replaced only after flush and commit.
  static bool atomicWriteUtf8(const QString& path, const QByteArray& bytes, QString& error);
};

}  // namespace aircraft_knowledge
