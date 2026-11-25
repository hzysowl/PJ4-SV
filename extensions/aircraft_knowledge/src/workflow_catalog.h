#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QJsonObject>
#include <QJsonArray>
#include <QList>
#include <QString>

namespace aircraft_knowledge {

struct AnalysisWorkflowDefinition {
  QString id;
  QString title;
  QString version;
  QString source;
  QJsonObject json;
};

/// Loads the three built-in declarative workflow definitions, then overlays
/// project-local workflows/<id>.json files with the same stable ID. Definitions
/// only select fixed worker operations; they cannot carry scripts or commands.
class WorkflowCatalog {
 public:
  static QList<AnalysisWorkflowDefinition> loadAll(
      const QString& project_root, QString& error);
  static bool find(
      const QString& project_root, const QString& workflow_id,
      AnalysisWorkflowDefinition& definition, QString& error);
  static QJsonArray indexJson(
      const QList<AnalysisWorkflowDefinition>& definitions);
};

}  // namespace aircraft_knowledge
