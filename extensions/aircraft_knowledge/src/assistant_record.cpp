// SPDX-License-Identifier: MPL-2.0

#include "assistant_record.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUuid>

#include <algorithm>

#include "analysis_record.h"
#include "project_store.h"

namespace aircraft_knowledge::ai {
namespace {

bool safeRecordId(const QString& id) {
  static const QRegularExpression expression(
      QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$"));
  return expression.match(id).hasMatch() && !id.contains(QStringLiteral(".."));
}

QByteArray jsonBytes(const QJsonObject& object) {
  return QJsonDocument(object).toJson(QJsonDocument::Indented);
}

QByteArray jsonArrayBytes(const QJsonArray& array) {
  return QJsonDocument(array).toJson(QJsonDocument::Indented);
}

QJsonObject requestJson(const AssistantDraftRecord& draft) {
  return {
      {QStringLiteral("schema_version"), 1},
      {QStringLiteral("record_type"), QStringLiteral("ai_assisted_analysis")},
      {QStringLiteral("record_id"), draft.record_id},
      {QStringLiteral("message_id"), draft.result.message_id},
      {QStringLiteral("session_id"), draft.context.session_id},
      {QStringLiteral("project_id"), draft.context.project_id},
      {QStringLiteral("aircraft_id"), draft.context.aircraft_id},
      {QStringLiteral("aircraft_name"), draft.context.aircraft_name},
      {QStringLiteral("created_at"), draft.created_at.toUTC().toString(Qt::ISODateWithMs)},
      {QStringLiteral("question_at"),
       draft.result.started_at.toUTC().toString(Qt::ISODateWithMs)},
      {QStringLiteral("answer_at"),
       draft.result.completed_at.toUTC().toString(Qt::ISODateWithMs)},
      {QStringLiteral("user_prompt"), draft.user_prompt},
      {QStringLiteral("api_base_url"), draft.settings.base_url.toString()},
      {QStringLiteral("model"), draft.settings.model},
      {QStringLiteral("review_status"), QStringLiteral("待人工复核")},
  };
}

QJsonObject responseJson(const AssistantDraftRecord& draft) {
  QStringList analysis_runs;
  for (const AnalysisOutcome& outcome : draft.result.new_analysis_outcomes) {
    if (!outcome.context.run_id.isEmpty()) {
      analysis_runs.append(outcome.context.run_id);
    }
  }
  QStringList evidence_runs;
  for (const EvidenceOutcome& outcome : draft.result.new_evidence_outcomes) {
    const QString run_id =
        outcome.response.value(QStringLiteral("run_id")).toString();
    if (!run_id.isEmpty()) {
      evidence_runs.append(run_id);
    }
  }
  return {
      {QStringLiteral("schema_version"), 1},
      {QStringLiteral("record_id"), draft.record_id},
      {QStringLiteral("message_id"), draft.result.message_id},
      {QStringLiteral("model"), draft.result.model},
      {QStringLiteral("finish_reason"), draft.result.finish_reason},
      {QStringLiteral("rounds"), draft.result.rounds},
      {QStringLiteral("truncated"), draft.result.truncated},
      {QStringLiteral("has_unknown_citations"),
       draft.result.has_unknown_citations},
      {QStringLiteral("has_unsupported_capability_claim"),
       draft.result.has_unsupported_capability_claim},
      {QStringLiteral("completed_at"),
       draft.result.completed_at.toUTC().toString(Qt::ISODateWithMs)},
      {QStringLiteral("started_at"),
       draft.result.started_at.toUTC().toString(Qt::ISODateWithMs)},
      {QStringLiteral("content"), draft.result.content},
      {QStringLiteral("analysis_run_ids"), QJsonArray::fromStringList(analysis_runs)},
      {QStringLiteral("evidence_run_ids"), QJsonArray::fromStringList(evidence_runs)},
      {QStringLiteral("review_status"), QStringLiteral("AI 辅助分析，待人工复核")},
  };
}

}  // namespace

QString assistantRecordLinkMarkdown(
    const AssistantDraftRecord& draft) {
  QString markdown = QStringLiteral(
                         "\n## AI 辅助分析，待人工复核\n\n"
                         "- 记录 ID：`%1`\n"
                         "- 回答消息 ID：`%2`\n"
                         "- 会话 ID：`%3`\n"
                         "- 模型：`%4`\n"
                         "- 时间：%5\n"
                         "- 报告：[assistant/%1/report.md](../assistant/%1/report.md)\n")
                         .arg(
                             draft.record_id, draft.result.message_id,
                             draft.context.session_id, draft.result.model,
                             draft.created_at.toLocalTime().toString(
                                 QStringLiteral("yyyy-MM-dd HH:mm:ss")));
  for (const AnalysisOutcome& outcome : draft.result.new_analysis_outcomes) {
    if (safeRecordId(outcome.context.run_id)) {
      markdown += QStringLiteral(
                      "- 本轮新分析：[%1](../analysis/%1/report.md)\n")
                      .arg(outcome.context.run_id);
    }
  }
  for (const EvidenceOutcome& outcome : draft.result.new_evidence_outcomes) {
    const QString run_id =
        outcome.response.value(QStringLiteral("run_id")).toString();
    if (safeRecordId(run_id)) {
      markdown += QStringLiteral(
                      "- 本轮日志证据：[%1](../evidence/%1/report.md)\n")
                      .arg(run_id);
    }
  }
  markdown += QStringLiteral(
      "- 说明：本条由模型和本地工具生成，不自动晋升为已验证经验。\n");
  return markdown;
}

bool saveAssistantRecord(
    const AssistantDraftRecord& draft, QString& output_directory,
    QString& error) {
  if (!draft.result.success || !safeRecordId(draft.record_id) ||
      draft.context.project_id.isEmpty() || draft.context.aircraft_id.isEmpty()) {
    error = QStringLiteral("没有可保存的、身份完整的助手草稿");
    return false;
  }
  if (draft.draft_markdown.trimmed().isEmpty()) {
    error = QStringLiteral("助手草稿为空");
    return false;
  }

  for (const AnalysisOutcome& outcome : draft.result.new_analysis_outcomes) {
    if (outcome.context.project_root != draft.context.project_root ||
        outcome.context.project_id != draft.context.project_id ||
        outcome.context.aircraft_id != draft.context.aircraft_id) {
      error = QStringLiteral("本轮分析结果与助手会话的飞机身份不一致，拒绝保存");
      return false;
    }
    QString analysis_directory;
    if (!saveAnalysisArtifacts(
            outcome.context.project_root, outcome, analysis_directory, error)) {
      return false;
    }
  }
  for (const EvidenceOutcome& outcome : draft.result.new_evidence_outcomes) {
    if (outcome.context.project_root != draft.context.project_root ||
        outcome.context.project_id != draft.context.project_id ||
        outcome.context.aircraft_id != draft.context.aircraft_id) {
      error = QStringLiteral("本轮日志证据与助手会话的飞机身份不一致，拒绝保存");
      return false;
    }
    QString evidence_directory;
    if (!LogEvidenceRunner::saveOutcome(
            outcome, evidence_directory, error)) {
      return false;
    }
  }

  QString report_markdown = draft.draft_markdown;
  QStringList figure_links;
  for (const ToolCallLog& call : draft.result.tool_calls) {
    const QString figure = call.result.value(QStringLiteral("figure_path")).toString();
    if (!figure.isEmpty() && figure.startsWith(QStringLiteral("assistant/")) &&
        QFileInfo(QDir(draft.context.project_root).filePath(figure)).isFile()) {
      const QString markdown_link = QStringLiteral("![PJ4 派生曲线](../%1)").arg(figure);
      if (!report_markdown.contains(markdown_link)) {
        figure_links.append(markdown_link);
      }
    }
  }
  if (!figure_links.isEmpty()) {
    if (!report_markdown.endsWith(u'\n')) {
      report_markdown += u'\n';
    }
    report_markdown += QStringLiteral("\n## 本轮 PJ4 原生派生曲线\n\n") +
                       figure_links.join(QStringLiteral("\n\n")) + u'\n';
  }

  output_directory = QDir(draft.context.project_root)
                         .filePath(QStringLiteral("assistant/%1").arg(draft.record_id));
  const QList<QPair<QString, QByteArray>> files{
      {QStringLiteral("request.json"), jsonBytes(requestJson(draft))},
      {QStringLiteral("response.json"), jsonBytes(responseJson(draft))},
      {QStringLiteral("sources.json"),
       jsonArrayBytes(sourcesToJson(draft.result.sources))},
      {QStringLiteral("tool_calls.json"),
       jsonArrayBytes(toolCallsToJson(draft.result.tool_calls))},
      {QStringLiteral("execution_events.json"),
       jsonArrayBytes(executionEventsToJson(draft.result.execution_events))},
      {QStringLiteral("report.md"), report_markdown.toUtf8()},
  };
  if (!QFileInfo::exists(output_directory)) {
    const QString root =
        QDir(draft.context.project_root).filePath(QStringLiteral("assistant"));
    if (!QDir().mkpath(root)) {
      error = QStringLiteral("无法创建助手记录目录：%1").arg(root);
      return false;
    }
    const QString temporary =
        QDir(root).filePath(
            QStringLiteral(".%1.tmp-%2")
                .arg(
                    draft.record_id,
                    QUuid::createUuid().toString(QUuid::WithoutBraces).left(8)));
    if (!QDir().mkpath(temporary)) {
      error = QStringLiteral("无法创建助手记录临时目录：%1").arg(temporary);
      return false;
    }
    for (const auto& [name, bytes] : files) {
      if (!ProjectStore::atomicWriteUtf8(
              QDir(temporary).filePath(name), bytes, error)) {
        QDir(temporary).removeRecursively();
        return false;
      }
    }
    if (!QDir().rename(temporary, output_directory)) {
      QDir(temporary).removeRecursively();
      error = QStringLiteral("无法提交助手记录目录：%1").arg(output_directory);
      return false;
    }
  } else {
    for (const auto& [name, bytes] : files) {
      QFile existing(QDir(output_directory).filePath(name));
      if (!existing.open(QIODevice::ReadOnly) || existing.readAll() != bytes) {
        error = QStringLiteral("助手记录已存在且内容不完整或不同，拒绝覆盖：%1")
                    .arg(output_directory);
        return false;
      }
    }
  }

  ProjectLoadResult loaded =
      ProjectStore::loadProject(draft.context.project_root);
  if (!loaded.project) {
    error = loaded.error;
    return false;
  }
  AircraftRecord* owner = nullptr;
  for (AircraftRecord& aircraft : loaded.project->aircraft) {
    if (aircraft.id == draft.context.aircraft_id) {
      owner = &aircraft;
      break;
    }
  }
  if (owner == nullptr) {
    error = QStringLiteral("助手会话所属飞机已不存在：%1")
                .arg(draft.context.aircraft_id);
    return false;
  }
  for (const EvidenceOutcome& outcome : draft.result.new_evidence_outcomes) {
    const QJsonObject response = outcome.response;
    const QJsonObject result = response.value(QStringLiteral("result")).toObject();
    const QString run_id =
        response.value(QStringLiteral("run_id")).toString();
    const auto existing = std::find_if(
        owner->evidence.begin(), owner->evidence.end(),
        [&](const EvidenceRecord& value) {
          return value.run_id == run_id;
        });
    if (existing != owner->evidence.end()) {
      continue;
    }
    EvidenceRecord evidence;
    evidence.type =
        evidenceActionId(outcome.context.action);
    evidence.title =
        evidence.type == QStringLiteral("workflow")
            ? QStringLiteral("分析流程证据")
            : QStringLiteral("日志字段证据");
    evidence.run_id = run_id;
    evidence.log_id = outcome.context.log_id;
    evidence.report_path =
        QStringLiteral("evidence/%1/report.md").arg(run_id);
    evidence.time_basis =
        response.value(QStringLiteral("time_basis")).toString();
    evidence.window_start =
        QString::number(result.value(QStringLiteral("actual_first_s")).toDouble());
    evidence.window_end =
        QString::number(result.value(QStringLiteral("actual_last_s")).toDouble());
    evidence.coverage =
        result.value(QStringLiteral("complete")).toBool()
            ? QStringLiteral("字段完整")
            : QStringLiteral("含缺项或部分覆盖");
    evidence.parser_version =
        response.value(QStringLiteral("parser_version")).toString();
    evidence.algorithm_version =
        response.value(QStringLiteral("algorithm_version")).toString();
    evidence.workflow_id =
        result.value(QStringLiteral("workflow"))
            .toObject()
            .value(QStringLiteral("id"))
            .toString();
    evidence.workflow_version =
        result.value(QStringLiteral("workflow_version")).toString();
    evidence.signal_ids = outcome.context.signal_ids;
    evidence.tags = {QStringLiteral("AI辅助"), QStringLiteral("待复核")};
    evidence.result = response;
    if (!ProjectStore::addEvidence(
            *loaded.project, loaded.project->root_path,
            owner->id, evidence, error)) {
      return false;
    }
  }
  QString document;
  if (!ProjectStore::loadAircraftDocument(*loaded.project, *owner, document, error)) {
    return false;
  }
  const QString link =
      QStringLiteral("../assistant/%1/report.md").arg(draft.record_id);
  if (document.contains(link)) {
    return true;
  }
  if (!document.endsWith(u'\n')) {
    document += u'\n';
  }
  document += assistantRecordLinkMarkdown(draft);
  return ProjectStore::saveAircraftDocument(
      *loaded.project, *owner, document, error);
}

}  // namespace aircraft_knowledge::ai
