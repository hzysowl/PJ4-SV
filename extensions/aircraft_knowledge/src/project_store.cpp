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
  return {
      {u"id"_s, aircraft.id},
      {u"name"_s, aircraft.name},
      {u"document"_s, aircraft.document},
      {u"logs"_s, logs},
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
  if (project.schema_version != kProjectSchemaVersion) {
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
