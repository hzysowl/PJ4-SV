// SPDX-License-Identifier: MPL-2.0

#include "workflow_catalog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

namespace aircraft_knowledge {
namespace {

constexpr const char* kBuiltinWorkflows[] = {
    ":/aircraft_knowledge/workflows/attitude_rate_tracking.json",
    ":/aircraft_knowledge/workflows/power_change.json",
    ":/aircraft_knowledge/workflows/mode_error_events.json",
};

bool validId(const QString& id) {
  static const QRegularExpression expression(
      QStringLiteral("^[a-z][a-z0-9_]{1,63}$"));
  return expression.match(id).hasMatch();
}

bool parseDefinition(
    const QString& path, const QByteArray& bytes, const QString& source,
    AnalysisWorkflowDefinition& definition, QString& error) {
  QJsonParseError parse_error;
  const QJsonDocument document =
      QJsonDocument::fromJson(bytes, &parse_error);
  if (parse_error.error != QJsonParseError::NoError ||
      !document.isObject()) {
    error = QStringLiteral("流程定义不是有效 JSON：%1（%2）")
                .arg(path, parse_error.errorString());
    return false;
  }
  const QJsonObject object = document.object();
  definition.id = object.value(QStringLiteral("id")).toString();
  definition.title = object.value(QStringLiteral("title")).toString();
  definition.version =
      object.value(QStringLiteral("version")).toString();
  definition.json = object;
  definition.source = source;
  if (!validId(definition.id) || definition.title.trimmed().isEmpty() ||
      definition.version.trimmed().isEmpty() ||
      !object.value(QStringLiteral("steps")).isArray() ||
      object.value(QStringLiteral("steps")).toArray().isEmpty()) {
    error = QStringLiteral("流程定义缺少合法 ID、标题、版本或步骤：%1")
                .arg(path);
    return false;
  }
  return true;
}

bool loadPath(
    const QString& path, const QString& source,
    AnalysisWorkflowDefinition& definition, QString& error) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    error = QStringLiteral("无法读取流程定义：%1").arg(path);
    return false;
  }
  return parseDefinition(path, file.readAll(), source, definition, error);
}

}  // namespace

QList<AnalysisWorkflowDefinition> WorkflowCatalog::loadAll(
    const QString& project_root, QString& error) {
  error.clear();
  QList<AnalysisWorkflowDefinition> definitions;
  QHash<QString, int> indexes;
  for (const char* resource : kBuiltinWorkflows) {
    AnalysisWorkflowDefinition definition;
    if (!loadPath(
            QString::fromLatin1(resource), QStringLiteral("builtin"),
            definition, error)) {
      return {};
    }
    indexes.insert(definition.id, definitions.size());
    definitions.append(definition);
  }
  if (!project_root.isEmpty()) {
    const QDir directory(
        QDir(project_root).filePath(QStringLiteral("workflows")));
    const QStringList files = directory.entryList(
        {QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    for (const QString& name : files) {
      AnalysisWorkflowDefinition definition;
      const QString path = directory.filePath(name);
      if (!loadPath(path, QStringLiteral("project"), definition, error)) {
        return {};
      }
      if (indexes.contains(definition.id)) {
        definitions[indexes.value(definition.id)] = definition;
      } else {
        indexes.insert(definition.id, definitions.size());
        definitions.append(definition);
      }
    }
  }
  return definitions;
}

bool WorkflowCatalog::find(
    const QString& project_root, const QString& workflow_id,
    AnalysisWorkflowDefinition& definition, QString& error) {
  const QList<AnalysisWorkflowDefinition> definitions =
      loadAll(project_root, error);
  if (!error.isEmpty()) {
    return false;
  }
  for (const AnalysisWorkflowDefinition& candidate : definitions) {
    if (candidate.id == workflow_id) {
      definition = candidate;
      return true;
    }
  }
  error = QStringLiteral("未知分析流程：%1").arg(workflow_id);
  return false;
}

QJsonArray WorkflowCatalog::indexJson(
    const QList<AnalysisWorkflowDefinition>& definitions) {
  QJsonArray index;
  for (const AnalysisWorkflowDefinition& definition : definitions) {
    index.append(
        QJsonObject{
            {QStringLiteral("id"), definition.id},
            {QStringLiteral("title"), definition.title},
            {QStringLiteral("version"), definition.version},
            {QStringLiteral("source"), definition.source},
            {QStringLiteral("applicability"),
             definition.json.value(QStringLiteral("applicability"))},
            {QStringLiteral("prerequisites"),
             definition.json.value(QStringLiteral("prerequisites"))},
            {QStringLiteral("limitations"),
             definition.json.value(QStringLiteral("limitations"))},
        });
  }
  return index;
}

}  // namespace aircraft_knowledge
