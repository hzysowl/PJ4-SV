// SPDX-License-Identifier: MPL-2.0

#include "analysis_record.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUuid>

#include "project_store.h"

namespace aircraft_knowledge {
namespace {

QString markdownCell(QString text) {
  return text.replace(u'|', QStringLiteral("\\|")).replace(u'\n', QStringLiteral("<br>"));
}

QString numberText(const QJsonValue& value, int precision = 3) {
  if (!value.isDouble()) {
    return QStringLiteral("不可用");
  }
  return QString::number(value.toDouble(), 'f', precision);
}

QString integerOrUnknown(const QJsonValue& value) {
  if (value.isDouble()) {
    return QString::number(value.toInteger());
  }
  return QStringLiteral("未知");
}

QString mappingStatusText(const QJsonObject& item) {
  const QString status = item.value(QStringLiteral("status")).toString();
  if (status == QStringLiteral("observed")) {
    return QStringLiteral("已观测");
  }
  if (status == QStringLiteral("absent")) {
    return QStringLiteral("未观测");
  }
  if (status == QStringLiteral("unknown")) {
    return QStringLiteral("未知/未判定");
  }
  return status.isEmpty() ? QStringLiteral("未判定") : status;
}

QString stringValue(const QJsonObject& object, const QString& key, const QString& fallback = {}) {
  const QString value = object.value(key).toString();
  return value.isEmpty() ? fallback : value;
}

void appendStringList(QString& markdown, const QJsonArray& values, const QString& empty_text) {
  if (values.isEmpty()) {
    markdown += QStringLiteral("- %1\n").arg(empty_text);
    return;
  }
  for (const QJsonValue& value : values) {
    const QString text = value.toString().trimmed();
    if (!text.isEmpty()) {
      markdown += QStringLiteral("- %1\n").arg(text);
    }
  }
}

QString qualitySection(const QJsonObject& result) {
  QString markdown;
  const QJsonObject quality = result.value(QStringLiteral("quality")).toObject();
  markdown += QStringLiteral("## 数据质量概要\n\n");
  markdown += QStringLiteral("- 质量分数：%1 / 100\n")
                  .arg(quality.value(QStringLiteral("score")).toInt());
  markdown += QStringLiteral("- 质量评级：%1\n")
                  .arg(stringValue(quality, QStringLiteral("rating"), QStringLiteral("不可用")));
  markdown += QStringLiteral("- 引擎说明：%1\n")
                  .arg(stringValue(quality, QStringLiteral("advice"), QStringLiteral("无")));
  markdown += QStringLiteral("- 日志时长：%1 s\n")
                  .arg(numberText(result.value(QStringLiteral("duration_s")), 1));
  markdown += QStringLiteral("- 主采样率：%1 Hz\n")
                  .arg(numberText(result.value(QStringLiteral("sample_rate_hz")), 1));
  markdown += QStringLiteral("- 日志大小：%1 MiB\n\n")
                  .arg(numberText(result.value(QStringLiteral("file_size_mb")), 2));

  markdown += QStringLiteral("## 映射数据可用性\n\n");
  markdown += QStringLiteral("| 数据项 | 实际映射样本数 | 状态 | 必需 | 说明 |\n");
  markdown += QStringLiteral("|---|---:|---|---|---|\n");
  for (const QJsonValue& value : result.value(QStringLiteral("data_completeness")).toArray()) {
    const QJsonObject item = value.toObject();
    markdown += QStringLiteral("| %1 | %2 | %3 | %4 | %5 |\n")
                    .arg(
                        markdownCell(stringValue(item, QStringLiteral("name"), QStringLiteral("未知"))),
                        integerOrUnknown(item.value(QStringLiteral("samples"))),
                        mappingStatusText(item),
                        item.value(QStringLiteral("required")).toBool() ? QStringLiteral("是")
                                                                       : QStringLiteral("否"),
                        markdownCell(stringValue(
                            item, QStringLiteral("note"),
                            stringValue(
                                item, QStringLiteral("evidence_state"),
                                QStringLiteral("未检查/未映射状态未知")))));
  }
  markdown += QStringLiteral("\n");

  const QJsonArray consistency = result.value(QStringLiteral("rate_consistency")).toArray();
  markdown += QStringLiteral("## 采样一致性\n\n");
  if (consistency.isEmpty()) {
    markdown += QStringLiteral("- 不可用：引擎未提供采样一致性数据。\n\n");
  } else {
    markdown += QStringLiteral("| 数据源 | 采样率 | 抖动 | 丢帧率 |\n");
    markdown += QStringLiteral("|---|---:|---:|---:|\n");
    for (const QJsonValue& value : consistency) {
      const QJsonObject item = value.toObject();
      markdown += QStringLiteral("| %1 | %2 Hz | %3 % | %4 % |\n")
                      .arg(
                          markdownCell(stringValue(item, QStringLiteral("source"), QStringLiteral("未知"))),
                          numberText(item.value(QStringLiteral("sample_rate_hz")), 1),
                          numberText(item.value(QStringLiteral("jitter_percent")), 1),
                          numberText(item.value(QStringLiteral("drop_rate_percent")), 1));
    }
  }
  markdown += QStringLiteral(
      "\n> RATE/PID 的采样率、抖动和丢帧率只描述已映射 RATE/PID 消息间隔，"
      "不代表整份日志完整，也不代表事故期间未中断。\n\n");

  markdown += QStringLiteral("## 质量警告\n\n");
  QJsonArray warnings = result.value(QStringLiteral("validation_issues")).toArray();
  const QJsonArray telemetry = result.value(QStringLiteral("telemetry_notes")).toArray();
  for (const QJsonValue& value : telemetry) {
    warnings.append(value);
  }
  appendStringList(markdown, warnings, QStringLiteral("引擎未报告质量警告。"));
  markdown += QStringLiteral("\n");
  return markdown;
}

QString fftSection(const QJsonObject& result) {
  QString markdown;
  markdown += QStringLiteral("## FFT 概要\n\n");
  markdown += QStringLiteral("- 振动评级：%1\n")
                  .arg(stringValue(result, QStringLiteral("vibration_level"), QStringLiteral("不可用")));
  markdown += QStringLiteral("- 振动值：%1 m/s²\n")
                  .arg(numberText(result.value(QStringLiteral("vibration_value_mss")), 3));
  const QJsonValue noise = result.value(QStringLiteral("noise_floor"));
  markdown += QStringLiteral("- 噪声基底：%1\n")
                  .arg(noise.isDouble() ? numberText(noise, 1) + QStringLiteral(" dB")
                                        : QStringLiteral("不可用（当前服务未返回该字段）"));
  markdown += QStringLiteral("- 日志时长：%1 s\n\n")
                  .arg(numberText(result.value(QStringLiteral("duration_s")), 1));

  const QJsonArray peaks = result.value(QStringLiteral("peaks")).toArray();
  markdown += QStringLiteral("## FFT 峰值\n\n");
  if (peaks.isEmpty()) {
    markdown += QStringLiteral(
        "- 未检测到高于 SmartTune 阈值的显著峰值。该结果不代表日志损坏；仍需结合数据完整性和采样率判断。\n\n");
  } else {
    markdown += QStringLiteral("| 频率 | 幅值（dBFS） | 来源推测 |\n");
    markdown += QStringLiteral("|---:|---:|---|\n");
    for (const QJsonValue& value : peaks) {
      const QJsonObject peak = value.toObject();
      markdown += QStringLiteral("| %1 Hz | %2 dBFS | %3 |\n")
                      .arg(
                          numberText(peak.value(QStringLiteral("frequency_hz")), 1),
                          numberText(peak.value(QStringLiteral("amplitude")), 1),
                          markdownCell(stringValue(
                              peak, QStringLiteral("source_guess"), QStringLiteral("unknown"))));
    }
    markdown += QStringLiteral("\n");
  }

  markdown += QStringLiteral("## FFT 警告与人工检查提示\n\n");
  appendStringList(
      markdown, result.value(QStringLiteral("warnings")).toArray(),
      QStringLiteral("引擎未报告 FFT 警告。"));
  appendStringList(
      markdown, result.value(QStringLiteral("mechanical_checks_required")).toArray(),
      QStringLiteral("引擎未要求额外机械检查。"));
  markdown += QStringLiteral("\n");
  return markdown;
}

}  // namespace

QString analysisReportMarkdown(const AnalysisOutcome& outcome) {
  const QJsonObject response = outcome.response;
  const QJsonObject result = response.value(QStringLiteral("result")).toObject();
  const QJsonObject engine = response.value(QStringLiteral("engine")).toObject();
  const QJsonObject log = response.value(QStringLiteral("log")).toObject();
  const QJsonObject scope = response.value(QStringLiteral("analysis_scope")).toObject();

  QString markdown;
  markdown += QStringLiteral("# %1\n\n").arg(analysisActionDisplayName(outcome.context.action));
  markdown += QStringLiteral("> **自动分析记录，待人工复核。**\n")
              + QStringLiteral("> 本报告只记录 SmartTune 的客观分析指标，不是已验证经验，也不包含飞控写入或自动调参。\n\n");
  markdown += QStringLiteral("## 追溯信息\n\n");
  markdown += QStringLiteral("| 项目 | 值 |\n|---|---|\n");
  markdown += QStringLiteral("| Run ID | `%1` |\n").arg(markdownCell(outcome.context.run_id));
  markdown += QStringLiteral("| 飞机 | %1 (`%2`) |\n")
                  .arg(markdownCell(outcome.context.aircraft_name), markdownCell(outcome.context.aircraft_id));
  markdown += QStringLiteral("| 日志 | %1 (`%2`) |\n")
                  .arg(markdownCell(outcome.context.log_title), markdownCell(outcome.context.log_id));
  markdown += QStringLiteral("| 日志路径 | `%1` |\n").arg(markdownCell(outcome.context.log_path));
  markdown += QStringLiteral("| 日志 SHA-256 | `%1` |\n")
                  .arg(markdownCell(stringValue(log, QStringLiteral("sha256"))));
  markdown += QStringLiteral("| 平台 | %1 (`%2`) |\n")
                  .arg(
                      markdownCell(stringValue(response, QStringLiteral("display_name"), QStringLiteral("未知"))),
                      markdownCell(stringValue(response, QStringLiteral("platform"), QStringLiteral("未知"))));
  markdown += QStringLiteral("| SmartTune | %1 (`%2`) |\n")
                  .arg(
                      markdownCell(stringValue(engine, QStringLiteral("version"), QStringLiteral("未知"))),
                      markdownCell(stringValue(engine, QStringLiteral("commit"), QStringLiteral("未知"))));
  markdown += QStringLiteral("| 规则指纹 | `%1` |\n")
                  .arg(markdownCell(stringValue(engine, QStringLiteral("rules_sha256"))));
  markdown += QStringLiteral("| 分析语义版本 | `%1` |\n")
                  .arg(response.value(QStringLiteral("analysis_semantics_version")).toInt(0));
  markdown += QStringLiteral("| 分析范围 | 整份日志；%1 s；未应用人工时间区间 |\n\n")
                  .arg(numberText(scope.value(QStringLiteral("duration_s")), 1));

  markdown += outcome.context.action == AnalysisAction::kQuality ? qualitySection(result)
                                                                 : fftSection(result);
  markdown += QStringLiteral("## 来源与限制\n\n");
  markdown += QStringLiteral("- 引擎入口：`%1`\n")
                  .arg(stringValue(engine, QStringLiteral("entrypoint"), QStringLiteral("unknown")));
  markdown += QStringLiteral("- SmartTune 规则和参数表来源：内置 `smarttune/knowledge`，规则指纹见上表。\n");
  markdown += QStringLiteral("- 频域单位：频率为 Hz；峰值为 SmartTune `analyze_fft` 返回的 `amplitude` 字段，单位为 dBFS。\n");
  markdown += QStringLiteral("- 本报告不展示参数建议，不能替代人工日志复核、维修检查或飞行验证。\n");
  return markdown;
}

QString analysisLinkMarkdown(const AnalysisOutcome& outcome) {
  return QStringLiteral(
             "\n## 自动分析记录，待人工复核\n\n"
             "- 类型：%1\n"
             "- 运行 ID：`%2`\n"
             "- 日志：%3 (`%4`)\n"
             "- 报告：[analysis/%2/report.md](../analysis/%2/report.md)\n"
             "- 说明：该链接来自本地 SmartTune 自动分析，不包含已验证调参结论。\n")
      .arg(
          analysisActionDisplayName(outcome.context.action), outcome.context.run_id,
          outcome.context.log_title, outcome.context.log_id);
}

bool saveAnalysisArtifacts(
    const QString& project_root, const AnalysisOutcome& outcome, QString& output_directory,
    QString& error) {
  if (outcome.status != AnalysisOutcomeStatus::kSuccess || outcome.context.run_id.isEmpty()) {
    error = QStringLiteral("没有可保存的成功分析结果");
    return false;
  }
  const QString run_id = outcome.context.run_id;
  static const QRegularExpression safe_run_id(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$"));
  if (!safe_run_id.match(run_id).hasMatch() || run_id.contains(QStringLiteral(".."))) {
    error = QStringLiteral("运行 ID 非法");
    return false;
  }

  output_directory = QDir(project_root).filePath(QStringLiteral("analysis/%1").arg(run_id));
  const QByteArray expected_report = analysisReportMarkdown(outcome).toUtf8();
  const QString request_path = QDir(output_directory).filePath(QStringLiteral("request.json"));
  const QString result_path = QDir(output_directory).filePath(QStringLiteral("result.json"));
  const QString report_path = QDir(output_directory).filePath(QStringLiteral("report.md"));
  if (QFileInfo::exists(output_directory)) {
    QFile existing_request(request_path);
    QFile existing_result(result_path);
    if (!existing_request.open(QIODevice::ReadOnly) || !existing_result.open(QIODevice::ReadOnly) ||
        existing_request.readAll() != outcome.request_json ||
        existing_result.readAll() != outcome.response_json) {
      error = QStringLiteral("分析记录目录已存在且内容不同，拒绝覆盖：%1").arg(output_directory);
      return false;
    }
    QFile existing_report(report_path);
    if (existing_report.exists()) {
      if (!existing_report.open(QIODevice::ReadOnly) ||
          existing_report.readAll() != expected_report) {
        error = QStringLiteral("分析记录目录中的报告内容不同，拒绝覆盖：%1")
                    .arg(output_directory);
        return false;
      }
      return true;
    }
    return ProjectStore::atomicWriteUtf8(report_path, expected_report, error);
  }

  const QString analysis_root = QDir(project_root).filePath(QStringLiteral("analysis"));
  if (!QDir().mkpath(analysis_root)) {
    error = QStringLiteral("无法创建分析记录目录：%1").arg(output_directory);
    return false;
  }
  const QString temporary_directory =
      QDir(analysis_root)
          .filePath(QStringLiteral(".%1.tmp-%2")
                        .arg(run_id, QUuid::createUuid().toString(QUuid::WithoutBraces).left(8)));
  if (!QDir().mkpath(temporary_directory)) {
    error = QStringLiteral("无法创建分析记录临时目录：%1").arg(temporary_directory);
    return false;
  }
  if (!ProjectStore::atomicWriteUtf8(
          QDir(temporary_directory).filePath(QStringLiteral("request.json")),
          outcome.request_json, error) ||
      !ProjectStore::atomicWriteUtf8(
          QDir(temporary_directory).filePath(QStringLiteral("result.json")),
          outcome.response_json, error) ||
      !ProjectStore::atomicWriteUtf8(
          QDir(temporary_directory).filePath(QStringLiteral("report.md")),
          expected_report, error)) {
    QDir(temporary_directory).removeRecursively();
    return false;
  }
  if (!QDir().rename(temporary_directory, output_directory)) {
    QDir(temporary_directory).removeRecursively();
    error = QStringLiteral("无法提交分析记录目录：%1").arg(output_directory);
    return false;
  }
  return true;
}

}  // namespace aircraft_knowledge
