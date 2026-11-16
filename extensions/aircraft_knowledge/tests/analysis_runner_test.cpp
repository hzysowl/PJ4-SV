// SPDX-License-Identifier: MPL-2.0

#include <gtest/gtest.h>

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QTimer>
#include <QTemporaryDir>

#include <optional>

#include "analysis_runner.h"

namespace aircraft_knowledge {
namespace {

AnalysisOutcome runAnalysis(
    AnalysisRunner& runner, const AnalysisTaskContext& context, const AnalysisRuntime& runtime,
    int timeout_ms = 30000, int cancel_after_ms = 0) {
  std::optional<AnalysisOutcome> outcome;
  QEventLoop loop;
  const QMetaObject::Connection connection = QObject::connect(
      &runner, &AnalysisRunner::finished, &loop,
      [&](AnalysisOutcome result) {
        outcome = std::move(result);
        loop.quit();
      });
  if (cancel_after_ms > 0) {
    QTimer::singleShot(cancel_after_ms, &runner, &AnalysisRunner::cancel);
  }
  QTimer guard;
  guard.setSingleShot(true);
  guard.setInterval(30000);
  QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
  guard.start();
  runner.start(context, runtime, timeout_ms);
  if (!outcome) {
    loop.exec();
  }
  QObject::disconnect(connection);
  EXPECT_TRUE(outcome.has_value());
  return outcome.value_or(AnalysisOutcome{});
}

AnalysisTaskContext missingLogContext(const QString& action = QStringLiteral("quality")) {
  return AnalysisRunner::makeContext(
      QDir::tempPath(), QStringLiteral("project"), QStringLiteral("Project"),
      QStringLiteral("aircraft"), QStringLiteral("Aircraft"), QStringLiteral("log"),
      QStringLiteral("Missing log"), QDir::tempPath() + QStringLiteral("/definitely-missing-flight.bin"),
      action == QStringLiteral("fft") ? AnalysisAction::kFft : AnalysisAction::kQuality);
}

void writeScript(const QString& path, const QByteArray& content) {
  QFile file(path);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
  ASSERT_EQ(file.write(content), content.size());
}

TEST(AircraftKnowledgeAnalysisRunner, SelectsDependencyCompatibleDevelopmentPython) {
  const QByteArray saved_python = qgetenv("PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON");
  qunsetenv("PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON");
  const AnalysisRuntime runtime = AnalysisRunner::discoverRuntime();
  if (!saved_python.isEmpty()) {
    qputenv("PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON", saved_python);
  }
  ASSERT_TRUE(runtime.available()) << runtime.error.toStdString();
  EXPECT_TRUE(runtime.source_description.contains(QStringLiteral("已校验分析依赖")))
      << runtime.source_description.toStdString();
}

TEST(AircraftKnowledgeAnalysisRunner, MissingLogReturnsStructuredFailure) {
  AnalysisRunner runner;
  const AnalysisRuntime runtime = AnalysisRunner::discoverRuntime();
  ASSERT_TRUE(runtime.available()) << runtime.error.toStdString();
  const AnalysisOutcome outcome =
      runAnalysis(runner, missingLogContext(), runtime);
  EXPECT_EQ(outcome.status, AnalysisOutcomeStatus::kFailed);
  EXPECT_FALSE(outcome.response_json.isEmpty());
  EXPECT_EQ(outcome.response.value(QStringLiteral("status")).toString(), QStringLiteral("error"));
  EXPECT_TRUE(outcome.error.contains(QStringLiteral("不存在"))) << outcome.error.toStdString();
}

TEST(AircraftKnowledgeAnalysisRunner, NonJsonStdoutIsRejected) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString script = QDir(temporary.path()).filePath(QStringLiteral("bad_worker.py"));
  writeScript(script, "import sys\nsys.stdout.write('not-json\\n')\nsys.exit(1)\n");
  AnalysisRuntime runtime = AnalysisRunner::discoverRuntime();
  ASSERT_FALSE(runtime.python_program.isEmpty());
  runtime.worker_script = script;
  runtime.error.clear();
  AnalysisRunner runner;
  const AnalysisOutcome outcome = runAnalysis(runner, missingLogContext(), runtime);
  EXPECT_EQ(outcome.status, AnalysisOutcomeStatus::kFailed);
  EXPECT_TRUE(outcome.error.contains(QStringLiteral("JSON"))) << outcome.error.toStdString();
}

TEST(AircraftKnowledgeAnalysisRunner, TimeoutIsFailureAndCancelIsDistinct) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString script = QDir(temporary.path()).filePath(QStringLiteral("slow_worker.py"));
  writeScript(script, "import time\ntime.sleep(10)\n");
  AnalysisRuntime runtime = AnalysisRunner::discoverRuntime();
  ASSERT_FALSE(runtime.python_program.isEmpty());
  runtime.worker_script = script;
  runtime.error.clear();

  {
    AnalysisRunner runner;
    const AnalysisOutcome outcome =
        runAnalysis(runner, missingLogContext(), runtime, 200);
    EXPECT_EQ(outcome.status, AnalysisOutcomeStatus::kFailed);
    EXPECT_TRUE(outcome.error.contains(QStringLiteral("超时"))) << outcome.error.toStdString();
  }
  {
    AnalysisRunner runner;
    const AnalysisOutcome outcome =
        runAnalysis(runner, missingLogContext(), runtime, 30000, 100);
    EXPECT_EQ(outcome.status, AnalysisOutcomeStatus::kCancelled);
  }
}

TEST(AircraftKnowledgeAnalysisRunner, FailedToStartIsReported) {
  AnalysisRuntime runtime;
  runtime.python_program = QDir::tempPath() + QStringLiteral("/missing-python.exe");
  runtime.worker_script = QDir::tempPath() + QStringLiteral("/missing-worker.py");
  runtime.error.clear();
  AnalysisRunner runner;
  const AnalysisOutcome outcome = runAnalysis(runner, missingLogContext(), runtime);
  EXPECT_EQ(outcome.status, AnalysisOutcomeStatus::kFailed);
  EXPECT_FALSE(outcome.error.isEmpty());
}

}  // namespace
}  // namespace aircraft_knowledge
