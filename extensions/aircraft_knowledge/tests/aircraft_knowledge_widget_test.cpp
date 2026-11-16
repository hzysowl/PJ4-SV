// SPDX-License-Identifier: MPL-2.0

#include <gtest/gtest.h>

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTextBrowser>
#include <QThread>
#include <QTemporaryDir>

#include "aircraft_knowledge_widget.h"
#include "project_store.h"

namespace aircraft_knowledge {
namespace {

TEST(AircraftKnowledgeWidget, EmbedsTrialProjectResources) {
  EXPECT_TRUE(QFile::exists(QStringLiteral(
      ":/aircraft_knowledge/examples/demo-project/project.json")));
  EXPECT_TRUE(QFile::exists(QStringLiteral(
      ":/aircraft_knowledge/examples/demo-project/aircraft/demo-dart-01.md")));
  EXPECT_TRUE(QFile::exists(QStringLiteral(
      ":/aircraft_knowledge/examples/demo-project/aircraft/demo-trainer-02.md")));
  EXPECT_TRUE(QFile::exists(QStringLiteral(
      ":/aircraft_knowledge/examples/demo-project/logs/demo-flight.csv")));
}

TEST(AircraftKnowledgeWidget, SavesAndReopensThroughTheRealPanel) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString root = QDir(temporary.path()).filePath(QStringLiteral("中文 项目"));

  Project project;
  QString error;
  ASSERT_TRUE(ProjectStore::createProject(root, QStringLiteral("面板测试"), project, error))
      << error.toStdString();
  AircraftRecord first;
  AircraftRecord second;
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("飞机 甲"), first, error))
      << error.toStdString();
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("飞机 乙"), second, error))
      << error.toStdString();

  {
    AircraftKnowledgeWidget widget;
    QString restore_error;
    ASSERT_TRUE(widget.restoreState(
        QJsonObject{{QStringLiteral("project_path"), root}, {QStringLiteral("aircraft_id"), first.id}},
        restore_error))
        << restore_error.toStdString();

    auto* editor = widget.findChild<QPlainTextEdit*>(QStringLiteral("markdownEditor"));
    auto* save = widget.findChild<QPushButton*>(QStringLiteral("saveButton"));
    auto* aircraft_list = widget.findChild<QListWidget*>(QStringLiteral("aircraftList"));
    ASSERT_NE(editor, nullptr);
    ASSERT_NE(save, nullptr);
    ASSERT_NE(aircraft_list, nullptr);
    ASSERT_EQ(aircraft_list->count(), 2);

    const QString first_text = QStringLiteral(
        "# 飞机 甲\n\n## 一、飞机档案\n真实面板保存内容\n\n"
        "## 二、问题与经验\n待补充\n\n## 三、分析流程卡\n待补充\n");
    editor->setPlainText(first_text);
    EXPECT_TRUE(widget.hasUnsavedChanges());
    save->click();
    EXPECT_FALSE(widget.hasUnsavedChanges());

    aircraft_list->setCurrentRow(1);
    QCoreApplication::processEvents();
    EXPECT_NE(editor->toPlainText(), first_text);
    const QString second_text = QStringLiteral(
        "# 飞机 乙\n\n## 一、飞机档案\n第二架飞机独立内容\n\n"
        "## 二、问题与经验\n待补充\n\n## 三、分析流程卡\n待补充\n");
    editor->setPlainText(second_text);
    save->click();
    EXPECT_FALSE(widget.hasUnsavedChanges());
  }

  {
    AircraftKnowledgeWidget reopened;
    QString restore_error;
    ASSERT_TRUE(reopened.restoreState(
        QJsonObject{{QStringLiteral("project_path"), root}, {QStringLiteral("aircraft_id"), first.id}},
        restore_error))
        << restore_error.toStdString();
    auto* editor = reopened.findChild<QPlainTextEdit*>(QStringLiteral("markdownEditor"));
    ASSERT_NE(editor, nullptr);
    EXPECT_TRUE(editor->toPlainText().contains(QStringLiteral("真实面板保存内容")));
    EXPECT_FALSE(editor->toPlainText().contains(QStringLiteral("第二架飞机独立内容")));
  }
}

TEST(AircraftKnowledgeWidget, RealBinAnalysisStaysWithItsOriginalAircraftAndSaves) {
  const QString real_log = qEnvironmentVariable("PJ_TEST_REAL_BIN");
  if (real_log.isEmpty() || !QFileInfo::exists(real_log)) {
    GTEST_SKIP() << "Set PJ_TEST_REAL_BIN to a real ArduPilot BIN to run analysis integration";
  }

  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString root = QDir(temporary.path()).filePath(QStringLiteral("Analysis 中文 路径"));
  Project project;
  QString error;
  ASSERT_TRUE(ProjectStore::createProject(root, QStringLiteral("Real log test"), project, error))
      << error.toStdString();
  AircraftRecord first;
  AircraftRecord second;
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("Analysis owner"), first, error))
      << error.toStdString();
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("Other aircraft"), second, error))
      << error.toStdString();
  const QString copied_log_dir = QDir(root).filePath(QStringLiteral("logs"));
  ASSERT_TRUE(QDir().mkpath(copied_log_dir));
  const QString copied_log = QDir(copied_log_dir).filePath(QStringLiteral("真实 flight.bin"));
  ASSERT_TRUE(QFile::copy(real_log, copied_log));
  LogReference log = ProjectStore::makeLogReference(root, copied_log, QStringLiteral("Real BIN"));
  log.start_time = QStringLiteral("00:10.000");
  log.end_time = QStringLiteral("00:20.000");
  first.logs.push_back(log);
  project.aircraft[0] = first;
  ASSERT_TRUE(ProjectStore::saveProject(project, root, error)) << error.toStdString();

  AircraftKnowledgeWidget widget;
  QString restore_error;
  ASSERT_TRUE(widget.restoreState(
      QJsonObject{{QStringLiteral("project_path"), root}, {QStringLiteral("aircraft_id"), first.id}},
      restore_error))
      << restore_error.toStdString();
  auto* aircraft_list = widget.findChild<QListWidget*>(QStringLiteral("aircraftList"));
  auto* log_table = widget.findChild<QTableWidget*>(QStringLiteral("logTable"));
  auto* quality_button =
      widget.findChild<QPushButton*>(QStringLiteral("qualityAnalysisButton"));
  auto* save_analysis =
      widget.findChild<QPushButton*>(QStringLiteral("saveAnalysisButton"));
  auto* state_label = widget.findChild<QLabel*>(QStringLiteral("analysisStateLabel"));
  auto* preview = widget.findChild<QTextBrowser*>(QStringLiteral("analysisPreview"));
  ASSERT_NE(aircraft_list, nullptr);
  ASSERT_NE(log_table, nullptr);
  ASSERT_NE(quality_button, nullptr);
  ASSERT_NE(save_analysis, nullptr);
  ASSERT_NE(state_label, nullptr);
  ASSERT_NE(preview, nullptr);
  ASSERT_EQ(log_table->rowCount(), 1);
  log_table->setCurrentCell(0, 0);
  ASSERT_TRUE(quality_button->isEnabled());
  quality_button->click();

  // The task keeps its owner even after the user selects another aircraft.
  aircraft_list->setCurrentRow(1);
  QCoreApplication::processEvents();

  QElapsedTimer timer;
  timer.start();
  while (!save_analysis->isEnabled() && timer.elapsed() < 120000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    if (state_label->text().contains(QStringLiteral("失败")) ||
        state_label->text().contains(QStringLiteral("已取消"))) {
      break;
    }
    QThread::msleep(10);
  }
  ASSERT_TRUE(save_analysis->isEnabled())
      << "analysis did not complete: " << state_label->text().toStdString();
  EXPECT_TRUE(preview->toPlainText().contains(QStringLiteral("数据质量概要")));
  EXPECT_TRUE(preview->toPlainText().contains(QStringLiteral("未应用人工时间区间")));
  EXPECT_FALSE(preview->toPlainText().contains(QStringLiteral("00:10.000")));
  EXPECT_TRUE(preview->toPlainText().contains(QStringLiteral("Analysis owner")));

  save_analysis->click();
  QCoreApplication::processEvents();
  EXPECT_FALSE(save_analysis->isEnabled());

  QDir analysis_root(QDir(root).filePath(QStringLiteral("analysis")));
  const QStringList runs = analysis_root.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
  ASSERT_EQ(runs.size(), 1);
  EXPECT_TRUE(QFile::exists(analysis_root.filePath(runs.front() + QStringLiteral("/request.json"))));
  EXPECT_TRUE(QFile::exists(analysis_root.filePath(runs.front() + QStringLiteral("/result.json"))));
  EXPECT_TRUE(QFile::exists(analysis_root.filePath(runs.front() + QStringLiteral("/report.md"))));

  const QString first_doc = ProjectStore::documentPath(root, first);
  const QString second_doc = ProjectStore::documentPath(root, second);
  QFile first_file(first_doc);
  QFile second_file(second_doc);
  ASSERT_TRUE(first_file.open(QIODevice::ReadOnly));
  ASSERT_TRUE(second_file.open(QIODevice::ReadOnly));
  const QString first_text = QString::fromUtf8(first_file.readAll());
  const QString second_text = QString::fromUtf8(second_file.readAll());
  EXPECT_TRUE(first_text.contains(QStringLiteral("自动分析记录，待人工复核")));
  EXPECT_TRUE(first_text.contains(QStringLiteral("../analysis/")));
  EXPECT_FALSE(second_text.contains(QStringLiteral("自动分析记录，待人工复核")));
}

}  // namespace
}  // namespace aircraft_knowledge
