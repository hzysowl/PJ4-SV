// SPDX-License-Identifier: MPL-2.0

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include "project_store.h"

namespace aircraft_knowledge {
namespace {

void writeFile(const QString& path, const QByteArray& bytes, QIODevice::OpenMode mode = QIODevice::WriteOnly) {
  QDir().mkpath(QFileInfo(path).absolutePath());
  QFile file(path);
  ASSERT_TRUE(file.open(mode));
  ASSERT_EQ(file.write(bytes), bytes.size());
}

QString readFile(const QString& path) {
  QFile file(path);
  EXPECT_TRUE(file.open(QIODevice::ReadOnly));
  return QString::fromUtf8(file.readAll());
}

TEST(AircraftKnowledgeProjectStore, SavesAndReopensTwoAircraftWithoutCrossContamination) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString root = QDir(temporary.path()).filePath(QStringLiteral("中文 路径/飞机 项目"));

  Project project;
  QString error;
  ASSERT_TRUE(ProjectStore::createProject(root, QStringLiteral("产品验证项目"), project, error))
      << error.toStdString();

  AircraftRecord first;
  AircraftRecord second;
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("演示飞机 A"), first, error))
      << error.toStdString();
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("演示飞机 B"), second, error))
      << error.toStdString();
  ASSERT_NE(first.id, second.id);

  const QString first_text = QStringLiteral("# A\n\n## 一、飞机档案\nA 内容\n");
  const QString second_text = QStringLiteral("# B\n\n## 一、飞机档案\nB 内容\n");
  ASSERT_TRUE(ProjectStore::saveAircraftDocument(project, first, first_text, error))
      << error.toStdString();
  ASSERT_TRUE(ProjectStore::saveAircraftDocument(project, second, second_text, error))
      << error.toStdString();

  ProjectLoadResult reopened = ProjectStore::loadProject(root);
  ASSERT_TRUE(reopened.project.has_value()) << reopened.error.toStdString();
  ASSERT_EQ(reopened.project->aircraft.size(), 2);
  EXPECT_EQ(reopened.project->aircraft[0].name.toStdString(), "演示飞机 A");
  EXPECT_EQ(reopened.project->aircraft[1].name.toStdString(), "演示飞机 B");

  QString loaded_first;
  QString loaded_second;
  ASSERT_TRUE(
      ProjectStore::loadAircraftDocument(*reopened.project, reopened.project->aircraft[0], loaded_first, error));
  ASSERT_TRUE(
      ProjectStore::loadAircraftDocument(*reopened.project, reopened.project->aircraft[1], loaded_second, error));
  EXPECT_EQ(loaded_first.toStdString(), first_text.toStdString());
  EXPECT_EQ(loaded_second.toStdString(), second_text.toStdString());
  EXPECT_NE(loaded_first.toStdString(), loaded_second.toStdString());
}

TEST(AircraftKnowledgeProjectStore, RejectsDuplicateAircraftNamesCaseInsensitively) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  Project project;
  QString error;
  ASSERT_TRUE(ProjectStore::createProject(temporary.path(), QStringLiteral("项目"), project, error))
      << error.toStdString();

  AircraftRecord first;
  AircraftRecord duplicate;
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, temporary.path(), QStringLiteral("Trainer 01"), first, error))
      << error.toStdString();
  EXPECT_FALSE(ProjectStore::createAircraft(
      project, temporary.path(), QStringLiteral(" trainer 01 "), duplicate, error));
  EXPECT_NE(error.indexOf(QStringLiteral("同名")), -1);
  EXPECT_EQ(project.aircraft.size(), 1);
}

TEST(AircraftKnowledgeProjectStore, KeepsInternalReferencesRelativeAfterProjectMove) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString source = QDir(temporary.path()).filePath(QStringLiteral("source project"));
  const QString moved = QDir(temporary.path()).filePath(QStringLiteral("moved project"));
  Project project;
  QString error;
  ASSERT_TRUE(ProjectStore::createProject(source, QStringLiteral("迁移测试"), project, error))
      << error.toStdString();

  AircraftRecord aircraft;
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, source, QStringLiteral("飞机 01"), aircraft, error))
      << error.toStdString();
  const QString internal_log = QDir(source).filePath(QStringLiteral("logs/flight 01.csv"));
  writeFile(internal_log, "time,value\n0,1\n");
  LogReference log = ProjectStore::makeLogReference(source, internal_log, QStringLiteral("内部日志"));
  EXPECT_FALSE(log.external);
  EXPECT_TRUE(log.path.startsWith(QStringLiteral("logs/")));
  aircraft.logs.push_back(log);
  project.aircraft[0] = aircraft;
  ASSERT_TRUE(ProjectStore::saveProject(project, source, error)) << error.toStdString();

  ASSERT_TRUE(QDir().rename(source, moved));
  ProjectLoadResult reopened = ProjectStore::loadProject(moved);
  ASSERT_TRUE(reopened.project.has_value()) << reopened.error.toStdString();
  const LogReference& moved_log = reopened.project->aircraft[0].logs[0];
  EXPECT_TRUE(ProjectStore::logExists(moved, moved_log));
  EXPECT_EQ(
      QFileInfo(ProjectStore::resolveLogPath(moved, moved_log)).canonicalFilePath(),
      QFileInfo(QDir(moved).filePath(QStringLiteral("logs/flight 01.csv"))).canonicalFilePath());
}

TEST(AircraftKnowledgeProjectStore, MarksExternalReferencesAndReportsMissingFiles) {
  QTemporaryDir project_dir;
  QTemporaryDir external_dir;
  ASSERT_TRUE(project_dir.isValid());
  ASSERT_TRUE(external_dir.isValid());
  Project project;
  QString error;
  ASSERT_TRUE(
      ProjectStore::createProject(project_dir.path(), QStringLiteral("外部引用"), project, error))
      << error.toStdString();

  const QString external_log = QDir(external_dir.path()).filePath(QStringLiteral("outside.BIN"));
  writeFile(external_log, "synthetic");
  const LogReference log =
      ProjectStore::makeLogReference(project_dir.path(), external_log, QStringLiteral("外部日志"));
  EXPECT_TRUE(log.external);
  EXPECT_EQ(QDir::fromNativeSeparators(log.path), QDir::fromNativeSeparators(external_log));
  EXPECT_TRUE(ProjectStore::logExists(project_dir.path(), log));

  ASSERT_TRUE(QFile::remove(external_log));
  EXPECT_FALSE(ProjectStore::logExists(project_dir.path(), log));
}

TEST(AircraftKnowledgeProjectStore, PreservesRecoveryDraftUntilExplicitSaveOrDiscard) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  Project project;
  QString error;
  ASSERT_TRUE(ProjectStore::createProject(temporary.path(), QStringLiteral("恢复测试"), project, error))
      << error.toStdString();
  AircraftRecord aircraft;
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, temporary.path(), QStringLiteral("飞机"), aircraft, error))
      << error.toStdString();

  const QString draft = QStringLiteral("# 未保存内容\n\n中文恢复草稿");
  ASSERT_TRUE(ProjectStore::saveRecoveryDraft(temporary.path(), aircraft, draft, error))
      << error.toStdString();
  ASSERT_TRUE(ProjectStore::loadRecoveryDraft(temporary.path(), aircraft).has_value());
  EXPECT_EQ(
      ProjectStore::loadRecoveryDraft(temporary.path(), aircraft)->toStdString(), draft.toStdString());
  ASSERT_TRUE(ProjectStore::clearRecoveryDraft(temporary.path(), aircraft));
  EXPECT_FALSE(ProjectStore::loadRecoveryDraft(temporary.path(), aircraft).has_value());
}

TEST(AircraftKnowledgeProjectStore, AtomicWriteKeepsPreviousVersionAsBackup) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString path = QDir(temporary.path()).filePath(QStringLiteral("记录 文件.md"));
  QString error;
  ASSERT_TRUE(ProjectStore::atomicWriteUtf8(path, QByteArray("第一版"), error)) << error.toStdString();
  ASSERT_TRUE(ProjectStore::atomicWriteUtf8(path, QByteArray("第二版"), error)) << error.toStdString();
  EXPECT_EQ(readFile(path).toStdString(), "第二版");
  EXPECT_EQ(readFile(path + QStringLiteral(".bak")).toStdString(), "第一版");
}

TEST(AircraftKnowledgeProjectStore, SaveFailureDoesNotSilentlySucceed) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString blocking_file = QDir(temporary.path()).filePath(QStringLiteral("not-a-directory"));
  writeFile(blocking_file, "block");
  QString error;
  EXPECT_FALSE(ProjectStore::atomicWriteUtf8(
      QDir(blocking_file).filePath(QStringLiteral("document.md")), QByteArray("content"), error));
  EXPECT_FALSE(error.isEmpty());
}

TEST(AircraftKnowledgeProjectStore, GeneratesRequiredThreePartDocumentAndIssueCard) {
  const QString document = ProjectStore::makeAircraftDocument(
      QStringLiteral("演示机"), QStringLiteral("aircraft_stable"), QDateTime::fromString(
                                                                    QStringLiteral("2026-11-16T08:00:00"),
                                                                    Qt::ISODate));
  EXPECT_TRUE(document.contains(QStringLiteral("## 一、飞机档案")));
  EXPECT_TRUE(document.contains(QStringLiteral("## 二、问题与经验")));
  EXPECT_TRUE(document.contains(QStringLiteral("## 三、分析流程卡")));
  EXPECT_TRUE(document.contains(QStringLiteral("待补充")));

  const QString issue = ProjectStore::makeIssueMarkdown(
      QStringLiteral("测试问题"), QStringLiteral("一般"), QStringLiteral("待分析"),
      QStringLiteral("测试日志"), QStringLiteral("2026-11-16 10:00:00"),
      QStringLiteral("现象内容"), {}, {});
  EXPECT_TRUE(issue.contains(QStringLiteral("### 问题：测试问题")));
  EXPECT_TRUE(issue.contains(QStringLiteral("关联日志：测试日志")));
  EXPECT_TRUE(issue.contains(QStringLiteral("待补充")));
}

TEST(AircraftKnowledgeProjectStore, MigratesSchemaOneWithBackupAndStableIds) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString root = temporary.path();
  ASSERT_TRUE(QDir(root).mkpath(QStringLiteral("aircraft")));
  writeFile(
      QDir(root).filePath(QStringLiteral("aircraft/aircraft_old.md")),
      QByteArray("# old aircraft\n"));
  const QByteArray legacy = R"({
    "schema_version": 1,
    "project_id": "project_stable",
    "name": "旧项目",
    "created_at": "2026-01-01T00:00:00Z",
    "updated_at": "2026-01-01T00:00:00Z",
    "aircraft": [{
      "id": "aircraft_stable",
      "name": "旧飞机",
      "document": "aircraft/aircraft_old.md",
      "logs": []
    }]
  })";
  writeFile(QDir(root).filePath(QStringLiteral("project.json")), legacy);

  ProjectLoadResult loaded = ProjectStore::loadProject(root);
  ASSERT_TRUE(loaded.project.has_value()) << loaded.error.toStdString();
  EXPECT_EQ(loaded.project->schema_version, kProjectSchemaVersion);
  ASSERT_EQ(loaded.project->aircraft.size(), 1);
  EXPECT_EQ(loaded.project->project_id.toStdString(), "project_stable");
  EXPECT_EQ(loaded.project->aircraft[0].id.toStdString(), "aircraft_stable");
  EXPECT_TRUE(QFileInfo::exists(
      QDir(root).filePath(QStringLiteral("project.json.bak"))));
  const QString migrated =
      readFile(QDir(root).filePath(QStringLiteral("project.json")));
  EXPECT_TRUE(migrated.contains(QStringLiteral("\"schema_version\": 2")));
  EXPECT_TRUE(migrated.contains(QStringLiteral("\"configurations\"")));
}

TEST(AircraftKnowledgeProjectStore, KeepsConfigurationSortieAndReviewChainIndependent) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  Project project;
  QString error;
  ASSERT_TRUE(ProjectStore::createProject(
      temporary.path(), QStringLiteral("v0.6 记录"), project, error))
      << error.toStdString();
  AircraftRecord aircraft;
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, temporary.path(), QStringLiteral("飞机 A"), aircraft, error))
      << error.toStdString();
  const QString log_path =
      QDir(temporary.path()).filePath(QStringLiteral("logs/flight.bin"));
  writeFile(log_path, "bin");
  LogReference log = ProjectStore::makeLogReference(
      temporary.path(), log_path, QStringLiteral("架次日志"));
  aircraft.logs.push_back(log);
  project.aircraft[0] = aircraft;
  ASSERT_TRUE(ProjectStore::saveProject(project, temporary.path(), error))
      << error.toStdString();

  ConfigurationSnapshot config_a;
  config_a.name = QStringLiteral("配置 A");
  config_a.firmware = QStringLiteral("ArduCopter A");
  config_a.parameters = QJsonObject{{QStringLiteral("PSC_POSXY_P"), 1.0}};
  ASSERT_TRUE(ProjectStore::addConfiguration(
      project, temporary.path(), aircraft.id, config_a, error))
      << error.toStdString();
  ConfigurationSnapshot config_b;
  config_b.name = QStringLiteral("配置 B");
  config_b.firmware = QStringLiteral("ArduCopter B");
  ASSERT_TRUE(ProjectStore::addConfiguration(
      project, temporary.path(), aircraft.id, config_b, error))
      << error.toStdString();
  ASSERT_NE(config_a.id, config_b.id);

  SortieRecord sortie_a;
  sortie_a.title = QStringLiteral("架次 A");
  sortie_a.configuration_id = config_a.id;
  sortie_a.log_ids = {log.id};
  sortie_a.tags = {QStringLiteral("供电")};
  ASSERT_TRUE(ProjectStore::addSortie(
      project, temporary.path(), aircraft.id, sortie_a, error))
      << error.toStdString();
  SortieRecord sortie_b;
  sortie_b.title = QStringLiteral("架次 B");
  sortie_b.configuration_id = config_b.id;
  sortie_b.log_ids = {log.id};
  ASSERT_TRUE(ProjectStore::addSortie(
      project, temporary.path(), aircraft.id, sortie_b, error))
      << error.toStdString();

  EvidenceRecord evidence;
  evidence.type = QStringLiteral("workflow");
  evidence.title = QStringLiteral("供电变化证据");
  evidence.run_id = QStringLiteral("run_evidence_a");
  evidence.log_id = log.id;
  evidence.workflow_id = QStringLiteral("power_change");
  evidence.workflow_version = QStringLiteral("1.0.0");
  evidence.tags = {QStringLiteral("供电")};
  ASSERT_TRUE(ProjectStore::addEvidence(
      project, temporary.path(), aircraft.id, evidence, error))
      << error.toStdString();
  RetestRecord retest;
  retest.title = QStringLiteral("配置 B 复测");
  retest.sortie_id = sortie_b.id;
  retest.configuration_id = config_b.id;
  retest.evidence_ids = {evidence.id};
  retest.result = QStringLiteral("待人工判读");
  ASSERT_TRUE(ProjectStore::addRetest(
      project, temporary.path(), aircraft.id, retest, error))
      << error.toStdString();

  IssueRecord issue;
  issue.title = QStringLiteral("电压短时下降");
  issue.observation = QStringLiteral("BAT.Volt 在窗口内下降");
  issue.hypothesis = QStringLiteral("电池连接瞬态；原因待定");
  issue.supporting_evidence_ids = {evidence.id};
  issue.retest_ids = {retest.id};
  issue.tags = {QStringLiteral("供电"), QStringLiteral("待复核")};
  ASSERT_TRUE(ProjectStore::addIssueRecord(
      project, temporary.path(), aircraft.id, issue, error))
      << error.toStdString();
  IssueRecord unverified;
  unverified.title = QStringLiteral("无复测问题");
  unverified.observation = QStringLiteral("待验证");
  unverified.hypothesis = QStringLiteral("待定");
  ASSERT_TRUE(ProjectStore::addIssueRecord(
      project, temporary.path(), aircraft.id, unverified, error))
      << error.toStdString();

  AircraftRecord* current = nullptr;
  for (AircraftRecord& value : project.aircraft) {
    if (value.id == aircraft.id) current = &value;
  }
  ASSERT_NE(current, nullptr);
  current->configurations[0].name = QStringLiteral("配置 A 当前显示名变化");
  ASSERT_TRUE(ProjectStore::saveProject(project, temporary.path(), error))
      << error.toStdString();
  ProjectLoadResult reopened = ProjectStore::loadProject(temporary.path());
  ASSERT_TRUE(reopened.project.has_value()) << reopened.error.toStdString();
  const AircraftRecord& loaded = reopened.project->aircraft[0];
  ASSERT_EQ(loaded.sorties.size(), 2);
  EXPECT_EQ(loaded.sorties[0].configuration_id.toStdString(), config_a.id.toStdString());
  EXPECT_EQ(loaded.sorties[1].configuration_id.toStdString(), config_b.id.toStdString());
  EXPECT_NE(loaded.sorties[0].configuration_id, loaded.sorties[1].configuration_id);
  EXPECT_EQ(loaded.evidence.size(), 1);
  EXPECT_EQ(loaded.retests.size(), 1);

  Project current_project = *reopened.project;
  ASSERT_TRUE(ProjectStore::transitionIssue(
      current_project, temporary.path(), aircraft.id, unverified.id,
      QStringLiteral("已复核待验证"), QStringLiteral("人工复核"), error))
      << error.toStdString();
  error.clear();
  EXPECT_FALSE(ProjectStore::transitionIssue(
      current_project, temporary.path(), aircraft.id, unverified.id,
      QStringLiteral("验证通过"), QStringLiteral("没有实测记录"), error));
  EXPECT_TRUE(error.contains(QStringLiteral("复测")));
  ASSERT_TRUE(ProjectStore::transitionIssue(
      current_project, temporary.path(), aircraft.id, issue.id,
      QStringLiteral("已复核待验证"), QStringLiteral("工程师已查看证据"), error))
      << error.toStdString();
  ASSERT_TRUE(ProjectStore::transitionIssue(
      current_project, temporary.path(), aircraft.id, issue.id,
      QStringLiteral("验证通过"), QStringLiteral("关联复测"), error))
      << error.toStdString();
  ProjectLoadResult after = ProjectStore::loadProject(temporary.path());
  ASSERT_TRUE(after.project.has_value());
  EXPECT_EQ(after.project->aircraft[0].issues[0].status.toStdString(), "验证通过");
  EXPECT_GE(after.project->aircraft[0].issues[0].status_history.size(), 3);

  const QJsonObject search = ProjectStore::searchRecords(
      after.project->aircraft[0], QStringLiteral("供电"));
  EXPECT_GE(search.value(QStringLiteral("count")).toInt(), 3);

  ASSERT_TRUE(ProjectStore::undoIssueStatus(
      current_project, temporary.path(), aircraft.id, issue.id, error))
      << error.toStdString();
}

}  // namespace
}  // namespace aircraft_knowledge
