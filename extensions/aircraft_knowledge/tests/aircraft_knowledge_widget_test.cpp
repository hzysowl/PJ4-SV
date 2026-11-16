// SPDX-License-Identifier: MPL-2.0

#include <gtest/gtest.h>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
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

}  // namespace
}  // namespace aircraft_knowledge
