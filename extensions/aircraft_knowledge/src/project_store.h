#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <optional>

namespace aircraft_knowledge {

/// Current on-disk project schema. Readers reject unknown newer schemas rather
/// than silently dropping fields they do not understand.
inline constexpr int kProjectSchemaVersion = 1;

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

/// One aircraft owns one Markdown document. Issues and analysis cards live in
/// that document; project.json stores only identity, routing and log metadata.
struct AircraftRecord {
  QString id;
  QString name;
  QString document;
  QList<LogReference> logs;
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
