// SPDX-License-Identifier: MPL-2.0

#include <gtest/gtest.h>

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QPushButton>
#include <QQueue>
#include <QSettings>
#include <QSplitter>
#include <QSpinBox>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBrowser>
#include <QThread>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <QVariant>

#include "aircraft_knowledge_widget.h"
#include "assistant_settings.h"
#include "assistant_settings_dialog.h"
#include "project_store.h"

#include <functional>

namespace aircraft_knowledge {
namespace {

class GuiMockDeepSeekServer final : public QObject {
 public:
  GuiMockDeepSeekServer() {
    server_.listen(QHostAddress::LocalHost, 0);
    QObject::connect(&server_, &QTcpServer::newConnection, this, [this]() {
      while (server_.hasPendingConnections()) {
        QTcpSocket* socket = server_.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
          buffer_.append(socket->readAll());
          const qsizetype header_end = buffer_.indexOf("\r\n\r\n");
          if (header_end < 0) {
            return;
          }
          const QByteArray headers = buffer_.left(header_end);
          qsizetype content_length = 0;
          for (const QByteArray& line : headers.split('\n')) {
            const QByteArray trimmed = line.trimmed();
            if (trimmed.toLower().startsWith("content-length:")) {
              content_length =
                  trimmed.mid(trimmed.indexOf(':') + 1).trimmed().toLongLong();
            }
          }
          if (buffer_.size() < header_end + 4 + content_length) {
            return;
          }
          request_bodies_.append(buffer_.mid(header_end + 4, content_length));
          buffer_.clear();
          if (responses_.isEmpty()) {
            return;
          }
          const QByteArray payload =
              QJsonDocument(responses_.dequeue()).toJson(QJsonDocument::Compact);
          socket->write(
              "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
              "Connection: close\r\nContent-Length: " +
              QByteArray::number(payload.size()) + "\r\n\r\n" + payload);
          socket->disconnectFromHost();
          QObject::connect(
              socket, &QTcpSocket::disconnected, socket, &QTcpSocket::deleteLater);
        });
      }
    });
  }

  [[nodiscard]] QUrl baseUrl() const {
    return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(server_.serverPort()));
  }
  void enqueue(const QJsonObject& response) {
    responses_.enqueue(response);
  }
  [[nodiscard]] int requestCount() const {
    return request_bodies_.size();
  }

 private:
  QTcpServer server_;
  QQueue<QJsonObject> responses_;
  QByteArray buffer_;
  QList<QByteArray> request_bodies_;
};

class AssistantSettingsRestoreGuard {
 public:
  AssistantSettingsRestoreGuard() {
    QString error;
    previous_key_ = ai::AssistantSettingsStore::loadApiKey(error);
    QSettings store(QStringLiteral("PlotJuggler"), QStringLiteral("AircraftKnowledge"));
    const QStringList keys{
        QStringLiteral("assistant/base_url"),
        QStringLiteral("assistant/model"),
        QStringLiteral("assistant/timeout_ms"),
        QStringLiteral("assistant/max_tool_rounds"),
    };
    for (const QString& key : keys) {
      exists_[key] = store.contains(key);
      values_[key] = store.value(key);
    }
  }
  ~AssistantSettingsRestoreGuard() {
    QString error;
    if (previous_key_.isEmpty()) {
      (void)ai::AssistantSettingsStore::saveApiKey(
          QString(), false, error);
    } else {
      (void)ai::AssistantSettingsStore::saveApiKey(
          previous_key_, true, error);
    }
    QSettings store(QStringLiteral("PlotJuggler"), QStringLiteral("AircraftKnowledge"));
    for (auto iterator = values_.constBegin(); iterator != values_.constEnd(); ++iterator) {
      if (exists_.value(iterator.key())) {
        store.setValue(iterator.key(), iterator.value());
      } else {
        store.remove(iterator.key());
      }
    }
  }

 private:
  QString previous_key_;
  QHash<QString, bool> exists_;
  QHash<QString, QVariant> values_;
};

bool waitForUi(
    const std::function<bool()>& predicate, int timeout_ms = 10000) {
  QElapsedTimer timer;
  timer.start();
  while (!predicate() && timer.elapsed() < timeout_ms) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    QThread::msleep(10);
  }
  return predicate();
}

QJsonObject assistantToolResponse() {
  return QJsonObject{
      {QStringLiteral("id"), QStringLiteral("chatcmpl-gui-1")},
      {QStringLiteral("model"), QStringLiteral("deepseek-chat")},
      {QStringLiteral("choices"),
       QJsonArray{QJsonObject{
           {QStringLiteral("index"), 0},
           {QStringLiteral("finish_reason"), QStringLiteral("tool_calls")},
           {QStringLiteral("message"),
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("assistant")},
                {QStringLiteral("content"), QString()},
                {QStringLiteral("reasoning_content"),
                 QStringLiteral("先读取当前飞机资料")},
                {QStringLiteral("tool_calls"),
                 QJsonArray{QJsonObject{
                     {QStringLiteral("id"), QStringLiteral("call-context")},
                     {QStringLiteral("type"), QStringLiteral("function")},
                     {QStringLiteral("function"),
                      QJsonObject{
                          {QStringLiteral("name"),
                           QStringLiteral("read_aircraft_context")},
                          {QStringLiteral("arguments"), QStringLiteral("{}")},
                      }},
                 }}},
            }},
       }}},
  };
}

QJsonObject assistantFinalResponse() {
  return QJsonObject{
      {QStringLiteral("id"), QStringLiteral("chatcmpl-gui-2")},
      {QStringLiteral("model"), QStringLiteral("deepseek-chat")},
      {QStringLiteral("choices"),
       QJsonArray{QJsonObject{
           {QStringLiteral("index"), 0},
           {QStringLiteral("finish_reason"), QStringLiteral("stop")},
           {QStringLiteral("message"),
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("assistant")},
                {QStringLiteral("content"),
                 QStringLiteral(
                     "资料事实：当前飞机档案可读 [S1]。\n\n"
                     "| 项目 | 值 |\n|---|---|\n| 数据状态 | 待复核 |\n\n"
                     "```text\nraw-code-block\n```")},
                {QStringLiteral("reasoning_content"),
                 QStringLiteral("资料已返回，生成最终回答")},
            }},
       }}},
  };
}

QJsonObject assistantPlainFinalResponse(
    const QString& completion_id, const QString& content) {
  return QJsonObject{
      {QStringLiteral("id"), completion_id},
      {QStringLiteral("model"), QStringLiteral("deepseek-chat")},
      {QStringLiteral("choices"),
       QJsonArray{QJsonObject{
           {QStringLiteral("index"), 0},
           {QStringLiteral("finish_reason"), QStringLiteral("stop")},
           {QStringLiteral("message"),
            QJsonObject{
                {QStringLiteral("role"), QStringLiteral("assistant")},
                {QStringLiteral("content"), content},
                {QStringLiteral("reasoning_content"), QStringLiteral("第二轮回答")},
            }},
       }}},
  };
}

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

TEST(AircraftKnowledgeWidget, AssistantGuiKeepsOwnerWhileAircraftChangesAndSavesDraft) {
  AssistantSettingsRestoreGuard settings_guard;
  GuiMockDeepSeekServer server;
  QString credential_error;
  ASSERT_TRUE(ai::AssistantSettingsStore::saveApiKey(
      QStringLiteral("sk-widget-test-only"), true, credential_error))
      << credential_error.toStdString();
  ai::ApiSettings api_settings;
  api_settings.base_url = server.baseUrl();
  api_settings.model = QStringLiteral("deepseek-chat");
  api_settings.timeout_ms = 5000;
  ai::AssistantSettingsStore::saveApiSettings(api_settings);
  server.enqueue(assistantToolResponse());
  server.enqueue(assistantFinalResponse());
  server.enqueue(assistantPlainFinalResponse(
      QStringLiteral("chatcmpl-gui-3"),
      QStringLiteral("第二轮回答：只依据当前会话，不声称读取原始曲线。")));

  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString root =
      QDir(temporary.path()).filePath(QStringLiteral("AI GUI 项目"));
  Project project;
  QString error;
  ASSERT_TRUE(ProjectStore::createProject(
      root, QStringLiteral("AI GUI"), project, error))
      << error.toStdString();
  AircraftRecord first;
  AircraftRecord second;
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("会话飞机 A"), first, error))
      << error.toStdString();
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("其他飞机 B"), second, error))
      << error.toStdString();

  AircraftKnowledgeWidget widget;
  QString restore_error;
  ASSERT_TRUE(widget.restoreState(
      QJsonObject{
          {QStringLiteral("project_path"), root},
          {QStringLiteral("aircraft_id"), first.id},
      },
      restore_error))
      << restore_error.toStdString();
  auto* aircraft_list =
      widget.findChild<QListWidget*>(QStringLiteral("aircraftList"));
  auto* prompt =
      widget.findChild<QPlainTextEdit*>(QStringLiteral("assistantPromptEdit"));
  auto* new_session = widget.findChild<QPushButton*>(
      QStringLiteral("newAssistantSessionButton"));
  auto* send =
      widget.findChild<QPushButton*>(QStringLiteral("assistantSendButton"));
  auto* save =
      widget.findChild<QPushButton*>(QStringLiteral("assistantSaveDraftButton"));
  auto* draft =
      widget.findChild<QPlainTextEdit*>(QStringLiteral("assistantDraftEdit"));
  auto* sources =
      widget.findChild<QListWidget*>(QStringLiteral("assistantSourcesList"));
  auto* turn_selector =
      widget.findChild<QComboBox*>(QStringLiteral("assistantTurnSelector"));
  auto* turn_meta =
      widget.findChild<QLabel*>(QStringLiteral("assistantTurnMetaLabel"));
  auto* preview =
      widget.findChild<QTextBrowser*>(QStringLiteral("assistantDraftPreview"));
  auto* copy =
      widget.findChild<QPushButton*>(QStringLiteral("assistantCopyDraftButton"));
  auto* execution_tree =
      widget.findChild<QTreeWidget*>(QStringLiteral("assistantExecutionTree"));
  auto* source_state = widget.findChild<QLabel*>(
      QStringLiteral("assistantSourceStateLabel"));
  ASSERT_NE(aircraft_list, nullptr);
  ASSERT_NE(prompt, nullptr);
  ASSERT_NE(new_session, nullptr);
  ASSERT_NE(send, nullptr);
  ASSERT_NE(save, nullptr);
  ASSERT_NE(draft, nullptr);
  ASSERT_NE(sources, nullptr);
  ASSERT_NE(turn_selector, nullptr);
  ASSERT_NE(turn_meta, nullptr);
  ASSERT_NE(preview, nullptr);
  ASSERT_NE(copy, nullptr);
  ASSERT_NE(execution_tree, nullptr);
  ASSERT_NE(source_state, nullptr);
  new_session->click();
  prompt->setPlainText(QStringLiteral("根据档案回答当前飞机是什么"));
  send->click();
  aircraft_list->setCurrentRow(1);
  QCoreApplication::processEvents();
  EXPECT_FALSE(save->isEnabled());
  ASSERT_TRUE(waitForUi([&]() {
    return !draft->toPlainText().trimmed().isEmpty() ||
           server.requestCount() >= 2;
  }, 15000));
  EXPECT_FALSE(save->isEnabled()) << "切换飞机后不能保存到另一架飞机";
  aircraft_list->setCurrentRow(0);
  QCoreApplication::processEvents();
  ASSERT_TRUE(waitForUi([&]() { return save->isEnabled(); }, 5000));
  EXPECT_TRUE(draft->toPlainText().contains(QStringLiteral("AI 辅助分析，待人工复核")));
  EXPECT_TRUE(draft->toPlainText().contains(QStringLiteral("| 项目 | 值 |")));
  EXPECT_TRUE(preview->toHtml().contains(QStringLiteral("<table")));
  EXPECT_GT(sources->count(), 0);
  EXPECT_GT(execution_tree->topLevelItemCount(), 0);
  EXPECT_GT(execution_tree->topLevelItem(0)->childCount(), 0);
  copy->click();
  EXPECT_TRUE(QApplication::clipboard()->text().contains(
      QStringLiteral("| 项目 | 值 |")));
  EXPECT_FALSE(QFileInfo::exists(
      QDir(root).filePath(QStringLiteral("assistant"))));
  save->click();
  ASSERT_TRUE(waitForUi([&]() { return !save->isEnabled(); }, 5000));

  QDir assistant_root(QDir(root).filePath(QStringLiteral("assistant")));
  const QStringList records =
      assistant_root.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
  ASSERT_EQ(records.size(), 1);
  EXPECT_TRUE(QFile::exists(
      assistant_root.filePath(
          records.front() + QStringLiteral("/report.md"))));
  QFile saved_report(
      assistant_root.filePath(
          records.front() + QStringLiteral("/report.md")));
  ASSERT_TRUE(saved_report.open(QIODevice::ReadOnly));
  const QString saved_report_text =
      QString::fromUtf8(saved_report.readAll());
  EXPECT_TRUE(saved_report_text.contains(QStringLiteral("| 项目 | 值 |")));
  EXPECT_TRUE(saved_report_text.contains(QStringLiteral("```text")));
  const ProjectLoadResult loaded = ProjectStore::loadProject(root);
  ASSERT_TRUE(loaded.project);
  QString document;
  ASSERT_TRUE(ProjectStore::loadAircraftDocument(
      *loaded.project, loaded.project->aircraft[0], document, error))
      << error.toStdString();
  EXPECT_TRUE(document.contains(QStringLiteral("../assistant/")));
  const QString first_draft = draft->toPlainText();

  prompt->setPlainText(QStringLiteral("再回答一个不调用工具的问题"));
  send->click();
  ASSERT_TRUE(waitForUi(
      [&]() { return turn_selector->count() == 2; }, 10000));
  ASSERT_EQ(turn_selector->count(), 2);
  turn_selector->setCurrentIndex(0);
  QCoreApplication::processEvents();
  EXPECT_EQ(draft->toPlainText(), first_draft);
  EXPECT_GT(sources->count(), 0);
  EXPECT_TRUE(source_state->text().contains(QStringLiteral("已过期")));
  EXPECT_GT(execution_tree->topLevelItemCount(), 0);
  EXPECT_FALSE(save->isEnabled());
  turn_selector->setCurrentIndex(1);
  QCoreApplication::processEvents();
  EXPECT_TRUE(preview->toPlainText().contains(QStringLiteral("第二轮回答")));
  EXPECT_TRUE(save->isEnabled());
  EXPECT_FALSE(turn_meta->text().isEmpty());
  QSettings store(QStringLiteral("PlotJuggler"), QStringLiteral("AircraftKnowledge"));
  for (const QString& key : store.allKeys()) {
    EXPECT_FALSE(store.value(key).toString().contains(
        QStringLiteral("sk-widget-test-only")));
  }
}

TEST(AircraftKnowledgeWidget, AssistantSettingsExposeBoundedToolLoopControl) {
  ai::ApiSettings settings;
  settings.max_tool_rounds = 6;
  ai::AssistantSettingsDialog dialog(settings, {});
  auto* rounds =
      dialog.findChild<QSpinBox*>(QStringLiteral("maxToolRoundsSpinBox"));
  ASSERT_NE(rounds, nullptr);
  EXPECT_EQ(rounds->minimum(), 1);
  EXPECT_EQ(rounds->maximum(), 12);
  EXPECT_EQ(rounds->value(), 6);
  rounds->setValue(10);
  EXPECT_EQ(dialog.settings().max_tool_rounds, 10);
  const QString snapshot_root =
      qEnvironmentVariable("PJ_TEST_UI_SNAPSHOT_DIR");
  if (!snapshot_root.isEmpty() && QDir().mkpath(snapshot_root)) {
    dialog.show();
    QCoreApplication::processEvents();
    EXPECT_TRUE(dialog.grab().save(
        QDir(snapshot_root).filePath(
            QStringLiteral("tool-loop-settings.png"))));
  }
}

TEST(AircraftKnowledgeWidget, EmbedsAssistantPanelAndTracksSelectedAircraft) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString root =
      QDir(temporary.path()).filePath(QStringLiteral("AI panel 项目"));
  Project project;
  QString error;
  ASSERT_TRUE(ProjectStore::createProject(
      root, QStringLiteral("AI panel"), project, error))
      << error.toStdString();
  AircraftRecord first;
  AircraftRecord second;
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("飞机 A"), first, error))
      << error.toStdString();
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("飞机 B"), second, error))
      << error.toStdString();

  AircraftKnowledgeWidget widget;
  QString restore_error;
  ASSERT_TRUE(widget.restoreState(
      QJsonObject{
          {QStringLiteral("project_path"), root},
          {QStringLiteral("aircraft_id"), first.id},
      },
      restore_error))
      << restore_error.toStdString();

  auto* tabs = widget.findChild<QTabWidget*>(QStringLiteral("contentTabs"));
  auto* list = widget.findChild<QListWidget*>(QStringLiteral("aircraftList"));
  auto* aircraft_summary =
      widget.findChild<QLabel*>(QStringLiteral("assistantAircraftSummaryLabel"));
  auto* send =
      widget.findChild<QPushButton*>(QStringLiteral("assistantSendButton"));
  auto* save =
      widget.findChild<QPushButton*>(QStringLiteral("assistantSaveDraftButton"));
  auto* scope_toggle =
      widget.findChild<QToolButton*>(QStringLiteral("assistantScopeToggleButton"));
  auto* scope_preview =
      widget.findChild<QTextBrowser*>(QStringLiteral("assistantScopePreview"));
  auto* sidebar_toggle = widget.findChild<QToolButton*>(
      QStringLiteral("assistantSidebarToggleButton"));
  auto* sidebar = widget.findChild<QWidget*>(
      QStringLiteral("assistantOutputSidebar"));
  auto* assistant_splitter =
      widget.findChild<QSplitter*>(QStringLiteral("assistantSplitter"));
  ASSERT_NE(tabs, nullptr);
  ASSERT_NE(list, nullptr);
  ASSERT_NE(aircraft_summary, nullptr);
  ASSERT_NE(send, nullptr);
  ASSERT_NE(save, nullptr);
  ASSERT_NE(scope_toggle, nullptr);
  ASSERT_NE(scope_preview, nullptr);
  ASSERT_NE(sidebar_toggle, nullptr);
  ASSERT_NE(sidebar, nullptr);
  ASSERT_NE(assistant_splitter, nullptr);
  tabs->setCurrentIndex(4);
  widget.resize(1366, 768);
  widget.show();
  QCoreApplication::processEvents();
  EXPECT_TRUE(send->isVisible());
  EXPECT_TRUE(save->isVisible());
  auto* stop =
      widget.findChild<QPushButton*>(QStringLiteral("assistantStopButton"));
  ASSERT_NE(stop, nullptr);
  EXPECT_TRUE(stop->isVisible());
  const QString snapshot_dir =
      qEnvironmentVariable("PJ_TEST_UI_SNAPSHOT_DIR");
  if (!snapshot_dir.isEmpty()) {
    ASSERT_TRUE(QDir().mkpath(snapshot_dir));
    const QString snapshot_path =
        QDir(snapshot_dir).filePath(QStringLiteral("assistant-panel-1366x768.png"));
    EXPECT_TRUE(widget.grab().save(snapshot_path));
  }
  bool found_assistant_tab = false;
  for (int index = 0; index < tabs->count(); ++index) {
    if (tabs->tabText(index) == QStringLiteral("AI 助手")) {
      found_assistant_tab = true;
    }
  }
  EXPECT_TRUE(found_assistant_tab);
  EXPECT_TRUE(aircraft_summary->text().contains(QStringLiteral("飞机 A")));
  EXPECT_FALSE(scope_toggle->isChecked());
  EXPECT_TRUE(scope_preview->isHidden());
  QCoreApplication::processEvents();
  scope_toggle->click();
  EXPECT_TRUE(scope_preview->isVisibleTo(&widget));
  sidebar_toggle->click();
  EXPECT_TRUE(sidebar->isHidden());
  sidebar_toggle->click();
  EXPECT_FALSE(sidebar->isHidden());
  list->setCurrentRow(1);
  QCoreApplication::processEvents();
  EXPECT_TRUE(aircraft_summary->text().contains(QStringLiteral("飞机 B")));
  EXPECT_FALSE(save->isEnabled());

  tabs->setCurrentIndex(4);
  scope_toggle->setChecked(true);
  sidebar_toggle->setChecked(false);
  assistant_splitter->setSizes({650, 450});
  const QJsonObject saved_state = widget.stateJson();
  AircraftKnowledgeWidget restored;
  QString restored_error;
  ASSERT_TRUE(restored.restoreState(saved_state, restored_error))
      << restored_error.toStdString();
  auto* restored_scope = restored.findChild<QToolButton*>(
      QStringLiteral("assistantScopeToggleButton"));
  auto* restored_sidebar = restored.findChild<QToolButton*>(
      QStringLiteral("assistantSidebarToggleButton"));
  auto* restored_tabs =
      restored.findChild<QTabWidget*>(QStringLiteral("contentTabs"));
  auto* restored_splitter =
      restored.findChild<QSplitter*>(QStringLiteral("assistantSplitter"));
  ASSERT_NE(restored_scope, nullptr);
  ASSERT_NE(restored_sidebar, nullptr);
  ASSERT_NE(restored_tabs, nullptr);
  ASSERT_NE(restored_splitter, nullptr);
  EXPECT_TRUE(restored_scope->isChecked());
  EXPECT_FALSE(restored_sidebar->isChecked());
  EXPECT_EQ(restored_tabs->currentIndex(), 4);
  EXPECT_GT(restored_splitter->sizes().value(1), 0);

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

TEST(AircraftKnowledgeWidget, RealBinWorkflowDrawsAndSavesEvidenceInPluginTab) {
  const QString real_log = qEnvironmentVariable("PJ_TEST_REAL_BIN");
  if (real_log.isEmpty() || !QFileInfo::exists(real_log)) {
    GTEST_SKIP() << "Set PJ_TEST_REAL_BIN to run evidence GUI integration";
  }
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString root =
      QDir(temporary.path()).filePath(QStringLiteral("证据 中文 路径"));
  Project project;
  QString error;
  ASSERT_TRUE(ProjectStore::createProject(
      root, QStringLiteral("证据 GUI"), project, error))
      << error.toStdString();
  AircraftRecord aircraft;
  ASSERT_TRUE(ProjectStore::createAircraft(
      project, root, QStringLiteral("证据飞机"), aircraft, error))
      << error.toStdString();
  ASSERT_TRUE(QDir(root).mkpath(QStringLiteral("logs")));
  const QString copied =
      QDir(root).filePath(QStringLiteral("logs/真实 flight.bin"));
  ASSERT_TRUE(QFile::copy(real_log, copied));
  LogReference log = ProjectStore::makeLogReference(
      root, copied, QStringLiteral("真实架次"));
  aircraft.logs.push_back(log);
  project.aircraft[0] = aircraft;
  ASSERT_TRUE(ProjectStore::saveProject(project, root, error));

  QApplication::setFont(QFont(QStringLiteral("Microsoft YaHei UI"), 10));
  AircraftKnowledgeWidget widget;
  ASSERT_TRUE(widget.restoreState(
      QJsonObject{
          {QStringLiteral("project_path"), root},
          {QStringLiteral("aircraft_id"), aircraft.id},
      },
      error))
      << error.toStdString();
  auto* tabs =
      widget.findChild<QTabWidget*>(QStringLiteral("contentTabs"));
  auto* log_table = widget.findChild<QTableWidget*>(QStringLiteral("logTable"));
  auto* workspace =
      widget.findChild<QWidget*>(QStringLiteral("researchTab"));
  auto* workflow =
      widget.findChild<QComboBox*>(QStringLiteral("workflowCombo"));
  auto* plot =
      widget.findChild<QWidget*>(QStringLiteral("logEvidencePlot"));
  auto* run =
      widget.findChild<QPushButton*>(QStringLiteral("runWorkflowButton"));
  auto* save =
      widget.findChild<QPushButton*>(QStringLiteral("saveEvidenceButton"));
  auto* table =
      widget.findChild<QTableWidget*>(QStringLiteral("researchTable"));
  auto* preview =
      widget.findChild<QTextBrowser*>(QStringLiteral("evidencePreview"));
  auto* status =
      widget.findChild<QLabel*>(QStringLiteral("evidenceStatusLabel"));
  ASSERT_NE(tabs, nullptr);
  ASSERT_NE(log_table, nullptr);
  ASSERT_NE(workspace, nullptr);
  ASSERT_NE(workflow, nullptr);
  ASSERT_NE(plot, nullptr);
  ASSERT_NE(run, nullptr);
  ASSERT_NE(save, nullptr);
  ASSERT_NE(table, nullptr);
  ASSERT_NE(preview, nullptr);
  ASSERT_NE(status, nullptr);
  ASSERT_GE(workflow->count(), 3);
  ASSERT_EQ(log_table->rowCount(), 1);
  log_table->setCurrentCell(0, 0);
  tabs->setCurrentWidget(workspace);
  QCoreApplication::processEvents();
  ASSERT_TRUE(run->isEnabled());
  run->click();

  ASSERT_TRUE(waitForUi([&]() { return save->isEnabled(); }, 120000))
      << status->text().toStdString();
  EXPECT_TRUE(preview->toPlainText().contains(QStringLiteral("真实日志证据")));
  EXPECT_TRUE(preview->toPlainText().contains(QStringLiteral("SHA-256")));
  EXPECT_TRUE(plot->isVisibleTo(&widget));
  save->click();
  ASSERT_TRUE(waitForUi([&]() { return !save->isEnabled(); }, 10000));
  EXPECT_GT(table->rowCount(), 0);
  const QString snapshot_root =
      qEnvironmentVariable("PJ_TEST_UI_SNAPSHOT_DIR");
  if (!snapshot_root.isEmpty() && QDir().mkpath(snapshot_root)) {
    const QString snapshot =
        QDir(snapshot_root).filePath(QStringLiteral("v06-workflow-evidence.png"));
    EXPECT_TRUE(widget.grab().save(snapshot));
  }

  ProjectLoadResult reopened = ProjectStore::loadProject(root);
  ASSERT_TRUE(reopened.project.has_value()) << reopened.error.toStdString();
  ASSERT_EQ(reopened.project->aircraft[0].evidence.size(), 1);
  EXPECT_EQ(
      reopened.project->aircraft[0].evidence[0].review_status.toStdString(),
      "待复核");
  EXPECT_EQ(
      reopened.project->aircraft[0].evidence[0].workflow_id.toStdString(),
      workflow->currentData().toString().toStdString());
  EXPECT_TRUE(QFile::exists(
      QDir(root).filePath(
          QStringLiteral("evidence/%1/report.md")
              .arg(reopened.project->aircraft[0].evidence[0].run_id))));
  QString document;
  ASSERT_TRUE(ProjectStore::loadAircraftDocument(
      *reopened.project, reopened.project->aircraft[0], document, error));
  EXPECT_TRUE(document.contains(QStringLiteral("日志证据，待人工复核")));
  EXPECT_TRUE(document.contains(QStringLiteral("../evidence/")));
}

}  // namespace
}  // namespace aircraft_knowledge
