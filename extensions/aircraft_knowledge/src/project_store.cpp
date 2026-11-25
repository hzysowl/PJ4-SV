// SPDX-License-Identifier: MPL-2.0

#include "project_store.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QObject>
#include <QSaveFile>
#include <QSet>
#include <QUuid>

#include <algorithm>

namespace aircraft_knowledge {
using namespace Qt::StringLiterals;
namespace {

constexpr auto kProjectFile = "project.json";
constexpr auto kAircraftDir = "aircraft";
constexpr auto kRecoveryDir = ".aircraft-knowledge/recovery";
constexpr auto kUnknown = "待补充";

QString nowIso() {
  return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QString newId(const char* prefix) {
  return QString::fromLatin1(prefix) + u'_' +
         QUuid::createUuid().toString(QUuid::WithoutBraces).remove(u'-');
}

QString normalizedName(QString value) {
  return value.simplified();
}

QStringList stringListFromJson(const QJsonValue& value) {
  QStringList result;
  for (const QJsonValue& item : value.toArray()) {
    const QString text = item.toString().trimmed();
    if (!text.isEmpty() && !result.contains(text)) {
      result.append(text);
    }
  }
  return result;
}

QJsonArray stringListJson(const QStringList& values) {
  QJsonArray result;
  for (const QString& value : values) {
    result.append(value);
  }
  return result;
}

QJsonObject configurationToJson(const ConfigurationSnapshot& configuration) {
  return {
      {u"id"_s, configuration.id},
      {u"name"_s, configuration.name},
      {u"created_at"_s, configuration.created_at},
      {u"firmware"_s, configuration.firmware},
      {u"power_and_energy"_s, configuration.power_and_energy},
      {u"sensors"_s, configuration.sensors},
      {u"channel_functions"_s, configuration.channel_functions},
      {u"notes"_s, configuration.notes},
      {u"parameters"_s, configuration.parameters},
  };
}

ConfigurationSnapshot configurationFromJson(const QJsonObject& object) {
  ConfigurationSnapshot configuration;
  configuration.id = object.value(u"id"_s).toString();
  configuration.name = object.value(u"name"_s).toString();
  configuration.created_at = object.value(u"created_at"_s).toString();
  configuration.firmware = object.value(u"firmware"_s).toString();
  configuration.power_and_energy = object.value(u"power_and_energy"_s).toString();
  configuration.sensors = object.value(u"sensors"_s).toString();
  configuration.channel_functions = object.value(u"channel_functions"_s).toString();
  configuration.notes = object.value(u"notes"_s).toString();
  configuration.parameters = object.value(u"parameters"_s).toObject();
  return configuration;
}

QJsonObject sortieToJson(const SortieRecord& sortie) {
  return {
      {u"id"_s, sortie.id},
      {u"title"_s, sortie.title},
      {u"started_at"_s, sortie.started_at},
      {u"environment"_s, sortie.environment},
      {u"configuration_id"_s, sortie.configuration_id},
      {u"notes"_s, sortie.notes},
      {u"log_ids"_s, stringListJson(sortie.log_ids)},
      {u"tags"_s, stringListJson(sortie.tags)},
  };
}

SortieRecord sortieFromJson(const QJsonObject& object) {
  SortieRecord sortie;
  sortie.id = object.value(u"id"_s).toString();
  sortie.title = object.value(u"title"_s).toString();
  sortie.started_at = object.value(u"started_at"_s).toString();
  sortie.environment = object.value(u"environment"_s).toString();
  sortie.configuration_id = object.value(u"configuration_id"_s).toString();
  sortie.notes = object.value(u"notes"_s).toString();
  sortie.log_ids = stringListFromJson(object.value(u"log_ids"_s));
  sortie.tags = stringListFromJson(object.value(u"tags"_s));
  return sortie;
}

QJsonObject evidenceToJson(const EvidenceRecord& evidence) {
  return {
      {u"id"_s, evidence.id},
      {u"type"_s, evidence.type},
      {u"title"_s, evidence.title},
      {u"created_at"_s, evidence.created_at},
      {u"log_id"_s, evidence.log_id},
      {u"run_id"_s, evidence.run_id},
      {u"report_path"_s, evidence.report_path},
      {u"time_basis"_s, evidence.time_basis},
      {u"window_start"_s, evidence.window_start},
      {u"window_end"_s, evidence.window_end},
      {u"coverage"_s, evidence.coverage},
      {u"parser_version"_s, evidence.parser_version},
      {u"algorithm_version"_s, evidence.algorithm_version},
      {u"workflow_id"_s, evidence.workflow_id},
      {u"workflow_version"_s, evidence.workflow_version},
      {u"review_status"_s, evidence.review_status},
      {u"signal_ids"_s, stringListJson(evidence.signal_ids)},
      {u"tags"_s, stringListJson(evidence.tags)},
      {u"result"_s, evidence.result},
  };
}

EvidenceRecord evidenceFromJson(const QJsonObject& object) {
  EvidenceRecord evidence;
  evidence.id = object.value(u"id"_s).toString();
  evidence.type = object.value(u"type"_s).toString();
  evidence.title = object.value(u"title"_s).toString();
  evidence.created_at = object.value(u"created_at"_s).toString();
  evidence.log_id = object.value(u"log_id"_s).toString();
  evidence.run_id = object.value(u"run_id"_s).toString();
  evidence.report_path = QDir::fromNativeSeparators(object.value(u"report_path"_s).toString());
  evidence.time_basis = object.value(u"time_basis"_s).toString();
  evidence.window_start = object.value(u"window_start"_s).toString();
  evidence.window_end = object.value(u"window_end"_s).toString();
  evidence.coverage = object.value(u"coverage"_s).toString();
  evidence.parser_version = object.value(u"parser_version"_s).toString();
  evidence.algorithm_version = object.value(u"algorithm_version"_s).toString();
  evidence.workflow_id = object.value(u"workflow_id"_s).toString();
  evidence.workflow_version = object.value(u"workflow_version"_s).toString();
  evidence.review_status = object.value(u"review_status"_s).toString(u"待复核"_s);
  evidence.signal_ids = stringListFromJson(object.value(u"signal_ids"_s));
  evidence.tags = stringListFromJson(object.value(u"tags"_s));
  evidence.result = object.value(u"result"_s).toObject();
  return evidence;
}

QJsonObject issueToJson(const IssueRecord& issue) {
  return {
      {u"id"_s, issue.id},
      {u"title"_s, issue.title},
      {u"created_at"_s, issue.created_at},
      {u"updated_at"_s, issue.updated_at},
      {u"status"_s, issue.status},
      {u"observation"_s, issue.observation},
      {u"hypothesis"_s, issue.hypothesis},
      {u"supporting_evidence_ids"_s, stringListJson(issue.supporting_evidence_ids)},
      {u"opposing_evidence_ids"_s, stringListJson(issue.opposing_evidence_ids)},
      {u"modification_ids"_s, stringListJson(issue.modification_ids)},
      {u"retest_ids"_s, stringListJson(issue.retest_ids)},
      {u"tags"_s, stringListJson(issue.tags)},
      {u"status_history"_s, issue.status_history},
  };
}

IssueRecord issueFromJson(const QJsonObject& object) {
  IssueRecord issue;
  issue.id = object.value(u"id"_s).toString();
  issue.title = object.value(u"title"_s).toString();
  issue.created_at = object.value(u"created_at"_s).toString();
  issue.updated_at = object.value(u"updated_at"_s).toString();
  issue.status = object.value(u"status"_s).toString(u"待复核"_s);
  issue.observation = object.value(u"observation"_s).toString();
  issue.hypothesis = object.value(u"hypothesis"_s).toString();
  issue.supporting_evidence_ids =
      stringListFromJson(object.value(u"supporting_evidence_ids"_s));
  issue.opposing_evidence_ids =
      stringListFromJson(object.value(u"opposing_evidence_ids"_s));
  issue.modification_ids =
      stringListFromJson(object.value(u"modification_ids"_s));
  issue.retest_ids = stringListFromJson(object.value(u"retest_ids"_s));
  issue.tags = stringListFromJson(object.value(u"tags"_s));
  issue.status_history = object.value(u"status_history"_s).toArray();
  return issue;
}

QJsonObject modificationToJson(const ModificationRecord& modification) {
  return {
      {u"id"_s, modification.id},
      {u"title"_s, modification.title},
      {u"created_at"_s, modification.created_at},
      {u"description"_s, modification.description},
      {u"configuration_id"_s, modification.configuration_id},
      {u"implemented_version"_s, modification.implemented_version},
      {u"issue_ids"_s, stringListJson(modification.issue_ids)},
      {u"tags"_s, stringListJson(modification.tags)},
  };
}

ModificationRecord modificationFromJson(const QJsonObject& object) {
  ModificationRecord modification;
  modification.id = object.value(u"id"_s).toString();
  modification.title = object.value(u"title"_s).toString();
  modification.created_at = object.value(u"created_at"_s).toString();
  modification.description = object.value(u"description"_s).toString();
  modification.configuration_id = object.value(u"configuration_id"_s).toString();
  modification.implemented_version =
      object.value(u"implemented_version"_s).toString();
  modification.issue_ids = stringListFromJson(object.value(u"issue_ids"_s));
  modification.tags = stringListFromJson(object.value(u"tags"_s));
  return modification;
}

QJsonObject retestToJson(const RetestRecord& retest) {
  return {
      {u"id"_s, retest.id},
      {u"title"_s, retest.title},
      {u"created_at"_s, retest.created_at},
      {u"sortie_id"_s, retest.sortie_id},
      {u"configuration_id"_s, retest.configuration_id},
      {u"result"_s, retest.result},
      {u"notes"_s, retest.notes},
      {u"evidence_ids"_s, stringListJson(retest.evidence_ids)},
      {u"tags"_s, stringListJson(retest.tags)},
  };
}

RetestRecord retestFromJson(const QJsonObject& object) {
  RetestRecord retest;
  retest.id = object.value(u"id"_s).toString();
  retest.title = object.value(u"title"_s).toString();
  retest.created_at = object.value(u"created_at"_s).toString();
  retest.sortie_id = object.value(u"sortie_id"_s).toString();
  retest.configuration_id = object.value(u"configuration_id"_s).toString();
  retest.result = object.value(u"result"_s).toString();
  retest.notes = object.value(u"notes"_s).toString();
  retest.evidence_ids = stringListFromJson(object.value(u"evidence_ids"_s));
  retest.tags = stringListFromJson(object.value(u"tags"_s));
  return retest;
}

bool sameName(const QString& lhs, const QString& rhs) {
  return normalizedName(lhs).compare(normalizedName(rhs), Qt::CaseInsensitive) == 0;
}

bool ensureSubdirectory(const QString& root_path, const QString& relative, QString& error) {
  QDir root(root_path);
  if (!root.mkpath(relative)) {
    error = QObject::tr("无法创建目录：%1").arg(QDir(root_path).filePath(relative));
    return false;
  }
  return true;
}

/// Resolve a stored relative document path and refuse traversal outside the
/// selected project folder. This keeps a malformed or hostile project.json from
/// reading or overwriting unrelated user files.
bool safeProjectPath(
    const QString& root_path, const QString& relative_path, QString& absolute_path, QString& error) {
  const QFileInfo relative(relative_path);
  if (relative.isAbsolute()) {
    error = QObject::tr("项目内部引用不能是绝对路径：%1").arg(relative_path);
    return false;
  }
  const QString root = QDir(root_path).absolutePath();
  const QString candidate = QDir::cleanPath(QDir(root).absoluteFilePath(relative_path));
  const QString prefix = root.endsWith(u'/') ? root : root + u'/';
  if (candidate != root && !candidate.startsWith(prefix, Qt::CaseSensitive)) {
    error = QObject::tr("项目引用越出了项目目录：%1").arg(relative_path);
    return false;
  }
  absolute_path = candidate;
  return true;
}

QJsonObject logToJson(const LogReference& log) {
  return {
      {u"id"_s, log.id},
      {u"title"_s, log.title},
      {u"path"_s, log.path},
      {u"external"_s, log.external},
      {u"start_time"_s, log.start_time},
      {u"end_time"_s, log.end_time},
      {u"notes"_s, log.notes},
  };
}

LogReference logFromJson(const QJsonObject& object) {
  LogReference log;
  log.id = object.value(u"id"_s).toString();
  log.title = object.value(u"title"_s).toString();
  log.path = QDir::fromNativeSeparators(object.value(u"path"_s).toString());
  log.external = object.value(u"external"_s).toBool(false);
  log.start_time = object.value(u"start_time"_s).toString();
  log.end_time = object.value(u"end_time"_s).toString();
  log.notes = object.value(u"notes"_s).toString();
  return log;
}

QJsonObject aircraftToJson(const AircraftRecord& aircraft) {
  QJsonArray logs;
  for (const LogReference& log : aircraft.logs) {
    logs.append(logToJson(log));
  }
  QJsonArray configurations;
  for (const ConfigurationSnapshot& value : aircraft.configurations) {
    configurations.append(configurationToJson(value));
  }
  QJsonArray sorties;
  for (const SortieRecord& value : aircraft.sorties) {
    sorties.append(sortieToJson(value));
  }
  QJsonArray evidence;
  for (const EvidenceRecord& value : aircraft.evidence) {
    evidence.append(evidenceToJson(value));
  }
  QJsonArray issues;
  for (const IssueRecord& value : aircraft.issues) {
    issues.append(issueToJson(value));
  }
  QJsonArray modifications;
  for (const ModificationRecord& value : aircraft.modifications) {
    modifications.append(modificationToJson(value));
  }
  QJsonArray retests;
  for (const RetestRecord& value : aircraft.retests) {
    retests.append(retestToJson(value));
  }
  return {
      {u"id"_s, aircraft.id},
      {u"name"_s, aircraft.name},
      {u"document"_s, aircraft.document},
      {u"logs"_s, logs},
      {u"configurations"_s, configurations},
      {u"sorties"_s, sorties},
      {u"evidence"_s, evidence},
      {u"issues"_s, issues},
      {u"modifications"_s, modifications},
      {u"retests"_s, retests},
  };
}

AircraftRecord aircraftFromJson(const QJsonObject& object) {
  AircraftRecord aircraft;
  aircraft.id = object.value(u"id"_s).toString();
  aircraft.name = object.value(u"name"_s).toString();
  aircraft.document = QDir::fromNativeSeparators(object.value(u"document"_s).toString());
  const QJsonArray logs = object.value(u"logs"_s).toArray();
  for (const QJsonValue& value : logs) {
    if (value.isObject()) {
      aircraft.logs.push_back(logFromJson(value.toObject()));
    }
  }
  for (const QJsonValue& value :
       object.value(u"configurations"_s).toArray()) {
    if (value.isObject()) {
      aircraft.configurations.push_back(configurationFromJson(value.toObject()));
    }
  }
  for (const QJsonValue& value : object.value(u"sorties"_s).toArray()) {
    if (value.isObject()) {
      aircraft.sorties.push_back(sortieFromJson(value.toObject()));
    }
  }
  for (const QJsonValue& value : object.value(u"evidence"_s).toArray()) {
    if (value.isObject()) {
      aircraft.evidence.push_back(evidenceFromJson(value.toObject()));
    }
  }
  for (const QJsonValue& value : object.value(u"issues"_s).toArray()) {
    if (value.isObject()) {
      aircraft.issues.push_back(issueFromJson(value.toObject()));
    }
  }
  for (const QJsonValue& value : object.value(u"modifications"_s).toArray()) {
    if (value.isObject()) {
      aircraft.modifications.push_back(modificationFromJson(value.toObject()));
    }
  }
  for (const QJsonValue& value : object.value(u"retests"_s).toArray()) {
    if (value.isObject()) {
      aircraft.retests.push_back(retestFromJson(value.toObject()));
    }
  }
  return aircraft;
}

QByteArray serialiseProject(const Project& project) {
  QJsonArray aircraft;
  for (const AircraftRecord& record : project.aircraft) {
    aircraft.append(aircraftToJson(record));
  }
  const QJsonObject object{
      {u"schema_version"_s, project.schema_version},
      {u"project_id"_s, project.project_id},
      {u"name"_s, project.name},
      {u"created_at"_s, project.created_at},
      {u"updated_at"_s, project.updated_at},
      {u"aircraft"_s, aircraft},
  };
  return QJsonDocument(object).toJson(QJsonDocument::Indented);
}

bool validateProject(const Project& project, const QString& root_path, QString& error) {
  if (project.schema_version < 1 || project.schema_version > kProjectSchemaVersion) {
    error = QObject::tr("不支持项目 schema_version=%1，本版本支持 %2。")
                .arg(project.schema_version)
                .arg(kProjectSchemaVersion);
    return false;
  }
  if (project.project_id.trimmed().isEmpty() || project.name.trimmed().isEmpty()) {
    error = QObject::tr("project.json 缺少稳定的 project_id 或项目名称。");
    return false;
  }

  QSet<QString> aircraft_ids;
  for (const AircraftRecord& aircraft : project.aircraft) {
    if (aircraft.id.trimmed().isEmpty() || aircraft.name.trimmed().isEmpty()) {
      error = QObject::tr("project.json 中存在缺少稳定 ID 或名称的飞机。");
      return false;
    }
    if (aircraft_ids.contains(aircraft.id)) {
      error = QObject::tr("project.json 中存在重复飞机 ID：%1").arg(aircraft.id);
      return false;
    }
    aircraft_ids.insert(aircraft.id);

    QString absolute_document;
    if (!safeProjectPath(root_path, aircraft.document, absolute_document, error)) {
      return false;
    }
    for (const LogReference& log : aircraft.logs) {
      if (!log.external) {
        QString absolute_log;
        if (!safeProjectPath(root_path, log.path, absolute_log, error)) {
          return false;
        }
      }
    }

    QSet<QString> record_ids;
    const auto unique_id = [&](const QString& id, const QString& kind) {
      if (id.trimmed().isEmpty() || record_ids.contains(id)) {
        error = QObject::tr("飞机“%1”存在缺失或重复的%2 ID：%3")
                    .arg(aircraft.name, kind, id);
        return false;
      }
      record_ids.insert(id);
      return true;
    };
    for (const ConfigurationSnapshot& value : aircraft.configurations) {
      if (!unique_id(value.id, QObject::tr("配置"))) {
        return false;
      }
    }
    for (const SortieRecord& value : aircraft.sorties) {
      if (!unique_id(value.id, QObject::tr("架次"))) {
        return false;
      }
    }
    for (const EvidenceRecord& value : aircraft.evidence) {
      if (!unique_id(value.id, QObject::tr("证据"))) {
        return false;
      }
    }
    for (const IssueRecord& value : aircraft.issues) {
      if (!unique_id(value.id, QObject::tr("问题"))) {
        return false;
      }
    }
    for (const ModificationRecord& value : aircraft.modifications) {
      if (!unique_id(value.id, QObject::tr("修改"))) {
        return false;
      }
    }
    for (const RetestRecord& value : aircraft.retests) {
      if (!unique_id(value.id, QObject::tr("复测"))) {
        return false;
      }
    }
  }
  return true;
}

bool writeBackupCopy(const QString& path, QString& error) {
  QFile source(path);
  if (!source.exists()) {
    return true;
  }
  if (!source.open(QIODevice::ReadOnly)) {
    error = QObject::tr("无法读取现有文件以创建备份：%1").arg(source.errorString());
    return false;
  }
  const QByteArray previous = source.readAll();
  if (source.error() != QFileDevice::NoError) {
    error = QObject::tr("读取现有文件失败：%1").arg(source.errorString());
    return false;
  }
  QSaveFile backup(path + u".bak");
  if (!backup.open(QIODevice::WriteOnly)) {
    error = QObject::tr("无法创建备份文件：%1").arg(backup.errorString());
    return false;
  }
  if (backup.write(previous) != previous.size() || !backup.commit()) {
    error = QObject::tr("写入备份文件失败：%1").arg(backup.errorString());
    return false;
  }
  return true;
}

}  // namespace

ProjectLoadResult ProjectStore::loadProject(const QString& root_path) {
  ProjectLoadResult result;
  const QString path = QDir(root_path).filePath(QString::fromLatin1(kProjectFile));
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    result.error = QObject::tr("无法打开项目文件：%1\n%2").arg(path, file.errorString());
    return result;
  }

  QJsonParseError parse_error;
  const QJsonDocument json = QJsonDocument::fromJson(file.readAll(), &parse_error);
  file.close();
  if (parse_error.error != QJsonParseError::NoError || !json.isObject()) {
    result.error = QObject::tr("项目文件不是有效 JSON：%1（偏移 %2）")
                       .arg(parse_error.errorString())
                       .arg(parse_error.offset);
    return result;
  }

  const QJsonObject object = json.object();
  Project project;
  project.schema_version = object.value(u"schema_version"_s).toInt();
  project.project_id = object.value(u"project_id"_s).toString();
  project.name = object.value(u"name"_s).toString();
  project.created_at = object.value(u"created_at"_s).toString();
  project.updated_at = object.value(u"updated_at"_s).toString();
  project.root_path = QDir(root_path).absolutePath();
  for (const QJsonValue& value : object.value(u"aircraft"_s).toArray()) {
    if (value.isObject()) {
      project.aircraft.push_back(aircraftFromJson(value.toObject()));
    }
  }

  if (!validateProject(project, root_path, result.error)) {
    return result;
  }
  if (project.schema_version == 1) {
    project.schema_version = kProjectSchemaVersion;
    if (!atomicWriteUtf8(
            QDir(root_path).filePath(QString::fromLatin1(kProjectFile)),
            serialiseProject(project), result.error)) {
      result.error =
          QObject::tr("项目从 schema 1 迁移到 schema 2 失败：%1").arg(result.error);
      return result;
    }
  }
  result.project = std::move(project);
  return result;
}

bool ProjectStore::createProject(
    const QString& root_path, const QString& name, Project& project, QString& error) {
  const QString clean_name = normalizedName(name);
  if (clean_name.isEmpty()) {
    error = QObject::tr("项目名称不能为空。");
    return false;
  }
  QDir root(root_path);
  if (!root.exists() && !QDir().mkpath(root_path)) {
    error = QObject::tr("无法创建项目目录：%1").arg(root_path);
    return false;
  }
  if (QFileInfo::exists(root.filePath(QString::fromLatin1(kProjectFile)))) {
    error = QObject::tr("该文件夹中已经存在 project.json，请使用“打开项目”。");
    return false;
  }
  if (!ensureSubdirectory(root_path, QString::fromLatin1(kAircraftDir), error) ||
      !ensureSubdirectory(root_path, QString::fromLatin1(kRecoveryDir), error)) {
    return false;
  }

  const QString timestamp = nowIso();
  project = Project{};
  project.project_id = newId("project");
  project.name = clean_name;
  project.created_at = timestamp;
  project.updated_at = timestamp;
  project.root_path = QDir(root_path).absolutePath();
  return saveProject(project, root_path, error);
}

bool ProjectStore::saveProject(Project& project, const QString& root_path, QString& error) {
  project.updated_at = nowIso();
  project.root_path = QDir(root_path).absolutePath();
  if (!validateProject(project, root_path, error)) {
    return false;
  }
  QDir root(root_path);
  if (!root.exists() && !QDir().mkpath(root_path)) {
    error = QObject::tr("项目目录不存在且无法创建：%1").arg(root_path);
    return false;
  }
  return atomicWriteUtf8(
      root.filePath(QString::fromLatin1(kProjectFile)), serialiseProject(project), error);
}

bool ProjectStore::createAircraft(
    Project& project, const QString& root_path, const QString& name, AircraftRecord& aircraft, QString& error) {
  const QString clean_name = normalizedName(name);
  if (clean_name.isEmpty()) {
    error = QObject::tr("飞机名称不能为空。");
    return false;
  }
  if (std::ranges::any_of(project.aircraft, [&](const AircraftRecord& existing) {
        return sameName(existing.name, clean_name);
      })) {
    error = QObject::tr("项目中已经存在同名飞机“%1”。").arg(clean_name);
    return false;
  }

  aircraft = AircraftRecord{};
  aircraft.id = newId("aircraft");
  aircraft.name = clean_name;
  aircraft.document = QStringLiteral("%1/%2.md").arg(QString::fromLatin1(kAircraftDir), aircraft.id);

  const QString absolute_document =
      QDir(root_path).filePath(QDir::fromNativeSeparators(aircraft.document));
  if (!QDir().mkpath(QFileInfo(absolute_document).absolutePath())) {
    error = QObject::tr("无法创建飞机文档目录。");
    return false;
  }
  if (!atomicWriteUtf8(
          absolute_document, makeAircraftDocument(clean_name, aircraft.id).toUtf8(), error)) {
    return false;
  }

  project.aircraft.push_back(aircraft);
  if (!saveProject(project, root_path, error)) {
    project.aircraft.removeLast();
    QFile::remove(absolute_document);
    return false;
  }
  return true;
}

bool ProjectStore::loadAircraftDocument(
    const Project& project, const AircraftRecord& aircraft, QString& document, QString& error) {
  QString path;
  if (!safeProjectPath(project.root_path, aircraft.document, path, error)) {
    return false;
  }
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    error = QObject::tr("无法打开飞机档案：%1\n%2").arg(path, file.errorString());
    return false;
  }
  document = QString::fromUtf8(file.readAll());
  return true;
}

bool ProjectStore::saveAircraftDocument(
    const Project& project, const AircraftRecord& aircraft, const QString& document, QString& error) {
  QString absolute;
  if (!safeProjectPath(project.root_path, aircraft.document, absolute, error)) {
    return false;
  }
  return atomicWriteUtf8(absolute, document.toUtf8(), error);
}

QString ProjectStore::documentPath(const QString& root_path, const AircraftRecord& aircraft) {
  QString absolute;
  QString ignored;
  if (!safeProjectPath(root_path, aircraft.document, absolute, ignored)) {
    return {};
  }
  return absolute;
}

QString ProjectStore::resolveLogPath(const QString& root_path, const LogReference& log) {
  if (log.external) {
    return QDir::cleanPath(QDir::fromNativeSeparators(log.path));
  }
  QString absolute;
  QString ignored;
  if (!safeProjectPath(root_path, log.path, absolute, ignored)) {
    return {};
  }
  return absolute;
}

bool ProjectStore::logExists(const QString& root_path, const LogReference& log) {
  const QString path = resolveLogPath(root_path, log);
  return !path.isEmpty() && QFileInfo::exists(path);
}

LogReference ProjectStore::makeLogReference(
    const QString& root_path, const QString& selected_path, const QString& title) {
  LogReference log;
  log.id = newId("log");
  const QFileInfo selected(selected_path);
  log.title = title.trimmed().isEmpty() ? selected.fileName() : title.trimmed();
  log.start_time = kUnknown;
  log.end_time = kUnknown;
  log.notes = kUnknown;

  const QString root = QDir(root_path).canonicalPath();
  const QString absolute = selected.canonicalFilePath();
  const QString prefix = root.endsWith(u'/') ? root : root + u'/';
  if (!root.isEmpty() && !absolute.isEmpty() && absolute.startsWith(prefix, Qt::CaseSensitive)) {
    log.external = false;
    log.path = QDir(root).relativeFilePath(absolute);
  } else {
    log.external = true;
    log.path = selected.absoluteFilePath();
  }
  log.path = QDir::fromNativeSeparators(log.path);
  return log;
}

QString ProjectStore::recoveryPath(const QString& root_path, const AircraftRecord& aircraft) {
  return QDir(root_path).filePath(
      QStringLiteral("%1/%2.autosave.md").arg(QString::fromLatin1(kRecoveryDir), aircraft.id));
}

bool ProjectStore::saveRecoveryDraft(
    const QString& root_path, const AircraftRecord& aircraft, const QString& document, QString& error) {
  const QString path = recoveryPath(root_path, aircraft);
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
    error = QObject::tr("无法创建恢复草稿目录。");
    return false;
  }
  return atomicWriteUtf8(path, document.toUtf8(), error);
}

std::optional<QString> ProjectStore::loadRecoveryDraft(
    const QString& root_path, const AircraftRecord& aircraft) {
  QFile file(recoveryPath(root_path, aircraft));
  if (!file.open(QIODevice::ReadOnly)) {
    return std::nullopt;
  }
  return QString::fromUtf8(file.readAll());
}

bool ProjectStore::clearRecoveryDraft(const QString& root_path, const AircraftRecord& aircraft) {
  const QString path = recoveryPath(root_path, aircraft);
  return !QFileInfo::exists(path) || QFile::remove(path);
}

bool ProjectStore::transitionIssue(
    Project& project, const QString& root_path, const QString& aircraft_id,
    const QString& issue_id, const QString& target_status,
    const QString& note, QString& error) {
  AircraftRecord* owner = nullptr;
  for (AircraftRecord& aircraft : project.aircraft) {
    if (aircraft.id == aircraft_id) {
      owner = &aircraft;
      break;
    }
  }
  if (owner == nullptr) {
    error = QObject::tr("问题所属飞机不存在：%1").arg(aircraft_id);
    return false;
  }
  IssueRecord* issue = nullptr;
  for (IssueRecord& candidate : owner->issues) {
    if (candidate.id == issue_id) {
      issue = &candidate;
      break;
    }
  }
  if (issue == nullptr) {
    error = QObject::tr("问题记录不存在：%1").arg(issue_id);
    return false;
  }

  const bool valid_transition =
      (issue->status == QStringLiteral("待复核") &&
       target_status == QStringLiteral("已复核待验证")) ||
      (issue->status == QStringLiteral("已复核待验证") &&
       (target_status == QStringLiteral("验证通过") ||
        target_status == QStringLiteral("验证未通过"))) ||
      (issue->status == QStringLiteral("验证未通过") &&
       target_status == QStringLiteral("已复核待验证"));
  if (!valid_transition) {
    error = QObject::tr("不允许从“%1”直接变更为“%2”。")
                .arg(issue->status, target_status);
    return false;
  }
  if (target_status == QStringLiteral("验证通过")) {
    if (issue->retest_ids.isEmpty()) {
      error = QObject::tr("验证通过前必须关联至少一条实测复测记录。");
      return false;
    }
    for (const QString& retest_id : issue->retest_ids) {
      const bool exists = std::ranges::any_of(
          owner->retests,
          [&](const RetestRecord& retest) { return retest.id == retest_id; });
      if (!exists) {
        error = QObject::tr("关联的复测记录不存在：%1").arg(retest_id);
        return false;
      }
    }
  }

  const QString now = nowIso();
  issue->status = target_status;
  issue->updated_at = now;
  issue->status_history.append(
      QJsonObject{
          {u"status"_s, target_status},
          {u"at"_s, now},
          {u"note"_s, note.trimmed()},
          {u"actor"_s, u"user"_s},
      });
  if (!saveProject(project, root_path, error)) {
    return false;
  }
  return true;
}

bool ProjectStore::undoIssueStatus(
    Project& project, const QString& root_path, const QString& aircraft_id,
    const QString& issue_id, QString& error) {
  AircraftRecord* owner = nullptr;
  for (AircraftRecord& aircraft : project.aircraft) {
    if (aircraft.id == aircraft_id) {
      owner = &aircraft;
      break;
    }
  }
  if (owner == nullptr) {
    error = QObject::tr("问题所属飞机不存在：%1").arg(aircraft_id);
    return false;
  }
  IssueRecord* issue = nullptr;
  for (IssueRecord& candidate : owner->issues) {
    if (candidate.id == issue_id) {
      issue = &candidate;
      break;
    }
  }
  if (issue == nullptr) {
    error = QObject::tr("问题记录不存在：%1").arg(issue_id);
    return false;
  }
  if (issue->status_history.size() < 2) {
    error = QObject::tr("没有可撤销的状态历史。");
    return false;
  }
  issue->status_history.removeLast();
  const QJsonObject previous = issue->status_history.last().toObject();
  issue->status = previous.value(u"status"_s).toString();
  issue->updated_at = nowIso();
  issue->status_history.append(
      QJsonObject{
          {u"status"_s, issue->status},
          {u"at"_s, issue->updated_at},
          {u"note"_s, u"用户撤销上一状态"_s},
          {u"actor"_s, u"user"_s},
      });
  return saveProject(project, root_path, error);
}

QJsonObject ProjectStore::searchRecords(
    const AircraftRecord& aircraft, const QString& query, int limit) {
  const QString needle = query.trimmed();
  const auto matches = [&](const QStringList& fields) {
    if (needle.isEmpty()) {
      return true;
    }
    for (const QString& field : fields) {
      if (field.contains(needle, Qt::CaseInsensitive)) {
        return true;
      }
    }
    return false;
  };
  QJsonArray items;
  const auto append = [&](const QString& type, const QString& id,
                          const QString& title, const QString& status,
                          const QStringList& fields, const QStringList& tags,
                          const QJsonObject& detail) {
    const bool tag_match =
        tags.join(u'\n').contains(needle, Qt::CaseInsensitive);
    if (items.size() >= limit ||
        (!needle.isEmpty() && !matches(fields) && !tag_match)) {
      return;
    }
    items.append(
        QJsonObject{
            {u"type"_s, type},
            {u"id"_s, id},
            {u"title"_s, title},
            {u"status"_s, status},
            {u"tags"_s, stringListJson(tags)},
            {u"detail"_s, detail},
        });
  };
  for (const ConfigurationSnapshot& value : aircraft.configurations) {
    append(
        u"configuration"_s, value.id, value.name, u"历史快照"_s,
        {value.firmware, value.power_and_energy, value.sensors,
         value.channel_functions, value.notes},
        {}, configurationToJson(value));
  }
  for (const SortieRecord& value : aircraft.sorties) {
    append(
        u"sortie"_s, value.id, value.title, u"架次"_s,
        {value.environment, value.configuration_id, value.notes},
        value.tags, sortieToJson(value));
  }
  for (const EvidenceRecord& value : aircraft.evidence) {
    append(
        u"evidence"_s, value.id, value.title, value.review_status,
        {value.type, value.log_id, value.run_id, value.workflow_id},
        value.tags, evidenceToJson(value));
  }
  for (const IssueRecord& value : aircraft.issues) {
    append(
        u"issue"_s, value.id, value.title, value.status,
        {value.observation, value.hypothesis},
        value.tags, issueToJson(value));
  }
  for (const ModificationRecord& value : aircraft.modifications) {
    append(
        u"modification"_s, value.id, value.title, u"已记录"_s,
        {value.description, value.implemented_version},
        value.tags, modificationToJson(value));
  }
  for (const RetestRecord& value : aircraft.retests) {
    append(
        u"retest"_s, value.id, value.title, value.result,
        {value.notes, value.sortie_id, value.configuration_id},
        value.tags, retestToJson(value));
  }
  return QJsonObject{
      {u"query"_s, query},
      {u"count"_s, items.size()},
      {u"truncated"_s, items.size() >= limit},
      {u"items"_s, items},
  };
}

namespace {

AircraftRecord* mutableAircraft(Project& project, const QString& aircraft_id) {
  for (AircraftRecord& aircraft : project.aircraft) {
    if (aircraft.id == aircraft_id) {
      return &aircraft;
    }
  }
  return nullptr;
}

}  // namespace

bool ProjectStore::addConfiguration(
    Project& project, const QString& root_path, const QString& aircraft_id,
    ConfigurationSnapshot& configuration, QString& error) {
  AircraftRecord* aircraft = mutableAircraft(project, aircraft_id);
  if (aircraft == nullptr || configuration.name.trimmed().isEmpty()) {
    error = QObject::tr("配置快照缺少目标飞机或名称。");
    return false;
  }
  configuration.id = newId("config");
  configuration.created_at = nowIso();
  aircraft->configurations.push_back(configuration);
  if (!saveProject(project, root_path, error)) {
    aircraft->configurations.removeLast();
    return false;
  }
  return true;
}

bool ProjectStore::addSortie(
    Project& project, const QString& root_path, const QString& aircraft_id,
    SortieRecord& sortie, QString& error) {
  AircraftRecord* aircraft = mutableAircraft(project, aircraft_id);
  if (aircraft == nullptr || sortie.title.trimmed().isEmpty()) {
    error = QObject::tr("架次记录缺少目标飞机或标题。");
    return false;
  }
  if (!sortie.configuration_id.isEmpty()) {
    const bool exists = std::ranges::any_of(
        aircraft->configurations, [&](const ConfigurationSnapshot& value) {
          return value.id == sortie.configuration_id;
        });
    if (!exists) {
      error = QObject::tr("架次绑定的配置快照不存在：%1")
                  .arg(sortie.configuration_id);
      return false;
    }
  }
  for (const QString& log_id : sortie.log_ids) {
    const bool exists = std::ranges::any_of(
        aircraft->logs,
        [&](const LogReference& log) { return log.id == log_id; });
    if (!exists) {
      error = QObject::tr("架次包含未登记的日志 ID：%1").arg(log_id);
      return false;
    }
  }
  sortie.id = newId("sortie");
  if (sortie.started_at.trimmed().isEmpty()) {
    sortie.started_at = nowIso();
  }
  aircraft->sorties.push_back(sortie);
  if (!saveProject(project, root_path, error)) {
    aircraft->sorties.removeLast();
    return false;
  }
  return true;
}

bool ProjectStore::addEvidence(
    Project& project, const QString& root_path, const QString& aircraft_id,
    EvidenceRecord& evidence, QString& error) {
  AircraftRecord* aircraft = mutableAircraft(project, aircraft_id);
  if (aircraft == nullptr || evidence.run_id.trimmed().isEmpty() ||
      evidence.log_id.trimmed().isEmpty()) {
    error = QObject::tr("证据缺少目标飞机、运行 ID 或日志身份。");
    return false;
  }
  const bool log_exists = std::ranges::any_of(
      aircraft->logs,
      [&](const LogReference& log) { return log.id == evidence.log_id; });
  if (!log_exists) {
    error = QObject::tr("证据关联了未登记的日志：%1").arg(evidence.log_id);
    return false;
  }
  if (std::ranges::any_of(
          aircraft->evidence,
          [&](const EvidenceRecord& value) {
            return value.run_id == evidence.run_id;
          })) {
    return true;
  }
  evidence.id = newId("evidence");
  evidence.created_at = nowIso();
  evidence.review_status = QStringLiteral("待复核");
  aircraft->evidence.push_back(evidence);
  if (!saveProject(project, root_path, error)) {
    aircraft->evidence.removeLast();
    return false;
  }
  return true;
}

bool ProjectStore::addIssueRecord(
    Project& project, const QString& root_path, const QString& aircraft_id,
    IssueRecord& issue, QString& error) {
  AircraftRecord* aircraft = mutableAircraft(project, aircraft_id);
  if (aircraft == nullptr || issue.title.trimmed().isEmpty()) {
    error = QObject::tr("问题记录缺少目标飞机或标题。");
    return false;
  }
  issue.id = newId("issue");
  issue.created_at = nowIso();
  issue.updated_at = issue.created_at;
  issue.status = QStringLiteral("待复核");
  issue.status_history.append(
      QJsonObject{
          {u"status"_s, issue.status},
          {u"at"_s, issue.created_at},
          {u"note"_s, u"用户创建问题记录"_s},
          {u"actor"_s, u"user"_s},
      });
  aircraft->issues.push_back(issue);
  if (!saveProject(project, root_path, error)) {
    aircraft->issues.removeLast();
    return false;
  }
  return true;
}

bool ProjectStore::addModification(
    Project& project, const QString& root_path, const QString& aircraft_id,
    ModificationRecord& modification, QString& error) {
  AircraftRecord* aircraft = mutableAircraft(project, aircraft_id);
  if (aircraft == nullptr || modification.title.trimmed().isEmpty()) {
    error = QObject::tr("修改记录缺少目标飞机或标题。");
    return false;
  }
  if (!modification.configuration_id.isEmpty()) {
    const bool exists = std::ranges::any_of(
        aircraft->configurations, [&](const ConfigurationSnapshot& value) {
          return value.id == modification.configuration_id;
        });
    if (!exists) {
      error = QObject::tr("修改关联的配置快照不存在：%1")
                  .arg(modification.configuration_id);
      return false;
    }
  }
  modification.id = newId("modification");
  modification.created_at = nowIso();
  aircraft->modifications.push_back(modification);
  if (!saveProject(project, root_path, error)) {
    aircraft->modifications.removeLast();
    return false;
  }
  return true;
}

bool ProjectStore::addRetest(
    Project& project, const QString& root_path, const QString& aircraft_id,
    RetestRecord& retest, QString& error) {
  AircraftRecord* aircraft = mutableAircraft(project, aircraft_id);
  if (aircraft == nullptr || retest.title.trimmed().isEmpty()) {
    error = QObject::tr("复测记录缺少目标飞机或标题。");
    return false;
  }
  if (!retest.sortie_id.isEmpty()) {
    const bool exists = std::ranges::any_of(
        aircraft->sorties,
        [&](const SortieRecord& value) { return value.id == retest.sortie_id; });
    if (!exists) {
      error = QObject::tr("复测关联的架次不存在：%1").arg(retest.sortie_id);
      return false;
    }
  }
  for (const QString& evidence_id : retest.evidence_ids) {
    const bool exists = std::ranges::any_of(
        aircraft->evidence,
        [&](const EvidenceRecord& value) { return value.id == evidence_id; });
    if (!exists) {
      error = QObject::tr("复测关联的证据不存在：%1").arg(evidence_id);
      return false;
    }
  }
  retest.id = newId("retest");
  retest.created_at = nowIso();
  aircraft->retests.push_back(retest);
  if (!saveProject(project, root_path, error)) {
    aircraft->retests.removeLast();
    return false;
  }
  return true;
}

QString ProjectStore::makeAircraftDocument(
    const QString& aircraft_name, const QString& stable_id, const QDateTime& created_at) {
  return QStringLiteral(
             "# %1\n\n"
             "> 建档日期：%2  \n"
             "> 稳定 ID：`%3`  \n"
             "> 文档状态：待补充\n\n"
             "## 一、飞机档案\n\n"
             "- 机型与版本：待补充\n"
             "- 机号/呼号：待补充\n"
             "- 飞控与固件：待补充\n"
             "- 动力与能源系统：待补充\n"
             "- 传感器与执行机构：待补充\n"
             "- 通信链路：待补充\n"
             "- 维护与改装记录：待补充\n\n"
             "> v0.6 的配置快照、架次、证据、问题、修改和复测以稳定 ID 保存在 "
             "project.json，并通过“记录与流程”页编辑。\n\n"
             "## 二、问题与经验\n\n"
             "暂无记录。使用“添加问题记录”生成结构化问题卡。\n\n"
             "## 三、分析流程卡\n\n"
             "### 日志分析流程\n\n"
             "1. 确认飞机与日志版本：待补充\n"
             "2. 对齐时间轴与飞行阶段：待补充\n"
             "3. 建立关键参数基线：待补充\n"
             "4. 验证异常与关联证据：待补充\n"
             "5. 记录结论、限制与后续动作：待补充\n")
      .arg(aircraft_name, created_at.toLocalTime().toString(u"yyyy-MM-dd HH:mm:ss"), stable_id);
}

QString ProjectStore::makeIssueMarkdown(
    const QString& title, const QString& severity, const QString& status, const QString& log_title,
    const QString& observed_at, const QString& phenomenon, const QString& analysis, const QString& conclusion) {
  const auto valueOrUnknown = [](const QString& value) {
    return value.trimmed().isEmpty() ? QString::fromUtf8(kUnknown) : value.trimmed();
  };
  return QStringLiteral(
             "\n### 问题：%1\n\n"
             "- 记录时间：%2\n"
             "- 严重程度：%3\n"
             "- 状态：%4\n"
             "- 关联日志：%5\n\n"
             "#### 现象\n\n%6\n\n"
             "#### 分析与证据\n\n%7\n\n"
             "#### 处理与结论\n\n%8\n")
      .arg(
          valueOrUnknown(title), observed_at.trimmed().isEmpty()
                                     ? QDateTime::currentDateTime().toString(u"yyyy-MM-dd HH:mm:ss")
                                     : observed_at.trimmed(),
          valueOrUnknown(severity), valueOrUnknown(status), valueOrUnknown(log_title),
          valueOrUnknown(phenomenon), valueOrUnknown(analysis), valueOrUnknown(conclusion));
}

bool ProjectStore::atomicWriteUtf8(const QString& path, const QByteArray& bytes, QString& error) {
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
    error = QObject::tr("无法创建目标目录：%1").arg(QFileInfo(path).absolutePath());
    return false;
  }
  if (!writeBackupCopy(path, error)) {
    return false;
  }

  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    error = QObject::tr("无法写入文件：%1\n%2").arg(path, file.errorString());
    return false;
  }
  if (file.write(bytes) != bytes.size()) {
    error = QObject::tr("写入文件不完整：%1\n%2").arg(path, file.errorString());
    file.cancelWriting();
    return false;
  }
  if (!file.commit()) {
    error = QObject::tr("原子提交文件失败：%1\n%2").arg(path, file.errorString());
    return false;
  }
  return true;
}

}  // namespace aircraft_knowledge
