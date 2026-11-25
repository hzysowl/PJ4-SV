// SPDX-License-Identifier: MPL-2.0

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "analysis_record.h"

namespace aircraft_knowledge {
namespace {

AnalysisOutcome fftOutcome() {
  AnalysisOutcome outcome;
  outcome.status = AnalysisOutcomeStatus::kSuccess;
  outcome.context.run_id = QStringLiteral("run-fft-001");
  outcome.context.project_id = QStringLiteral("project-1");
  outcome.context.project_name = QStringLiteral("Project");
  outcome.context.project_root = QDir::tempPath();
  outcome.context.aircraft_id = QStringLiteral("aircraft-1");
  outcome.context.aircraft_name = QStringLiteral("Aircraft");
  outcome.context.log_id = QStringLiteral("log-1");
  outcome.context.log_title = QStringLiteral("Flight");
  outcome.context.log_path = QStringLiteral("C:/logs/flight.bin");
  outcome.context.action = AnalysisAction::kFft;
  outcome.response_json = R"({"schema_version":1,"run_id":"run-fft-001","status":"ok"})";
  outcome.response = QJsonDocument::fromJson(outcome.response_json).object();
  outcome.response.insert(QStringLiteral("platform"), QStringLiteral("ardupilot"));
  outcome.response.insert(QStringLiteral("display_name"), QStringLiteral("ArduPilot"));
  outcome.response.insert(
      QStringLiteral("log"),
      QJsonObject{
          {QStringLiteral("sha256"), QString(64, u'a')},
      });
  outcome.response.insert(
      QStringLiteral("engine"),
      QJsonObject{
          {QStringLiteral("version"), QStringLiteral("3.5.0")},
          {QStringLiteral("commit"), QStringLiteral("a8eb189bd0e65280aea245580aa6e385af44a290")},
          {QStringLiteral("entrypoint"), QStringLiteral("smarttune.services.analysis.analyze_fft")},
          {QStringLiteral("rules_sha256"), QString(64, u'b')},
      });
  outcome.response.insert(
      QStringLiteral("analysis_scope"),
      QJsonObject{
          {QStringLiteral("kind"), QStringLiteral("whole_log")},
          {QStringLiteral("duration_s"), 10.24},
          {QStringLiteral("manual_log_interval_applied"), false},
      });
  outcome.response.insert(
      QStringLiteral("result"),
      QJsonObject{
          {QStringLiteral("vibration_level"), QStringLiteral("GOOD")},
          {QStringLiteral("vibration_value_mss"), 0.42},
          {QStringLiteral("duration_s"), 10.24},
          {QStringLiteral("peaks"),
           QJsonArray{
               QJsonObject{
                   {QStringLiteral("frequency_hz"), 78.125},
                   {QStringLiteral("amplitude"), -12.5},
                   {QStringLiteral("source_guess"), QStringLiteral("motor")},
               },
           }},
          {QStringLiteral("warnings"), QJsonArray{QStringLiteral("review vibration")}},
          {QStringLiteral("recommendations"),
           QJsonArray{QJsonObject{
               {QStringLiteral("param"), QStringLiteral("INS_HNTCH_FREQ")},
               {QStringLiteral("suggested"), 80.0},
           }}},
      });
  return outcome;
}

TEST(AircraftKnowledgeAnalysisRecord, FftReportShowsPeakUnitsAndOmitsAdvice) {
  const AnalysisOutcome outcome = fftOutcome();
  const QString report = analysisReportMarkdown(outcome);
  EXPECT_TRUE(report.contains(QStringLiteral("自动分析记录，待人工复核")));
  EXPECT_TRUE(report.contains(QStringLiteral("78.1 Hz")));
  EXPECT_TRUE(report.contains(QStringLiteral("-12.5 dBFS")));
  EXPECT_TRUE(report.contains(QStringLiteral("未应用人工时间区间")));
  EXPECT_TRUE(report.contains(QStringLiteral("review vibration")));
  EXPECT_FALSE(report.contains(QStringLiteral("INS_HNTCH_FREQ")));
}

TEST(AircraftKnowledgeAnalysisRecord, SavesRawJsonReportAndNeverOverwritesDifferentRun) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const AnalysisOutcome outcome = fftOutcome();
  QString output_directory;
  QString error;
  ASSERT_TRUE(
      saveAnalysisArtifacts(temporary.path(), outcome, output_directory, error))
      << error.toStdString();
  EXPECT_TRUE(QFile::exists(QDir(output_directory).filePath(QStringLiteral("request.json"))));
  EXPECT_TRUE(QFile::exists(QDir(output_directory).filePath(QStringLiteral("result.json"))));
  EXPECT_TRUE(QFile::exists(QDir(output_directory).filePath(QStringLiteral("report.md"))));

  // Identical retry is idempotent, allowing recovery when linking the aircraft
  // document failed after the artifacts were already written.
  ASSERT_TRUE(
      saveAnalysisArtifacts(temporary.path(), outcome, output_directory, error))
      << error.toStdString();

  AnalysisOutcome changed = outcome;
  changed.response_json = R"({"schema_version":1,"run_id":"run-fft-001","status":"changed"})";
  EXPECT_FALSE(
      saveAnalysisArtifacts(temporary.path(), changed, output_directory, error));
  EXPECT_TRUE(error.contains(QStringLiteral("拒绝覆盖")));
}

TEST(AircraftKnowledgeAnalysisRecord, SaveFailureKeepsOutcomeForRetry) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const AnalysisOutcome outcome = fftOutcome();
  const QByteArray original_response = outcome.response_json;

  QFile blocker(QDir(temporary.path()).filePath(QStringLiteral("analysis")));
  ASSERT_TRUE(blocker.open(QIODevice::WriteOnly));
  blocker.write("not-a-directory");
  blocker.close();

  QString output_directory;
  QString error;
  EXPECT_FALSE(
      saveAnalysisArtifacts(temporary.path(), outcome, output_directory, error));
  EXPECT_FALSE(error.isEmpty());
  EXPECT_FALSE(QFileInfo::exists(output_directory));
  EXPECT_EQ(outcome.status, AnalysisOutcomeStatus::kSuccess);
  EXPECT_EQ(outcome.response_json, original_response);
}

TEST(AircraftKnowledgeAnalysisRecord, QualityReportDoesNotInventMappedSamples) {
  AnalysisOutcome outcome;
  outcome.status = AnalysisOutcomeStatus::kSuccess;
  outcome.context.action = AnalysisAction::kQuality;
  outcome.response = QJsonObject{
      {QStringLiteral("analysis_semantics_version"), 2},
      {QStringLiteral("engine"),
       QJsonObject{
           {QStringLiteral("version"), QStringLiteral("3.5.0")},
           {QStringLiteral("commit"), QStringLiteral("a8eb189")},
           {QStringLiteral("rules_sha256"), QString(64, u'a')},
           {QStringLiteral("entrypoint"),
            QStringLiteral("smarttune.services.analysis.get_log_quality")},
       }},
      {QStringLiteral("analysis_scope"),
       QJsonObject{
           {QStringLiteral("duration_s"), 20.0},
           {QStringLiteral("manual_log_interval_applied"), false},
       }},
      {QStringLiteral("result"),
       QJsonObject{
           {QStringLiteral("duration_s"), 20.0},
           {QStringLiteral("quality"),
            QJsonObject{
                {QStringLiteral("score"), 70},
                {QStringLiteral("rating"), QStringLiteral("MARGINAL")},
            }},
           {QStringLiteral("data_completeness"),
            QJsonArray{
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("Magnetometer")},
                    {QStringLiteral("samples"), QJsonValue::Null},
                    {QStringLiteral("status"), QStringLiteral("unknown")},
                    {QStringLiteral("required"), false},
                    {QStringLiteral("note"),
                     QStringLiteral("source may be absent, unmapped, or unsupported")},
                },
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("Motor")},
                    {QStringLiteral("samples"), QJsonValue::Null},
                    {QStringLiteral("status"), QStringLiteral("unknown")},
                    {QStringLiteral("required"), false},
                    {QStringLiteral("note"),
                     QStringLiteral("absence is not proven")},
                },
            }},
           {QStringLiteral("rate_consistency"),
            QJsonArray{
                QJsonObject{
                    {QStringLiteral("source"), QStringLiteral("RATE/PID")},
                    {QStringLiteral("sample_rate_hz"), 400},
                    {QStringLiteral("jitter_percent"), 1.0},
                    {QStringLiteral("drop_rate_percent"), 0.2},
                },
            }},
       }},
  };
  const QString report = analysisReportMarkdown(outcome);
  EXPECT_TRUE(report.contains(
      QStringLiteral("| Magnetometer | 未知 | 未知/未判定 | 否 |")));
  EXPECT_TRUE(report.contains(
      QStringLiteral("| Motor | 未知 | 未知/未判定 | 否 |")));
  EXPECT_TRUE(report.contains(QStringLiteral("不代表整份日志完整")));
  EXPECT_TRUE(report.contains(QStringLiteral("分析语义版本")));
}

}  // namespace
}  // namespace aircraft_knowledge
