// SPDX-License-Identifier: MPL-2.0

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

#include <optional>
#include <algorithm>

#include "analysis_record.h"
#include "assistant_controller.h"
#include "assistant_deepseek_client.h"
#include "assistant_record.h"
#include "assistant_settings.h"
#include "assistant_source_status.h"
#include "assistant_tool_router.h"
#include "project_store.h"
#include "workflow_catalog.h"

namespace aircraft_knowledge::ai {
namespace {

struct MockResponse {
  int status = 200;
  QJsonObject body;
  int delay_ms = 0;
};

class MockDeepSeekServer final : public QObject {
 public:
  MockDeepSeekServer() {
    server_.listen(QHostAddress::LocalHost, 0);
    connect(&server_, &QTcpServer::newConnection, this, [this]() {
      while (server_.hasPendingConnections()) {
        QTcpSocket* socket = server_.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
          buffers_[socket].append(socket->readAll());
          QByteArray& buffer = buffers_[socket];
          qsizetype header_end = buffer.indexOf("\r\n\r\n");
          if (header_end < 0) {
            return;
          }
          const QByteArray headers = buffer.left(header_end);
          qsizetype content_length = 0;
          for (const QByteArray& line : headers.split('\n')) {
            const QByteArray trimmed = line.trimmed();
            if (trimmed.toLower().startsWith("content-length:")) {
              content_length =
                  trimmed.mid(trimmed.indexOf(':') + 1).trimmed().toLongLong();
            } else if (trimmed.toLower().startsWith("authorization:")) {
              authorization_headers_.append(trimmed.mid(trimmed.indexOf(':') + 1).trimmed());
            }
          }
          if (buffer.size() < header_end + 4 + content_length) {
            return;
          }
          const QByteArray body =
              buffer.mid(header_end + 4, content_length);
          request_bodies_.append(body);
          if (responses_.isEmpty()) {
            respond(socket, 500, QJsonObject{{QStringLiteral("error"),
                                              QStringLiteral("no mock response")}}, 0);
          } else {
            const MockResponse response = responses_.dequeue();
            respond(socket, response.status, response.body, response.delay_ms);
          }
          buffers_.remove(socket);
        });
      }
    });
  }

  [[nodiscard]] bool valid() const { return server_.isListening(); }
  [[nodiscard]] QUrl baseUrl() const {
    return QUrl(
        QStringLiteral("http://127.0.0.1:%1").arg(server_.serverPort()));
  }
  void enqueue(const QJsonObject& body, int status = 200, int delay_ms = 0) {
    responses_.enqueue(MockResponse{status, body, delay_ms});
  }
  [[nodiscard]] const QList<QByteArray>& requestBodies() const {
    return request_bodies_;
  }
  [[nodiscard]] const QList<QByteArray>& authorizationHeaders() const {
    return authorization_headers_;
  }

 private:
  void respond(
      QTcpSocket* socket, int status, const QJsonObject& body, int delay_ms) {
    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
    QTimer::singleShot(delay_ms, socket, [socket, status, payload]() {
      if (socket->state() != QTcpSocket::ConnectedState) {
        socket->deleteLater();
        return;
      }
      const QByteArray reason =
          status == 200 ? QByteArray("OK")
                        : status == 401 ? QByteArray("Unauthorized")
                                        : status == 429 ? QByteArray("Too Many Requests")
                                                        : QByteArray("Error");
      socket->write(
          "HTTP/1.1 " + QByteArray::number(status) + " " + reason +
          "\r\nContent-Type: application/json\r\nConnection: close\r\n"
          "Content-Length: " +
          QByteArray::number(payload.size()) + "\r\n\r\n" + payload);
      socket->disconnectFromHost();
      connect(socket, &QTcpSocket::disconnected, socket, &QTcpSocket::deleteLater);
    });
  }

  QTcpServer server_;
  QQueue<MockResponse> responses_;
  QHash<QTcpSocket*, QByteArray> buffers_;
  QList<QByteArray> request_bodies_;
  QList<QByteArray> authorization_headers_;
};

QJsonObject chatResponse(
    const QString& content, const QString& reasoning = {},
    const QJsonArray& tool_calls = {}, const QString& finish_reason = {}) {
  QJsonObject message{
      {QStringLiteral("role"), QStringLiteral("assistant")},
      {QStringLiteral("content"), content},
  };
  if (!reasoning.isEmpty()) {
    message.insert(QStringLiteral("reasoning_content"), reasoning);
  }
  if (!tool_calls.isEmpty()) {
    message.insert(QStringLiteral("tool_calls"), tool_calls);
  }
  const QString finish =
      finish_reason.isEmpty()
          ? (tool_calls.isEmpty() ? QStringLiteral("stop")
                                  : QStringLiteral("tool_calls"))
          : finish_reason;
  return {
      {QStringLiteral("id"), QStringLiteral("chatcmpl-test")},
      {QStringLiteral("model"), QStringLiteral("deepseek-chat")},
      {QStringLiteral("choices"),
       QJsonArray{QJsonObject{
           {QStringLiteral("index"), 0},
           {QStringLiteral("message"), message},
           {QStringLiteral("finish_reason"), finish},
       }}},
      {QStringLiteral("usage"),
       QJsonObject{
           {QStringLiteral("prompt_tokens"), 10},
           {QStringLiteral("completion_tokens"), 5},
           {QStringLiteral("total_tokens"), 15},
       }},
  };
}

QJsonObject toolCall(
    const QString& id, const QString& name, const QJsonObject& arguments) {
  return {
      {QStringLiteral("id"), id},
      {QStringLiteral("type"), QStringLiteral("function")},
      {QStringLiteral("function"),
       QJsonObject{
           {QStringLiteral("name"), name},
           {QStringLiteral("arguments"),
            QString::fromUtf8(
                QJsonDocument(arguments).toJson(QJsonDocument::Compact))},
       }},
  };
}

bool waitUntil(
    const std::function<bool()>& predicate, int timeout_ms = 10000) {
  QElapsedTimer timer;
  timer.start();
  while (!predicate() && timer.elapsed() < timeout_ms) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  return predicate();
}

AssistantContext makeContext(
    const Project& project, const AircraftRecord& aircraft) {
  AssistantContext context;
  context.project_id = project.project_id;
  context.project_root = project.root_path;
  context.project_name = project.name;
  context.aircraft_id = aircraft.id;
  context.aircraft_name = aircraft.name;
  context.document_relative_path = aircraft.document;
  QString error;
  EXPECT_TRUE(ProjectStore::loadAircraftDocument(
      project, aircraft, context.document_text, error))
      << error.toStdString();
  context.logs = aircraft.logs;
  context.configurations = aircraft.configurations;
  context.sorties = aircraft.sorties;
  context.evidence = aircraft.evidence;
  context.issues = aircraft.issues;
  context.modifications = aircraft.modifications;
  context.retests = aircraft.retests;
  return context;
}

AssistantResult runTurn(
    AssistantController& controller, const QString& prompt,
    int timeout_ms = 15000) {
  std::optional<AssistantResult> completed;
  QObject::connect(
      &controller, &AssistantController::completed,
      [&completed](AssistantResult result) {
        completed = std::move(result);
      });
  EXPECT_TRUE(controller.startTurn(prompt));
  EXPECT_TRUE(waitUntil([&completed]() { return completed.has_value(); }, timeout_ms));
  return completed.value_or(AssistantResult{});
}

struct TestProject {
  QTemporaryDir temporary;
  Project project;
  AircraftRecord first;
  AircraftRecord second;
  QString error;
};

std::unique_ptr<TestProject> createProject() {
  auto data = std::make_unique<TestProject>();
  if (!data->temporary.isValid() ||
      !ProjectStore::createProject(
          data->temporary.path(), QStringLiteral("AI 测试项目"), data->project,
          data->error) ||
      !ProjectStore::createAircraft(
          data->project, data->project.root_path, QStringLiteral("飞机 A"),
          data->first, data->error) ||
      !ProjectStore::createAircraft(
          data->project, data->project.root_path, QStringLiteral("飞机 B"),
          data->second, data->error)) {
    ADD_FAILURE() << data->error.toStdString();
  }
  return data;
}

class FakePj4DataProvider final : public Pj4DataProvider {
 public:
  QJsonArray datasets;
  QHash<qint64, QJsonObject> windows;
  mutable int catalog_calls = 0;
  mutable int read_calls = 0;
  mutable int load_requests = 0;
  mutable int load_status_calls = 0;
  mutable QString requested_load_path;

  bool available() const override { return true; }
  QString description() const override {
    return QStringLiteral("fake pj4 datastore for protocol tests");
  }
  QJsonObject catalog() const override {
    ++catalog_calls;
    return {
        {"ok", true},
        {"backend", "pj4_datastore"},
        {"auto_load", false},
        {"datasets", datasets},
    };
  }
  QJsonObject readWindow(
      qint64 dataset_id, const QString& field_key, double t0_s, double t1_s,
      int max_points) const override {
    ++read_calls;
    QJsonObject result = windows.value(dataset_id);
    if (result.isEmpty()) {
      return {
          {"ok", false},
          {"error",
           QJsonObject{{"code", "dataset_not_loaded"},
                       {"message", "fake dataset is not loaded"}}},
      };
    }
    result["requested_t0_s"] = t0_s;
    result["requested_t1_s"] = t1_s;
    result["field_key"] = field_key;
    result["max_points"] = max_points;
    return result;
  }
  QJsonObject requestSourceLoad(
      const QString& source_path) const override {
    ++load_requests;
    requested_load_path = source_path;
    return {
        {"ok", true},
        {"status", "loading"},
        {"request_id", 42},
        {"source_path", source_path},
    };
  }
  QJsonObject sourceLoadStatus(qint64 request_id) const override {
    ++load_status_calls;
    return {
        {"ok", true},
        {"status", "loaded"},
        {"request_id", request_id},
        {"dataset_id", 909},
    };
  }
};

void writeTextFile(const QString& path, const QByteArray& bytes) {
  QFile file(path);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  ASSERT_EQ(file.write(bytes), bytes.size());
  file.close();
}

QString makeSyntheticBin(
    const QString& project_root, bool evidence_fixtures = false) {
  const AnalysisRuntime runtime = AnalysisRunner::discoverRuntime();
  if (!runtime.available()) {
    return {};
  }
  const QString path =
      QDir(project_root).filePath(QStringLiteral("logs/assistant-flight.bin"));
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
    return {};
  }
  const QString generator =
      QStringLiteral(PJ_AIRCRAFT_KNOWLEDGE_SOURCE_DIR) +
      QStringLiteral("/tests/generate_synthetic_fft_bin.py");
  QProcess process;
  QStringList arguments{
      QStringLiteral("-B"), generator, path};
  if (evidence_fixtures) {
    arguments.append(QStringLiteral("--evidence-fixtures"));
  }
  process.start(runtime.python_program, arguments);
  if (!process.waitForFinished(30000) || process.exitCode() != 0) {
    return {};
  }
  return path;
}

ToolExecution runRouterTool(
    AssistantToolRouter& router, const QString& call_id,
    const QString& name, const QJsonObject& arguments,
    int timeout_ms = 60000) {
  std::optional<ToolExecution> completed;
  const QMetaObject::Connection connection = QObject::connect(
      &router, &AssistantToolRouter::executionFinished,
      [&completed](ToolExecution value) { completed = std::move(value); });
  router.executeRaw(
      call_id, name,
      QString::fromUtf8(
          QJsonDocument(arguments).toJson(QJsonDocument::Compact)));
  EXPECT_TRUE(waitUntil([&]() { return completed.has_value(); }, timeout_ms));
  QObject::disconnect(connection);
  return completed.value_or(ToolExecution{});
}

TEST(AssistantSettingsStore, PersistsAndClampsMaxToolRounds) {
  QSettings store(
      QStringLiteral("PlotJuggler"), QStringLiteral("AircraftKnowledge"));
  const QString key = QStringLiteral("assistant/max_tool_rounds");
  const bool existed = store.contains(key);
  const QVariant previous = store.value(key);
  store.setValue(key, 9);
  EXPECT_EQ(
      AssistantSettingsStore::loadApiSettings().max_tool_rounds, 9);
  store.setValue(key, 99);
  EXPECT_EQ(
      AssistantSettingsStore::loadApiSettings().max_tool_rounds, 12);
  store.setValue(key, 0);
  EXPECT_EQ(
      AssistantSettingsStore::loadApiSettings().max_tool_rounds, 1);
  if (existed) {
    store.setValue(key, previous);
  } else {
    store.remove(key);
  }
}

TEST(AssistantDeepSeekClient, SendsNonStreamingChatRequestWithBearerHeader) {
  MockDeepSeekServer server;
  ASSERT_TRUE(server.valid());
  server.enqueue(chatResponse(QStringLiteral("普通回答")));

  DeepSeekClient client;
  std::optional<DeepSeekReply> reply;
  std::optional<DeepSeekError> failure;
  QString started_request_id;
  QObject::connect(
      &client, &DeepSeekClient::requestStarted,
      [&started_request_id](const QString& request_id, const QString&) {
        started_request_id = request_id;
      });
  QObject::connect(
      &client, &DeepSeekClient::replyReady,
      [&reply](DeepSeekReply value) { reply = std::move(value); });
  QObject::connect(
      &client, &DeepSeekClient::requestFailed,
      [&failure](DeepSeekError value) { failure = std::move(value); });
  ApiSettings settings;
  settings.base_url = server.baseUrl();
  settings.model = QStringLiteral("deepseek-chat");
  settings.timeout_ms = 3000;
  client.sendChat(
      settings, QStringLiteral("sk-test-do-not-leak"),
      QJsonArray{QJsonObject{
          {QStringLiteral("role"), QStringLiteral("user")},
          {QStringLiteral("content"), QStringLiteral("你好")},
      }});
  ASSERT_TRUE(waitUntil([&]() { return reply.has_value() || failure.has_value(); }));
  ASSERT_FALSE(failure.has_value()) << failure->message.toStdString();
  ASSERT_TRUE(reply.has_value());
  EXPECT_FALSE(started_request_id.isEmpty());
  EXPECT_EQ(reply->client_request_id, started_request_id);
  EXPECT_EQ(
      reply->message.value(QStringLiteral("content")).toString(),
      QStringLiteral("普通回答"));
  ASSERT_EQ(server.requestBodies().size(), 1);
  const QJsonObject payload =
      QJsonDocument::fromJson(server.requestBodies().front()).object();
  EXPECT_FALSE(payload.value(QStringLiteral("stream")).toBool(true));
  EXPECT_EQ(payload.value(QStringLiteral("model")).toString(), QStringLiteral("deepseek-chat"));
  ASSERT_EQ(server.authorizationHeaders().size(), 1);
  EXPECT_EQ(
      server.authorizationHeaders().front(),
      QByteArray("Bearer sk-test-do-not-leak"));
}

TEST(AssistantDeepSeekClient, HandlesAuthenticationRateLimitAndInvalidJson) {
  MockDeepSeekServer server;
  ASSERT_TRUE(server.valid());
  ApiSettings settings;
  settings.base_url = server.baseUrl();
  settings.timeout_ms = 2000;

  server.enqueue(
      QJsonObject{{QStringLiteral("error"),
                   QJsonObject{
                       {QStringLiteral("message"), QStringLiteral("bad key")},
                       {QStringLiteral("code"), QStringLiteral("invalid_api_key")},
                   }}},
      401);
  DeepSeekClient client;
  std::optional<DeepSeekError> failure;
  QObject::connect(
      &client, &DeepSeekClient::requestFailed,
      [&failure](DeepSeekError value) { failure = std::move(value); });
  client.sendChat(settings, QStringLiteral("bad"), QJsonArray{});
  ASSERT_TRUE(waitUntil([&]() { return failure.has_value(); }));
  EXPECT_EQ(failure->kind, DeepSeekErrorKind::kAuthentication);

  failure.reset();
  server.enqueue(
      QJsonObject{{QStringLiteral("error"),
                   QJsonObject{
                       {QStringLiteral("message"), QStringLiteral("rate limited")},
                   }}},
      429);
  client.sendChat(settings, QStringLiteral("key"), QJsonArray{});
  ASSERT_TRUE(waitUntil([&]() { return failure.has_value(); }));
  EXPECT_EQ(failure->kind, DeepSeekErrorKind::kRateLimited);

  failure.reset();
  server.enqueue(
      QJsonObject{{QStringLiteral("choices"), QStringLiteral("not-array")}});
  client.sendChat(settings, QStringLiteral("key"), QJsonArray{});
  ASSERT_TRUE(waitUntil([&]() { return failure.has_value(); }));
  EXPECT_EQ(failure->kind, DeepSeekErrorKind::kInvalidJson);

  failure.reset();
  server.enqueue(chatResponse(
      QString(4 * 1024 * 1024 + 1024, QChar(u'x'))));
  client.sendChat(settings, QStringLiteral("key"), QJsonArray{});
  ASSERT_TRUE(waitUntil([&]() { return failure.has_value(); }, 10000));
  EXPECT_EQ(failure->kind, DeepSeekErrorKind::kResponseTooLarge);
}

TEST(AssistantDeepSeekClient, ReportsOfflineNetworkFailure) {
  QTcpServer probe;
  ASSERT_TRUE(probe.listen(QHostAddress::LocalHost, 0));
  const quint16 closed_port = probe.serverPort();
  probe.close();

  ApiSettings settings;
  settings.base_url =
      QUrl(QStringLiteral("http://127.0.0.1:%1").arg(closed_port));
  settings.timeout_ms = 1000;
  DeepSeekClient client;
  std::optional<DeepSeekError> failure;
  QObject::connect(
      &client, &DeepSeekClient::requestFailed,
      [&failure](DeepSeekError value) { failure = std::move(value); });
  client.sendChat(
      settings, QStringLiteral("key"),
      QJsonArray{QJsonObject{
          {QStringLiteral("role"), QStringLiteral("user")},
          {QStringLiteral("content"), QStringLiteral("offline")},
      }});
  ASSERT_TRUE(waitUntil([&]() { return failure.has_value(); }, 5000));
  EXPECT_TRUE(
      failure->kind == DeepSeekErrorKind::kNetwork ||
      failure->kind == DeepSeekErrorKind::kTimeout);
}

TEST(AssistantController, Pj4ToolIsSentAndReturnedThroughTheRealApiLoop) {
  MockDeepSeekServer server;
  ASSERT_TRUE(server.valid());
  server.enqueue(chatResponse(
      {}, {},
      QJsonArray{toolCall(
          QStringLiteral("call-pj4-catalog"),
          QStringLiteral("list_pj4_datasets"), {})}));
  server.enqueue(chatResponse(QStringLiteral("宿主目录已读取 [S1]")));

  auto project = createProject();
  AssistantContext context = makeContext(project->project, project->first);
  auto fake = std::make_shared<FakePj4DataProvider>();
  context.pj4_data = fake;
  ApiSettings settings;
  settings.base_url = server.baseUrl();
  settings.model = QStringLiteral("deepseek-chat");
  settings.max_tool_rounds = 4;
  AssistantController controller(context, settings, QStringLiteral("test-key"));
  const AssistantResult result =
      runTurn(controller, QStringLiteral("列出 PJ4 宿主数据"));
  ASSERT_TRUE(result.success) << result.error.toStdString();
  ASSERT_GE(server.requestBodies().size(), 2);
  const QJsonObject first_request =
      QJsonDocument::fromJson(server.requestBodies().first()).object();
  const QJsonArray tools = first_request.value(QStringLiteral("tools")).toArray();
  ASSERT_EQ(tools.size(), 16);
  bool found = false;
  for (const QJsonValue& value : tools) {
    if (value.toObject()
            .value(QStringLiteral("function"))
            .toObject()
            .value(QStringLiteral("name"))
            .toString() == QStringLiteral("list_pj4_datasets")) {
      found = true;
    }
  }
  EXPECT_TRUE(found);
  const QJsonObject second_request =
      QJsonDocument::fromJson(server.requestBodies().at(1)).object();
  const QJsonArray messages =
      second_request.value(QStringLiteral("messages")).toArray();
  ASSERT_FALSE(messages.isEmpty());
  EXPECT_EQ(
      messages.last().toObject().value(QStringLiteral("role")).toString(),
      QStringLiteral("tool"));
  EXPECT_EQ(
      messages.last()
          .toObject()
          .value(QStringLiteral("tool_call_id"))
          .toString(),
      QStringLiteral("call-pj4-catalog"));
  EXPECT_TRUE(
      messages.last().toObject().value(QStringLiteral("content")).toString()
          .contains(QStringLiteral("pj4_datastore")));
  EXPECT_FALSE(result.sources.isEmpty());
}

TEST(AssistantController, ToolLoopPreservesReasoningAndMarksForgedCitation) {
  auto project = createProject();
  MockDeepSeekServer server;
  ASSERT_TRUE(server.valid());
  server.enqueue(chatResponse(
      QString(),
      QStringLiteral("first reasoning"),
      QJsonArray{
          toolCall(
              QStringLiteral("call-context"),
              QStringLiteral("read_aircraft_context"),
              QJsonObject{{QStringLiteral("focus"), QStringLiteral("传感器")}}),
          toolCall(
              QStringLiteral("call-unknown"),
              QStringLiteral("delete_file"), QJsonObject{}),
      }));
  server.enqueue(chatResponse(
      QStringLiteral("资料事实见 [S1]。伪造引用 [S99]。已读取事故曲线。路径 C:\\secret\\flight.bin"),
      QStringLiteral("second reasoning")));

  ApiSettings settings;
  settings.base_url = server.baseUrl();
  settings.timeout_ms = 5000;
  settings.max_tool_rounds = 4;
  AssistantController controller(
      makeContext(project->project, project->first), settings,
      QStringLiteral("test-key"));
  const AssistantResult result = runTurn(controller, QStringLiteral("总结当前飞机资料"));
  ASSERT_TRUE(result.success) << result.error.toStdString();
  EXPECT_TRUE(result.content.contains(QStringLiteral("[未确认引用：S99]")));
  EXPECT_TRUE(result.has_unknown_citations);
  EXPECT_TRUE(result.has_unsupported_capability_claim);
  EXPECT_TRUE(result.content.contains(QStringLiteral("能力警告")));
  EXPECT_TRUE(result.content.contains(QStringLiteral("[本地路径已隐藏]")));
  EXPECT_FALSE(result.content.contains(QStringLiteral("C:\\secret")));
  EXPECT_EQ(result.tool_calls.size(), 2);
  EXPECT_TRUE(result.tool_calls[0].ok)
      << result.tool_calls[0].error.toStdString();
  EXPECT_FALSE(result.tool_calls[1].ok);
  EXPECT_FALSE(result.message_id.isEmpty());
  EXPECT_FALSE(result.execution_events.isEmpty());
  EXPECT_TRUE(std::all_of(
      result.execution_events.begin(), result.execution_events.end(),
      [&result](const ExecutionEvent& event) {
        return event.message_id == result.message_id;
      }));
  EXPECT_TRUE(std::any_of(
      result.execution_events.begin(), result.execution_events.end(),
      [](const ExecutionEvent& event) {
        return event.category == QStringLiteral("api") &&
               !event.request_id.isEmpty();
      }));
  EXPECT_TRUE(std::any_of(
      result.execution_events.begin(), result.execution_events.end(),
      [](const ExecutionEvent& event) {
        return event.tool_call_id == QStringLiteral("call-context");
      }));

  ASSERT_EQ(server.requestBodies().size(), 2);
  const QJsonObject second =
      QJsonDocument::fromJson(server.requestBodies()[1]).object();
  const QJsonArray messages = second.value(QStringLiteral("messages")).toArray();
  bool assistant_reasoning = false;
  bool tool_ids_match = false;
  for (const QJsonValue& value : messages) {
    const QJsonObject message = value.toObject();
    if (message.value(QStringLiteral("role")).toString() == QStringLiteral("assistant")) {
      assistant_reasoning =
          message.value(QStringLiteral("reasoning_content")).toString() ==
          QStringLiteral("first reasoning");
    }
    if (message.value(QStringLiteral("role")).toString() == QStringLiteral("tool") &&
        message.value(QStringLiteral("tool_call_id")).toString() ==
            QStringLiteral("call-context")) {
      tool_ids_match = true;
    }
  }
  EXPECT_TRUE(assistant_reasoning);
  EXPECT_TRUE(tool_ids_match);
}

TEST(AssistantController, SourceIdsRemainValidAcrossTurns) {
  auto project = createProject();
  MockDeepSeekServer server;
  ASSERT_TRUE(server.valid());
  server.enqueue(chatResponse(
      QString(), {}, QJsonArray{toolCall(
                        QStringLiteral("call-context"),
                        QStringLiteral("read_aircraft_context"),
                        QJsonObject{})}));
  server.enqueue(chatResponse(QStringLiteral("第一轮资料 [S1]")));
  server.enqueue(chatResponse(QStringLiteral("第二轮继续引用同一条资料 [S1]")));
  ApiSettings settings;
  settings.base_url = server.baseUrl();
  settings.timeout_ms = 5000;
  AssistantController controller(
      makeContext(project->project, project->first), settings,
      QStringLiteral("test-key"));
  const AssistantResult first =
      runTurn(controller, QStringLiteral("读取资料"));
  ASSERT_TRUE(first.success) << first.error.toStdString();
  ASSERT_FALSE(first.sources.isEmpty());
  QStringList source_ids;
  for (const SourceRecord& source : first.sources) {
    source_ids.append(source.id);
    EXPECT_FALSE(source.content_version.isEmpty());
  }

  const AssistantResult second =
      runTurn(controller, QStringLiteral("继续使用上一轮资料"));
  ASSERT_TRUE(second.success) << second.error.toStdString();
  EXPECT_TRUE(second.content.contains(QStringLiteral("[%1]").arg(source_ids.front())));
  ASSERT_EQ(second.sources.size(), 1);
  EXPECT_EQ(second.sources.front().id, source_ids.front());
  EXPECT_EQ(
      second.sources.front().content_version,
      first.sources.front().content_version);
  EXPECT_FALSE(second.content.contains(QStringLiteral("未确认引用")));
}

TEST(AssistantToolRouter, RejectsCrossAircraftAndArbitraryPathArguments) {
  auto project = createProject();
  const AssistantContext context =
      makeContext(project->project, project->first);
  AssistantToolRouter router(context);
  std::optional<ToolExecution> completed;
  QObject::connect(
      &router, &AssistantToolRouter::executionFinished,
      [&completed](ToolExecution value) { completed = std::move(value); });
  router.executeRaw(
      QStringLiteral("bad-path"), QStringLiteral("read_analysis_report"),
      QStringLiteral(
          "{\"run_id\":\"run-other\",\"path\":\"C:/secret.txt\"}"));
  ASSERT_TRUE(waitUntil([&]() { return completed.has_value(); }));
  EXPECT_FALSE(completed->ok);
  EXPECT_TRUE(completed->error.contains(QStringLiteral("不允许的字段")));

  completed.reset();
  router.executeRaw(
      QStringLiteral("cross-aircraft"),
      QStringLiteral("read_analysis_report"),
      QStringLiteral("{\"run_id\":\"run-other-aircraft\"}"));
  ASSERT_TRUE(waitUntil([&]() { return completed.has_value(); }));
  EXPECT_FALSE(completed->ok);
  EXPECT_TRUE(completed->error.contains(QStringLiteral("未关联到当前飞机")));

  completed.reset();
  router.executeRaw(
      QStringLiteral("bad-force"), QStringLiteral("run_fft"),
      QStringLiteral("{\"log_id\":\"missing\",\"force_refresh\":\"yes\"}"));
  ASSERT_TRUE(waitUntil([&]() { return completed.has_value(); }));
  EXPECT_FALSE(completed->ok);
  EXPECT_TRUE(completed->error.contains(QStringLiteral("布尔值")));

  completed.reset();
  router.executeRaw(
      QStringLiteral("bad-evidence-id"), QStringLiteral("read_log_window"),
      QStringLiteral(
          "{\"log_id\":\"missing\",\"signal_ids\":[\"../../secret\"],"
          "\"t0\":0,\"t1\":1}"));
  ASSERT_TRUE(waitUntil([&]() { return completed.has_value(); }));
  EXPECT_FALSE(completed->ok);
  EXPECT_TRUE(completed->error.contains(QStringLiteral("log_id 未登记")));
}

TEST(AssistantToolRouter, Pj4BridgeToolsUseDatastoreAndRejectUnloadedDatasets) {
  auto project = createProject();
  const QString logs_dir =
      QDir(project->project.root_path).filePath(QStringLiteral("logs"));
  ASSERT_TRUE(QDir().mkpath(logs_dir));
  const QString current_path =
      QDir(logs_dir).filePath(QStringLiteral("current-flight.bin"));
  const QString history_path =
      QDir(logs_dir).filePath(QStringLiteral("history-flight.bin"));
  writeTextFile(current_path, QByteArray("current fixture"));
  writeTextFile(history_path, QByteArray("history fixture"));

  LogReference current = ProjectStore::makeLogReference(
      project->project.root_path, current_path,
      QStringLiteral("current-flight"));
  LogReference history = ProjectStore::makeLogReference(
      project->project.root_path, history_path,
      QStringLiteral("history-flight"));
  project->first.logs = {current, history};
  ConfigurationSnapshot configuration;
  configuration.id = QStringLiteral("cfg-A");
  configuration.name = QStringLiteral("configuration A");
  project->first.configurations.append(configuration);
  SortieRecord current_sortie;
  current_sortie.id = QStringLiteral("sortie-current");
  current_sortie.configuration_id = configuration.id;
  current_sortie.log_ids = {current.id};
  SortieRecord history_sortie;
  history_sortie.id = QStringLiteral("sortie-history");
  history_sortie.configuration_id = configuration.id;
  history_sortie.log_ids = {history.id};
  project->first.sorties = {current_sortie, history_sortie};
  project->project.aircraft[0] = project->first;

  AssistantContext context = makeContext(project->project, project->first);
  auto fake = std::make_shared<FakePj4DataProvider>();
  const QJsonObject field_metadata{
      {"field_key", "IMU.GyrX@-"},
      {"field_path", "IMU.GyrX"},
      {"field_name", "GyrX"},
      {"instance", "-"},
      {"logical_type", "float64"},
      {"unit", "rad/s"},
      {"derived", false},
  };
  const auto datasetFor = [&](int id, const QString& path) {
    return QJsonObject{
        {"dataset_id", id},
        {"display_name", QFileInfo(path).fileName()},
        {"source_name", QFileInfo(path).fileName()},
        {"source_path", path},
        {"loaded", true},
        {"fields", QJsonArray{field_metadata}},
    };
  };
  fake->datasets = QJsonArray{
      datasetFor(101, current_path),
      datasetFor(202, history_path),
  };
  fake->windows.insert(
      101,
      QJsonObject{
          {"ok", true},
          {"backend", "pj4_datastore"},
          {"unit", "rad/s"},
          {"raw_first_value", 1.0},
          {"raw_last_value", 3.0},
          {"raw_min_value", 1.0},
          {"raw_max_value", 4.0},
          {"raw_min_time_s", 0.2},
          {"raw_max_time_s", 0.8},
          {"raw_sample_count", 10},
          {"returned_count", 10},
          {"raw_gap_count", 1},
          {"raw_max_gap_s", 0.4},
          {"raw_median_interval_s", 0.02},
          {"raw_gap_threshold_s", 0.1},
          {"points", QJsonArray{QJsonArray{0.0, 1.0},
                                QJsonArray{1.0, 3.0}}},
      });
  fake->windows.insert(
      202,
      QJsonObject{
          {"ok", true},
          {"backend", "pj4_datastore"},
          {"unit", "rad/s"},
          {"raw_first_value", 2.0},
          {"raw_last_value", 2.5},
          {"raw_min_value", 1.5},
          {"raw_max_value", 3.0},
          {"raw_min_time_s", 0.1},
          {"raw_max_time_s", 0.9},
          {"raw_sample_count", 10},
          {"returned_count", 10},
          {"raw_gap_count", 0},
          {"raw_max_gap_s", 0.0},
          {"raw_median_interval_s", 0.02},
          {"raw_gap_threshold_s", 0.1},
          {"points", QJsonArray{QJsonArray{0.0, 2.0},
                                QJsonArray{1.0, 2.5}}},
      });
  context.pj4_data = fake;

  AssistantToolRouter router(context);
  const QJsonArray definitions = router.toolDefinitions();
  EXPECT_EQ(definitions.size(), 16);
  QStringList names;
  for (const QJsonValue& value : definitions) {
    names.append(value.toObject()
                     .value(QStringLiteral("function"))
                     .toObject()
                     .value(QStringLiteral("name"))
                     .toString());
  }
  EXPECT_TRUE(names.contains(QStringLiteral("list_pj4_datasets")));
  EXPECT_TRUE(names.contains(QStringLiteral("load_pj4_log")));
  EXPECT_TRUE(names.contains(QStringLiteral("read_pj4_window")));
  EXPECT_TRUE(names.contains(QStringLiteral("compare_pj4_windows")));

  const ToolExecution listed = runRouterTool(
      router, QStringLiteral("pj4-list"), QStringLiteral("list_pj4_datasets"),
      {});
  ASSERT_TRUE(listed.ok) << listed.error.toStdString();
  EXPECT_EQ(
      listed.result.value(QStringLiteral("datasets")).toArray().size(), 2);

  const ToolExecution loaded = runRouterTool(
      router, QStringLiteral("pj4-load"), QStringLiteral("load_pj4_log"),
      QJsonObject{{"log_id", current.id}});
  ASSERT_TRUE(loaded.ok) << loaded.error.toStdString();
  EXPECT_EQ(fake->load_requests, 1);
  EXPECT_EQ(fake->load_status_calls, 1);
  EXPECT_EQ(fake->requested_load_path, current_path);
  EXPECT_EQ(
      loaded.result.value(QStringLiteral("dataset_id")).toInteger(), 909);

  const ToolExecution read = runRouterTool(
      router, QStringLiteral("pj4-read"), QStringLiteral("read_pj4_window"),
      QJsonObject{
          {"log_id", current.id},
          {"field_key", "IMU.GyrX@-"},
          {"t0", 0.25},
          {"t1", 1.25},
      });
  ASSERT_TRUE(read.ok) << read.error.toStdString();
  EXPECT_EQ(
      read.result.value(QStringLiteral("backend")).toString(),
      QStringLiteral("pj4_datastore"));
  EXPECT_EQ(fake->read_calls, 1);
  EXPECT_EQ(
      read.result.value(QStringLiteral("window"))
          .toObject()
          .value(QStringLiteral("requested_t0_s"))
          .toDouble(),
      0.25);

  QJsonObject shown_response;
  QObject::connect(
      &router, &AssistantToolRouter::showWindowRequested,
      [&shown_response](QJsonObject response) { shown_response = response; });
  const ToolExecution shown = runRouterTool(
      router, QStringLiteral("pj4-show"), QStringLiteral("show_pj4_window"),
      QJsonObject{
          {"log_id", current.id},
          {"field_key", "IMU.GyrX@-"},
          {"t0", 0.25},
          {"t1", 1.25},
      });
  ASSERT_TRUE(shown.ok) << shown.error.toStdString();
  EXPECT_EQ(
      shown_response.value(QStringLiteral("ui_context"))
          .toObject()
          .value(QStringLiteral("data_source"))
          .toString(),
      QStringLiteral("pj4_datastore"));

  const ToolExecution compared = runRouterTool(
      router, QStringLiteral("pj4-compare"),
      QStringLiteral("compare_pj4_windows"),
      QJsonObject{
          {"current_log_id", current.id},
          {"current_field_key", "IMU.GyrX@-"},
          {"current_t0", 0.25},
          {"current_t1", 1.25},
          {"current_phase", "cruise"},
          {"history_log_id", history.id},
          {"history_field_key", "IMU.GyrX@-"},
          {"history_t0", 0.25},
          {"history_t1", 1.25},
          {"history_phase", "cruise"},
      });
  ASSERT_TRUE(compared.ok) << compared.error.toStdString();
  const QJsonObject comparison =
      compared.result.value(QStringLiteral("comparison")).toObject();
  EXPECT_TRUE(comparison.value(QStringLiteral("comparable")).toBool());
  EXPECT_TRUE(
      comparison.value(QStringLiteral("current_metrics"))
          .toObject()
          .value(QStringLiteral("operations"))
          .isArray());
  EXPECT_EQ(
      comparison.value(QStringLiteral("phase_check"))
          .toObject()
          .value(QStringLiteral("status"))
          .toString(),
      QStringLiteral("labels_match_not_host_verified"));

  AssistantContext incompatible_context = context;
  incompatible_context.sorties[1].configuration_id = QStringLiteral("cfg-B");
  AssistantToolRouter incompatible_router(incompatible_context);
  const ToolExecution incompatible = runRouterTool(
      incompatible_router, QStringLiteral("pj4-incompatible"),
      QStringLiteral("compare_pj4_windows"),
      QJsonObject{
          {"current_log_id", current.id},
          {"current_field_key", "IMU.GyrX@-"},
          {"current_t0", 0.25},
          {"current_t1", 1.25},
          {"current_phase", "cruise"},
          {"history_log_id", history.id},
          {"history_field_key", "IMU.GyrX@-"},
          {"history_t0", 0.25},
          {"history_t1", 1.25},
          {"history_phase", "cruise"},
      });
  ASSERT_TRUE(incompatible.ok) << incompatible.error.toStdString();
  const QJsonObject incompatible_comparison =
      incompatible.result.value(QStringLiteral("comparison")).toObject();
  EXPECT_FALSE(
      incompatible_comparison.value(QStringLiteral("comparable")).toBool());
  EXPECT_FALSE(
      incompatible_comparison.value(QStringLiteral("reasons")).toArray().isEmpty());

  fake->datasets = {};
  fake->read_calls = 0;
  const ToolExecution missing = runRouterTool(
      router, QStringLiteral("pj4-missing"), QStringLiteral("read_pj4_window"),
      QJsonObject{
          {"log_id", current.id},
          {"field_key", "IMU.GyrX@-"},
          {"t0", 0.0},
          {"t1", 1.0},
      });
  EXPECT_FALSE(missing.ok);
  EXPECT_TRUE(missing.error.contains(QStringLiteral("dataset_not_loaded")));
  EXPECT_EQ(fake->read_calls, 0);
}

TEST(AssistantToolRouter, Pj4CatalogDoesNotAssociateDifferentPathsWithSameName) {
  auto project = createProject();
  const QString logs_dir =
      QDir(project->project.root_path).filePath(QStringLiteral("logs"));
  ASSERT_TRUE(QDir().mkpath(logs_dir));
  const QString registered_path =
      QDir(logs_dir).filePath(QStringLiteral("registered.bin"));
  writeTextFile(registered_path, QByteArray("registered fixture"));
  LogReference registered = ProjectStore::makeLogReference(
      project->project.root_path, registered_path,
      QStringLiteral("registered"));
  project->first.logs = {registered};
  project->project.aircraft[0] = project->first;

  auto fake = std::make_shared<FakePj4DataProvider>();
  fake->datasets = QJsonArray{
      QJsonObject{
          {"dataset_id", 999},
          {"display_name", "registered.bin"},
          {"source_name", "registered.bin"},
          {"source_path",
           QDir(project->temporary.path())
               .filePath(QStringLiteral("other/registered.bin"))},
          {"fields", QJsonArray{}},
      }};
  AssistantContext context = makeContext(project->project, project->first);
  context.pj4_data = fake;
  AssistantToolRouter router(context);

  const ToolExecution listed = runRouterTool(
      router, QStringLiteral("pj4-same-name"), QStringLiteral("list_pj4_datasets"),
      {});
  ASSERT_TRUE(listed.ok) << listed.error.toStdString();
  EXPECT_TRUE(listed.result.value(QStringLiteral("datasets")).toArray().isEmpty());
  EXPECT_EQ(
      listed.result.value(QStringLiteral("unloaded_logs")).toArray()[0]
          .toObject()
          .value(QStringLiteral("status"))
          .toString(),
      QStringLiteral("dataset_not_loaded"));
}

TEST(AssistantToolRouter, ForcedRefreshRuntimeFailureIsExplicitFailure) {
  auto project = createProject();
  const QString log_path = makeSyntheticBin(project->project.root_path);
  if (log_path.isEmpty()) {
    GTEST_SKIP() << "analysis Python unavailable";
  }
  LogReference log = ProjectStore::makeLogReference(
      project->project.root_path, log_path, QStringLiteral("强制失败日志"));
  project->first.logs.append(log);
  project->project.aircraft[0] = project->first;
  ASSERT_TRUE(ProjectStore::saveProject(
      project->project, project->project.root_path, project->error))
      << project->error.toStdString();

  const QByteArray previous_python =
      qgetenv("PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON");
  qputenv(
      "PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON",
      "C:/definitely-missing-analysis-python.exe");
  AssistantToolRouter router(
      makeContext(project->project, project->first));
  std::optional<ToolExecution> completed;
  QObject::connect(
      &router, &AssistantToolRouter::executionFinished,
      [&completed](ToolExecution value) {
        completed = std::move(value);
      });
  router.executeRaw(
      QStringLiteral("force-fail"), QStringLiteral("run_fft"),
      QString::fromUtf8(
          QJsonDocument(QJsonObject{
                            {QStringLiteral("log_id"), log.id},
                            {QStringLiteral("force_refresh"), true}})
              .toJson(QJsonDocument::Compact)));
  ASSERT_TRUE(waitUntil([&]() { return completed.has_value(); }, 10000));
  if (previous_python.isEmpty()) {
    qunsetenv("PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON");
  } else {
    qputenv("PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON", previous_python);
  }
  EXPECT_FALSE(completed->ok);
  EXPECT_TRUE(completed->error.contains(QStringLiteral("Python")));
  EXPECT_TRUE(router.newAnalysisOutcomes().isEmpty());
}

TEST(AssistantToolRouter, RealBinSignalsWindowWorkflowAndCacheAreTraceable) {
  auto project = createProject();
  QString log_path = qEnvironmentVariable("PJ_TEST_REAL_BIN");
  if (log_path.isEmpty() || !QFileInfo(log_path).isFile()) {
    log_path = makeSyntheticBin(project->project.root_path, true);
  }
  ASSERT_FALSE(log_path.isEmpty());
  LogReference log = ProjectStore::makeLogReference(
      project->project.root_path, log_path, QStringLiteral("取证日志"));
  project->first.logs.append(log);
  project->project.aircraft[0] = project->first;
  ASSERT_TRUE(ProjectStore::saveProject(
      project->project, project->project.root_path, project->error))
      << project->error.toStdString();
  AssistantContext context =
      makeContext(project->project, project->first);
  context.workflow_index = WorkflowCatalog::indexJson(
      WorkflowCatalog::loadAll(context.project_root, project->error));
  ASSERT_TRUE(project->error.isEmpty()) << project->error.toStdString();
  AssistantToolRouter router(context);

  const ToolExecution listed = runRouterTool(
      router, QStringLiteral("evidence-list"), QStringLiteral("list_log_signals"),
      QJsonObject{{QStringLiteral("log_id"), log.id}});
  ASSERT_TRUE(listed.ok) << listed.error.toStdString();
  EXPECT_EQ(
      listed.result.value(QStringLiteral("action")).toString(),
      QStringLiteral("signals"));
  const QJsonArray signal_rows =
      listed.result.value(QStringLiteral("data"))
          .toObject()
          .value(QStringLiteral("signals"))
          .toArray();
  ASSERT_FALSE(signal_rows.isEmpty());
  bool found_rate = false;
  for (const QJsonValue& value : signal_rows) {
    if (value.toObject().value(QStringLiteral("signal_id")).toString() ==
        QStringLiteral("RATE.RDes@-")) {
      found_rate = true;
      EXPECT_GT(value.toObject().value(QStringLiteral("count")).toInt(), 5);
    }
  }
  EXPECT_TRUE(found_rate);
  ASSERT_EQ(router.newEvidenceOutcomes().size(), 1);
  const QString log_sha =
      router.newEvidenceOutcomes().front().response
          .value(QStringLiteral("log"))
          .toObject()
          .value(QStringLiteral("sha256"))
          .toString();
  EXPECT_EQ(log_sha.size(), 64);

  const ToolExecution window = runRouterTool(
      router, QStringLiteral("evidence-window"), QStringLiteral("read_log_window"),
      QJsonObject{
          {QStringLiteral("log_id"), log.id},
          {QStringLiteral("signal_ids"),
           QJsonArray{QStringLiteral("RATE.RDes@-"), QStringLiteral("RATE.R@-")}},
          {QStringLiteral("t0"), 1.0},
          {QStringLiteral("t1"), 4.0},
      });
  ASSERT_TRUE(window.ok) << window.error.toStdString();
  const QJsonObject window_data =
      window.result.value(QStringLiteral("data")).toObject();
  EXPECT_GE(
      window_data.value(QStringLiteral("series")).toArray().size(), 1);
  EXPECT_EQ(
      window_data.value(QStringLiteral("window"))
          .toObject()
          .value(QStringLiteral("requested_t0_s"))
          .toDouble(),
      1.0);

  const ToolExecution analyzed = runRouterTool(
      router, QStringLiteral("evidence-analyze"),
      QStringLiteral("analyze_log_window"),
      QJsonObject{
          {QStringLiteral("log_id"), log.id},
          {QStringLiteral("signal_ids"),
           QJsonArray{QStringLiteral("RATE.RDes@-"),
                      QStringLiteral("RATE.R@-")}},
          {QStringLiteral("t0"), 1.0},
          {QStringLiteral("t1"), 4.0},
          {QStringLiteral("operations"),
           QJsonArray{QJsonObject{
               {QStringLiteral("type"), QStringLiteral("expected_actual")},
               {QStringLiteral("expected_signal_id"),
                QStringLiteral("RATE.RDes@-")},
               {QStringLiteral("actual_signal_id"),
                QStringLiteral("RATE.R@-")},
               {QStringLiteral("tolerance_s"), 0.06},
               {QStringLiteral("angular"), false},
           }}},
      });
  ASSERT_TRUE(analyzed.ok) << analyzed.error.toStdString();
  const QJsonArray operations =
      analyzed.result.value(QStringLiteral("data"))
          .toObject()
          .value(QStringLiteral("evidence"))
          .toObject()
          .value(QStringLiteral("operations"))
          .toArray();
  ASSERT_EQ(operations.size(), 1);
  EXPECT_EQ(
      operations[0].toObject().value(QStringLiteral("status")).toString(),
      QStringLiteral("ok"));
  EXPECT_EQ(
      operations[0].toObject()
          .value(QStringLiteral("alignment"))
          .toString(),
      QStringLiteral("nearest timestamp within tolerance; no interpolation"));

  const ToolExecution workflow = runRouterTool(
      router, QStringLiteral("evidence-workflow"),
      QStringLiteral("run_analysis_workflow"),
      QJsonObject{
          {QStringLiteral("log_id"), log.id},
          {QStringLiteral("workflow_id"),
           QStringLiteral("attitude_rate_tracking")},
      },
      90000);
  ASSERT_TRUE(workflow.ok) << workflow.error.toStdString();
  EXPECT_EQ(
      workflow.result.value(QStringLiteral("cache_state")).toString(),
      QStringLiteral("miss"));
  EXPECT_TRUE(
      workflow.result.value(QStringLiteral("process_executed")).toBool());
  const QJsonObject workflow_result =
      workflow.result.value(QStringLiteral("data"))
          .toObject()
          .value(QStringLiteral("evidence"))
          .toObject();
  EXPECT_EQ(
      workflow_result.value(QStringLiteral("workflow"))
          .toObject()
          .value(QStringLiteral("version"))
          .toString(),
      QStringLiteral("1.0.0"));
  EXPECT_EQ(
      workflow_result.value(QStringLiteral("verdict")).toString(),
      QStringLiteral("待人工复核"));

  const ToolExecution cached = runRouterTool(
      router, QStringLiteral("evidence-workflow-cache"),
      QStringLiteral("run_analysis_workflow"),
      QJsonObject{
          {QStringLiteral("log_id"), log.id},
          {QStringLiteral("workflow_id"),
           QStringLiteral("attitude_rate_tracking")},
      },
      30000);
  ASSERT_TRUE(cached.ok) << cached.error.toStdString();
  EXPECT_EQ(
      cached.result.value(QStringLiteral("cache_state")).toString(),
      QStringLiteral("hit"));
  EXPECT_FALSE(
      cached.result.value(QStringLiteral("process_executed")).toBool());

  const ToolExecution forced = runRouterTool(
      router, QStringLiteral("evidence-workflow-forced"),
      QStringLiteral("run_analysis_workflow"),
      QJsonObject{
          {QStringLiteral("log_id"), log.id},
          {QStringLiteral("workflow_id"),
           QStringLiteral("attitude_rate_tracking")},
          {QStringLiteral("force_refresh"), true},
      },
      90000);
  ASSERT_TRUE(forced.ok) << forced.error.toStdString();
  EXPECT_EQ(
      forced.result.value(QStringLiteral("cache_state")).toString(),
      QStringLiteral("miss"));
  EXPECT_TRUE(
      forced.result.value(QStringLiteral("process_executed")).toBool());
}

TEST(AssistantToolRouter, EvidencePreservesSpikeAngularWrapAndGaps) {
  auto project = createProject();
  const QString log_path =
      makeSyntheticBin(project->project.root_path, true);
  if (log_path.isEmpty()) {
    GTEST_SKIP() << "analysis Python unavailable";
  }
  LogReference log = ProjectStore::makeLogReference(
      project->project.root_path, log_path, QStringLiteral("边界证据"));
  project->first.logs.append(log);
  project->project.aircraft[0] = project->first;
  ASSERT_TRUE(ProjectStore::saveProject(
      project->project, project->project.root_path, project->error));
  AssistantToolRouter router(
      makeContext(project->project, project->first));
  const ToolExecution analyzed = runRouterTool(
      router, QStringLiteral("edge-analysis"),
      QStringLiteral("analyze_log_window"),
      QJsonObject{
          {QStringLiteral("log_id"), log.id},
          {QStringLiteral("signal_ids"),
           QJsonArray{QStringLiteral("RATE.RDes@-"),
                      QStringLiteral("RATE.R@-"),
                      QStringLiteral("ATT.Roll@-"),
                      QStringLiteral("BAT.Volt@-")}},
          {QStringLiteral("t0"), 0.0},
          {QStringLiteral("t1"), 10.0},
          {QStringLiteral("operations"),
           QJsonArray{
               QJsonObject{
                   {QStringLiteral("type"), QStringLiteral("expected_actual")},
                   {QStringLiteral("expected_signal_id"),
                    QStringLiteral("RATE.RDes@-")},
                   {QStringLiteral("actual_signal_id"),
                    QStringLiteral("RATE.R@-")},
                   {QStringLiteral("tolerance_s"), 0.06},
               },
               QJsonObject{
                   {QStringLiteral("type"), QStringLiteral("delta")},
                   {QStringLiteral("signal_id"),
                    QStringLiteral("ATT.Roll@-")},
                   {QStringLiteral("angular"), true},
               },
               QJsonObject{
                   {QStringLiteral("type"), QStringLiteral("extrema")},
                   {QStringLiteral("signal_id"),
                    QStringLiteral("RATE.RDes@-")},
               },
               QJsonObject{
                   {QStringLiteral("type"), QStringLiteral("gaps")},
                   {QStringLiteral("signal_id"),
                    QStringLiteral("BAT.Volt@-")},
               },
           }},
      });
  ASSERT_TRUE(analyzed.ok) << analyzed.error.toStdString();
  const QJsonArray operations =
      analyzed.result.value(QStringLiteral("data"))
          .toObject()
          .value(QStringLiteral("evidence"))
          .toObject()
          .value(QStringLiteral("operations"))
          .toArray();
  ASSERT_EQ(operations.size(), 4);
  EXPECT_GT(
      operations[0].toObject().value(QStringLiteral("max_abs_error")).toDouble(),
      70.0);
  EXPECT_NEAR(
      operations[1].toObject().value(QStringLiteral("delta")).toDouble(),
      2.0, 0.1);
  EXPECT_GE(
      operations[2].toObject().value(QStringLiteral("max")).toDouble(),
      70.0);
  EXPECT_GE(
      operations[3].toObject().value(QStringLiteral("gap_count")).toInt(),
      1);
  EXPECT_EQ(
      operations[3].toObject().value(QStringLiteral("scope")).toString(),
      QStringLiteral("该字段实际采样间隔；不代表整份日志或其他消息完整"));
}

TEST(AssistantToolRouter, WorkflowVersionChangeKeepsOldRunTraceable) {
  auto project = createProject();
  QString log_path = qEnvironmentVariable("PJ_TEST_REAL_BIN");
  if (log_path.isEmpty() || !QFileInfo(log_path).isFile()) {
    log_path = makeSyntheticBin(project->project.root_path, true);
  }
  ASSERT_FALSE(log_path.isEmpty());
  LogReference log = ProjectStore::makeLogReference(
      project->project.root_path, log_path, QStringLiteral("流程版本日志"));
  project->first.logs.append(log);
  project->project.aircraft[0] = project->first;
  ASSERT_TRUE(ProjectStore::saveProject(
      project->project, project->project.root_path, project->error));
  AssistantToolRouter router(
      makeContext(project->project, project->first));
  const ToolExecution first = runRouterTool(
      router, QStringLiteral("workflow-v1"),
      QStringLiteral("run_analysis_workflow"),
      QJsonObject{
          {QStringLiteral("log_id"), log.id},
          {QStringLiteral("workflow_id"),
           QStringLiteral("mode_error_events")},
      },
      90000);
  ASSERT_TRUE(first.ok) << first.error.toStdString();
  ASSERT_EQ(router.newEvidenceOutcomes().size(), 1);
  EvidenceOutcome first_outcome =
      router.newEvidenceOutcomes().front();
  QString first_directory;
  ASSERT_TRUE(LogEvidenceRunner::saveOutcome(
      first_outcome, first_directory, project->error))
      << project->error.toStdString();

  const QString workflow_dir =
      QDir(project->project.root_path).filePath(QStringLiteral("workflows"));
  ASSERT_TRUE(QDir().mkpath(workflow_dir));
  const QJsonObject custom{
      {QStringLiteral("schema_version"), 1},
      {QStringLiteral("id"), QStringLiteral("mode_error_events")},
      {QStringLiteral("version"), QStringLiteral("2.0.0")},
      {QStringLiteral("title"), QStringLiteral("模式事件 v2")},
      {QStringLiteral("applicability"), QJsonArray{}},
      {QStringLiteral("prerequisites"),
       QJsonArray{QStringLiteral("MODE"), QStringLiteral("ERR")}},
      {QStringLiteral("units"), QJsonObject{}},
      {QStringLiteral("steps"),
       QJsonArray{
           QJsonObject{
               {QStringLiteral("id"), QStringLiteral("events")},
               {QStringLiteral("title"), QStringLiteral("事件")},
               {QStringLiteral("type"), QStringLiteral("events")},
               {QStringLiteral("messages"),
                QJsonArray{QStringLiteral("MODE"), QStringLiteral("ERR"),
                           QStringLiteral("EV"), QStringLiteral("MSG")}},
           },
           QJsonObject{
               {QStringLiteral("id"), QStringLiteral("rate_gaps")},
               {QStringLiteral("title"), QStringLiteral("RATE 间隔")},
               {QStringLiteral("type"), QStringLiteral("gaps")},
               {QStringLiteral("signal_id"), QStringLiteral("RATE.RDes@-")},
           },
       }},
      {QStringLiteral("criteria"), QJsonArray{}},
      {QStringLiteral("limitations"), QJsonArray{}},
  };
  {
    QFile file(QDir(workflow_dir).filePath(
        QStringLiteral("mode_error_events.json")));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    ASSERT_GT(
        file.write(QJsonDocument(custom).toJson(QJsonDocument::Indented)), 0);
  }
  AssistantContext updated =
      makeContext(project->project, project->first);
  AssistantToolRouter second_router(updated);
  const ToolExecution second = runRouterTool(
      second_router, QStringLiteral("workflow-v2"),
      QStringLiteral("run_analysis_workflow"),
      QJsonObject{
          {QStringLiteral("log_id"), log.id},
          {QStringLiteral("workflow_id"),
           QStringLiteral("mode_error_events")},
          {QStringLiteral("force_refresh"), true},
      },
      90000);
  ASSERT_TRUE(second.ok) << second.error.toStdString();
  const QJsonObject second_result =
      second.result.value(QStringLiteral("data"))
          .toObject()
          .value(QStringLiteral("evidence"))
          .toObject();
  EXPECT_EQ(
      second_result.value(QStringLiteral("workflow"))
          .toObject()
          .value(QStringLiteral("version"))
          .toString(),
      QStringLiteral("2.0.0"));
  ASSERT_EQ(second_router.newEvidenceOutcomes().size(), 1);
  QString second_directory;
  ASSERT_TRUE(LogEvidenceRunner::saveOutcome(
      second_router.newEvidenceOutcomes().front(), second_directory,
      project->error))
      << project->error.toStdString();
  EXPECT_NE(first_directory, second_directory);
  EXPECT_TRUE(QFile::exists(
      QDir(first_directory).filePath(QStringLiteral("result.json"))));
  EXPECT_TRUE(QFile::exists(
      QDir(second_directory).filePath(QStringLiteral("result.json"))));
  EXPECT_TRUE(first_outcome.response.value(QStringLiteral("result"))
                  .toObject()
                  .value(QStringLiteral("workflow"))
                  .toObject()
                  .value(QStringLiteral("version"))
                  .toString() == QStringLiteral("1.0.0"));
}

TEST(AssistantController, EmptyReplyAndToolLoopLimitAreFailures) {
  auto project = createProject();
  const AssistantContext context =
      makeContext(project->project, project->first);
  ApiSettings settings;

  {
    MockDeepSeekServer server;
    ASSERT_TRUE(server.valid());
    settings.base_url = server.baseUrl();
    settings.timeout_ms = 3000;
    server.enqueue(chatResponse(QString()));
    AssistantController controller(context, settings, QStringLiteral("key"));
    const AssistantResult result = runTurn(controller, QStringLiteral("空回答"));
    EXPECT_FALSE(result.success);
    EXPECT_TRUE(result.error.contains(QStringLiteral("空回答")));
  }
  {
    MockDeepSeekServer server;
    ASSERT_TRUE(server.valid());
    settings.base_url = server.baseUrl();
    settings.max_tool_rounds = 2;
    const QJsonObject call_response = chatResponse(
        QString(), {}, QJsonArray{toolCall(
                          QStringLiteral("call-1"),
                          QStringLiteral("unknown_tool"), QJsonObject{})});
    server.enqueue(call_response);
    server.enqueue(call_response);
    AssistantController controller(context, settings, QStringLiteral("key"));
    const AssistantResult result = runTurn(controller, QStringLiteral("循环"));
    EXPECT_FALSE(result.success);
    EXPECT_TRUE(result.error.contains(QStringLiteral("循环达到上限")));
    EXPECT_TRUE(result.error.contains(QStringLiteral("API 设置")));
    EXPECT_EQ(server.requestBodies().size(), 2);
  }
}

TEST(AssistantController, ConfigurableToolRoundsAllowLongerToolLoops) {
  auto project = createProject();
  MockDeepSeekServer server;
  ASSERT_TRUE(server.valid());
  server.enqueue(chatResponse(
      QString(), {},
      QJsonArray{toolCall(
          QStringLiteral("round-1"), QStringLiteral("read_aircraft_context"),
          QJsonObject{})}));
  server.enqueue(chatResponse(
      QString(), {},
      QJsonArray{toolCall(
          QStringLiteral("round-2"), QStringLiteral("read_aircraft_context"),
          QJsonObject{})}));
  server.enqueue(chatResponse(QStringLiteral("第三轮完成 [S1]")));
  ApiSettings settings;
  settings.base_url = server.baseUrl();
  settings.timeout_ms = 3000;
  settings.max_tool_rounds = 3;
  AssistantController controller(
      makeContext(project->project, project->first), settings,
      QStringLiteral("key"));
  const AssistantResult result =
      runTurn(controller, QStringLiteral("执行需要三轮的资料检索"));
  EXPECT_TRUE(result.success) << result.error.toStdString();
  EXPECT_EQ(result.rounds, 3);
  EXPECT_EQ(result.tool_calls.size(), 2);
  EXPECT_EQ(server.requestBodies().size(), 3);
}

TEST(AssistantController, MissingKeyAndLengthTruncationAreExplicit) {
  auto project = createProject();
  AssistantContext context = makeContext(project->project, project->first);

  {
    ApiSettings settings;
    AssistantController controller(context, settings, QString());
    std::optional<AssistantResult> result;
    QObject::connect(
        &controller, &AssistantController::completed,
        [&result](AssistantResult value) { result = std::move(value); });
    EXPECT_FALSE(controller.startTurn(QStringLiteral("没有 Key")));
    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->success);
    EXPECT_TRUE(result->error.contains(QStringLiteral("API Key")));
  }
  {
    MockDeepSeekServer server;
    ASSERT_TRUE(server.valid());
    server.enqueue(chatResponse(
        QStringLiteral("部分回答"), QString(), QJsonArray{},
        QStringLiteral("length")));
    ApiSettings settings;
    settings.base_url = server.baseUrl();
    settings.timeout_ms = 3000;
    AssistantController controller(
        context, settings, QStringLiteral("test-key"));
    const AssistantResult result =
        runTurn(controller, QStringLiteral("测试截断"));
    EXPECT_TRUE(result.success);
    EXPECT_TRUE(result.truncated);
    EXPECT_TRUE(result.content.contains(QStringLiteral("输出被截断")));
  }
}

TEST(AssistantController, CancelAndTimeoutAreDistinct) {
  auto project = createProject();
  const AssistantContext context =
      makeContext(project->project, project->first);

  {
    MockDeepSeekServer server;
    ASSERT_TRUE(server.valid());
    server.enqueue(chatResponse(QStringLiteral("late")), 200, 1000);
    ApiSettings settings;
    settings.base_url = server.baseUrl();
    settings.timeout_ms = 5000;
    AssistantController controller(context, settings, QStringLiteral("key"));
    std::optional<AssistantResult> result;
    QObject::connect(
        &controller, &AssistantController::completed,
        [&result](AssistantResult value) { result = std::move(value); });
    ASSERT_TRUE(controller.startTurn(QStringLiteral("测试取消")));
    QTimer::singleShot(100, &controller, &AssistantController::cancel);
    ASSERT_TRUE(waitUntil([&]() { return result.has_value(); }, 5000));
    EXPECT_TRUE(result->cancelled);
  }
  {
    MockDeepSeekServer server;
    ASSERT_TRUE(server.valid());
    server.enqueue(chatResponse(QStringLiteral("late")), 200, 1000);
    ApiSettings settings;
    settings.base_url = server.baseUrl();
    settings.timeout_ms = 100;
    AssistantController controller(context, settings, QStringLiteral("key"));
    const AssistantResult result = runTurn(controller, QStringLiteral("测试超时"));
    EXPECT_FALSE(result.success);
    EXPECT_FALSE(result.cancelled);
    EXPECT_TRUE(result.error.contains(QStringLiteral("超时")));
  }
}

TEST(AssistantController, UsesRealV02AnalysisAndReusesSavedReport) {
  auto project = createProject();
  const QString log_path = makeSyntheticBin(project->project.root_path);
  if (log_path.isEmpty()) {
    GTEST_SKIP() << "analysis Python or synthetic BIN generator unavailable";
  }
  LogReference log = ProjectStore::makeLogReference(
      project->project.root_path, log_path, QStringLiteral("合成 FFT 日志"));
  project->first.logs.append(log);
  project->project.aircraft[0] = project->first;
  ASSERT_TRUE(ProjectStore::saveProject(
      project->project, project->project.root_path, project->error))
      << project->error.toStdString();

  MockDeepSeekServer server;
  ASSERT_TRUE(server.valid());
  server.enqueue(chatResponse(
      QString(), {},
      QJsonArray{toolCall(
          QStringLiteral("call-fft"), QStringLiteral("run_fft"),
          QJsonObject{{QStringLiteral("log_id"), log.id}})}));
  server.enqueue(chatResponse(QStringLiteral("FFT 分析完成 [S1]")));

  ApiSettings settings;
  settings.base_url = server.baseUrl();
  settings.timeout_ms = 5000;
  settings.max_tool_rounds = 4;
  AssistantController controller(
      makeContext(project->project, project->first), settings,
      QStringLiteral("test-key"));
  const AssistantResult result =
      runTurn(controller, QStringLiteral("执行真实 FFT"), 60000);
  ASSERT_TRUE(result.success) << result.error.toStdString();
  ASSERT_EQ(result.tool_calls.size(), 1);
  EXPECT_TRUE(result.tool_calls[0].ok) << result.tool_calls[0].error.toStdString();
  EXPECT_FALSE(
      result.tool_calls[0].result
          .value(QStringLiteral("reused_existing_report"))
          .toBool());
  ASSERT_EQ(result.new_analysis_outcomes.size(), 1);
  EXPECT_EQ(result.sources.first().type, QStringLiteral("analysis_run"));
  {
    QString before_save;
    ASSERT_TRUE(ProjectStore::loadAircraftDocument(
        project->project, project->first, before_save, project->error))
        << project->error.toStdString();
    EXPECT_FALSE(before_save.contains(
        QStringLiteral("assistant-test-record")));
  }

  AssistantDraftRecord draft;
  draft.record_id = QStringLiteral("assistant-test-record");
  draft.context = controller.context();
  draft.result = result;
  draft.settings = settings;
  draft.user_prompt = controller.currentUserPrompt();
  draft.draft_markdown = controller.draftMarkdown(result);
  draft.created_at = QDateTime::currentDateTimeUtc();
  QString output_directory;
  QString error;
  ASSERT_TRUE(saveAssistantRecord(draft, output_directory, error))
      << error.toStdString();
  EXPECT_TRUE(QFile::exists(
      QDir(output_directory).filePath(QStringLiteral("report.md"))));
  EXPECT_TRUE(QFile::exists(
      QDir(output_directory).filePath(QStringLiteral("sources.json"))));
  EXPECT_TRUE(QFile::exists(
      QDir(output_directory).filePath(QStringLiteral("tool_calls.json"))));

  const ProjectLoadResult loaded =
      ProjectStore::loadProject(project->project.root_path);
  ASSERT_TRUE(loaded.project);
  const AssistantContext refreshed =
      makeContext(*loaded.project, loaded.project->aircraft[0]);
  EXPECT_TRUE(
      refreshed.document_text.contains(
          QStringLiteral("../assistant/assistant-test-record/report.md")));
  EXPECT_TRUE(
      refreshed.document_text.contains(
          QStringLiteral("../analysis/%1/report.md")
              .arg(result.new_analysis_outcomes.front().context.run_id)));

  AssistantToolRouter report_router(refreshed);
  std::optional<ToolExecution> report_execution;
  QObject::connect(
      &report_router, &AssistantToolRouter::executionFinished,
      [&report_execution](ToolExecution value) {
        report_execution = std::move(value);
      });
  report_router.executeRaw(
      QStringLiteral("call-report"), QStringLiteral("read_analysis_report"),
      QString::fromUtf8(
          QJsonDocument(QJsonObject{
                            {QStringLiteral("run_id"),
                             result.new_analysis_outcomes.front().context.run_id}})
              .toJson(QJsonDocument::Compact)));
  ASSERT_TRUE(waitUntil([&]() { return report_execution.has_value(); }));
  EXPECT_TRUE(report_execution->ok);
  EXPECT_TRUE(report_execution->result
                  .value(QStringLiteral("report"))
                  .toString()
                  .contains(QStringLiteral("FFT")));
  report_execution.reset();
  report_router.executeRaw(
      QStringLiteral("call-ai-report"),
      QStringLiteral("read_analysis_report"),
      QString::fromUtf8(
          QJsonDocument(QJsonObject{
                            {QStringLiteral("run_id"), draft.record_id}})
              .toJson(QJsonDocument::Compact)));
  ASSERT_TRUE(waitUntil([&]() { return report_execution.has_value(); }));
  EXPECT_TRUE(report_execution->ok);
  EXPECT_TRUE(report_execution->result
                  .value(QStringLiteral("report"))
                  .toString()
                  .contains(QStringLiteral("AI 辅助分析")));

  MockDeepSeekServer reuse_server;
  ASSERT_TRUE(reuse_server.valid());
  reuse_server.enqueue(chatResponse(
      QString(), {},
      QJsonArray{toolCall(
          QStringLiteral("call-reuse"), QStringLiteral("run_fft"),
          QJsonObject{{QStringLiteral("log_id"), log.id}})}));
  reuse_server.enqueue(chatResponse(QStringLiteral("复用已有报告 [S1]")));
  settings.base_url = reuse_server.baseUrl();
  AssistantController reuse_controller(
      refreshed, settings, QStringLiteral("test-key"));
  const AssistantResult reused =
      runTurn(reuse_controller, QStringLiteral("优先读取已有 FFT"), 30000);
  ASSERT_TRUE(reused.success) << reused.error.toStdString();
  ASSERT_EQ(reused.tool_calls.size(), 1);
  EXPECT_TRUE(reused.tool_calls[0].ok);
  EXPECT_TRUE(
      reused.tool_calls[0].result
          .value(QStringLiteral("reused_existing_report"))
          .toBool());
  EXPECT_TRUE(reused.new_analysis_outcomes.isEmpty());

  MockDeepSeekServer forced_server;
  ASSERT_TRUE(forced_server.valid());
  forced_server.enqueue(chatResponse(
      QString(), {},
      QJsonArray{toolCall(
          QStringLiteral("call-forced"), QStringLiteral("run_fft"),
          QJsonObject{
              {QStringLiteral("log_id"), log.id},
              {QStringLiteral("force_refresh"), true},
          })}));
  forced_server.enqueue(chatResponse(QStringLiteral("强制重算完成 [S1]")));
  settings.base_url = forced_server.baseUrl();
  AssistantController forced_controller(
      refreshed, settings, QStringLiteral("test-key"));
  const AssistantResult forced =
      runTurn(forced_controller, QStringLiteral("强制重新计算 FFT"), 60000);
  ASSERT_TRUE(forced.success) << forced.error.toStdString();
  ASSERT_EQ(forced.tool_calls.size(), 1);
  EXPECT_EQ(
      forced.tool_calls[0].result.value(QStringLiteral("cache_state")).toString(),
      QStringLiteral("forced"));
  EXPECT_TRUE(
      forced.tool_calls[0].result.value(QStringLiteral("process_executed")).toBool());
  EXPECT_EQ(forced.new_analysis_outcomes.size(), 1);
  EXPECT_TRUE(std::any_of(
      forced.execution_events.begin(), forced.execution_events.end(),
      [](const ExecutionEvent& event) {
        return event.cache_state == QStringLiteral("forced") &&
               event.process_executed;
      }));

  const QString old_run_id =
      result.new_analysis_outcomes.front().context.run_id;
  const QString old_result_path =
      QDir(project->project.root_path)
          .filePath(QStringLiteral("analysis/%1/result.json").arg(old_run_id));
  QFile old_result_file(old_result_path);
  ASSERT_TRUE(old_result_file.open(QIODevice::ReadOnly));
  const QByteArray old_result_bytes = old_result_file.readAll();
  old_result_file.close();
  QJsonObject old_result_json =
      QJsonDocument::fromJson(old_result_bytes).object();
  old_result_json.insert(QStringLiteral("analysis_semantics_version"), 1);
  ASSERT_TRUE(old_result_file.open(QIODevice::WriteOnly | QIODevice::Truncate));
  ASSERT_TRUE(old_result_file.write(
      QJsonDocument(old_result_json).toJson(QJsonDocument::Indented)));
  old_result_file.close();

  MockDeepSeekServer invalid_cache_server;
  ASSERT_TRUE(invalid_cache_server.valid());
  invalid_cache_server.enqueue(chatResponse(
      QString(), {},
      QJsonArray{toolCall(
          QStringLiteral("call-invalidated"), QStringLiteral("run_fft"),
          QJsonObject{{QStringLiteral("log_id"), log.id}})}));
  invalid_cache_server.enqueue(chatResponse(
      QStringLiteral("旧缓存失效后重新计算 [S1]")));
  settings.base_url = invalid_cache_server.baseUrl();
  AssistantController invalid_cache_controller(
      refreshed, settings, QStringLiteral("test-key"));
  const AssistantResult invalidated = runTurn(
      invalid_cache_controller, QStringLiteral("使用默认缓存策略"), 60000);
  ASSERT_TRUE(invalidated.success) << invalidated.error.toStdString();
  ASSERT_EQ(invalidated.tool_calls.size(), 1);
  EXPECT_EQ(
      invalidated.tool_calls[0].result
          .value(QStringLiteral("cache_state"))
          .toString(),
      QStringLiteral("miss"));
  EXPECT_TRUE(
      invalidated.tool_calls[0].result
          .value(QStringLiteral("process_executed"))
          .toBool());
  ASSERT_EQ(invalidated.new_analysis_outcomes.size(), 1);
  EXPECT_NE(
      invalidated.new_analysis_outcomes.front().context.run_id,
      old_run_id);

  ASSERT_TRUE(old_result_file.open(QIODevice::WriteOnly | QIODevice::Truncate));
  ASSERT_TRUE(old_result_file.write(old_result_bytes));
  old_result_file.close();
}

TEST(AssistantController, UsesRealV02LogQualityTool) {
  auto project = createProject();
  const QString log_path = makeSyntheticBin(project->project.root_path);
  if (log_path.isEmpty()) {
    GTEST_SKIP() << "analysis Python unavailable";
  }
  LogReference log = ProjectStore::makeLogReference(
      project->project.root_path, log_path,
      QStringLiteral("合成质量日志"));
  project->first.logs.append(log);
  project->project.aircraft[0] = project->first;
  ASSERT_TRUE(ProjectStore::saveProject(
      project->project, project->project.root_path, project->error))
      << project->error.toStdString();

  MockDeepSeekServer server;
  ASSERT_TRUE(server.valid());
  server.enqueue(chatResponse(
      QString(), {},
      QJsonArray{toolCall(
          QStringLiteral("call-quality"), QStringLiteral("run_log_quality"),
          QJsonObject{{QStringLiteral("log_id"), log.id}})}));
  server.enqueue(chatResponse(QStringLiteral("质量分析 [S1]")));
  ApiSettings settings;
  settings.base_url = server.baseUrl();
  settings.timeout_ms = 5000;
  settings.max_tool_rounds = 4;
  AssistantController controller(
      makeContext(project->project, project->first), settings,
      QStringLiteral("test-key"));
  const AssistantResult result =
      runTurn(controller, QStringLiteral("执行质量检查"), 60000);
  ASSERT_TRUE(result.success) << result.error.toStdString();
  ASSERT_EQ(result.tool_calls.size(), 1);
  EXPECT_TRUE(result.tool_calls[0].ok) << result.tool_calls[0].error.toStdString();
  EXPECT_EQ(
      result.tool_calls[0].result.value(QStringLiteral("action")).toString(),
      QStringLiteral("quality"));
  ASSERT_EQ(result.new_analysis_outcomes.size(), 1);
  EXPECT_EQ(
      result.new_analysis_outcomes.front().context.action,
      AnalysisAction::kQuality);
  const QJsonObject quality_response =
      result.new_analysis_outcomes.front().response;
  EXPECT_EQ(
      quality_response.value(QStringLiteral("analysis_semantics_version")).toInt(),
      2);
  const QJsonObject quality_result =
      quality_response.value(QStringLiteral("result")).toObject();
  EXPECT_EQ(
      quality_result.value(QStringLiteral("statistics_semantics_version")).toInt(),
      2);
  const QJsonArray completeness =
      quality_result.value(QStringLiteral("data_completeness")).toArray();
  bool checked_mag = false;
  bool checked_motor = false;
  for (const QJsonValue& value : completeness) {
    const QJsonObject item = value.toObject();
    const QString name = item.value(QStringLiteral("name")).toString();
    if (name == QStringLiteral("Magnetometer")) {
      checked_mag = true;
      EXPECT_TRUE(item.value(QStringLiteral("samples")).isNull());
      EXPECT_EQ(
          item.value(QStringLiteral("status")).toString(),
          QStringLiteral("unknown"));
      EXPECT_EQ(
          item.value(QStringLiteral("mapping_state")).toString(),
          QStringLiteral("unknown"));
      EXPECT_FALSE(item.value(QStringLiteral("absence_proven")).toBool(true));
    } else if (name == QStringLiteral("Motor")) {
      checked_motor = true;
      EXPECT_TRUE(item.value(QStringLiteral("samples")).isNull());
      EXPECT_EQ(
          item.value(QStringLiteral("status")).toString(),
          QStringLiteral("unknown"));
      EXPECT_EQ(
          item.value(QStringLiteral("mapping_state")).toString(),
          QStringLiteral("unknown"));
      EXPECT_FALSE(item.value(QStringLiteral("absence_proven")).toBool(true));
    }
  }
  EXPECT_TRUE(checked_mag);
  EXPECT_TRUE(checked_motor);
  const QString quality_report =
      analysisReportMarkdown(result.new_analysis_outcomes.front());
  EXPECT_TRUE(quality_report.contains(QStringLiteral("映射数据可用性")));
  EXPECT_TRUE(quality_report.contains(QStringLiteral("未知")));
  EXPECT_TRUE(quality_report.contains(QStringLiteral("RATE/PID")));
  EXPECT_TRUE(
      quality_report.contains(QStringLiteral("不代表整份日志完整")));
}

TEST(AssistantController, ToolLoopReadsRealSignalsAndPersistsConfirmedEvidence) {
  auto project = createProject();
  const QString log_path =
      makeSyntheticBin(project->project.root_path, true);
  if (log_path.isEmpty()) {
    GTEST_SKIP() << "analysis Python unavailable";
  }
  LogReference log = ProjectStore::makeLogReference(
      project->project.root_path, log_path, QStringLiteral("自然语言取证日志"));
  project->first.logs.append(log);
  project->project.aircraft[0] = project->first;
  ASSERT_TRUE(ProjectStore::saveProject(
      project->project, project->project.root_path, project->error));

  MockDeepSeekServer server;
  ASSERT_TRUE(server.valid());
  server.enqueue(chatResponse(
      QString(), {},
      QJsonArray{toolCall(
          QStringLiteral("call-signals"), QStringLiteral("list_log_signals"),
          QJsonObject{{QStringLiteral("log_id"), log.id}})}));
  server.enqueue(chatResponse(
      QStringLiteral("已读取真实字段索引 [S1]")));
  ApiSettings settings;
  settings.base_url = server.baseUrl();
  settings.timeout_ms = 5000;
  AssistantController controller(
      makeContext(project->project, project->first), settings,
      QStringLiteral("test-key"));
  const AssistantResult result =
      runTurn(controller, QStringLiteral("这架飞机的日志实际有哪些字段？"), 60000);
  ASSERT_TRUE(result.success) << result.error.toStdString();
  ASSERT_EQ(result.tool_calls.size(), 1);
  EXPECT_TRUE(result.tool_calls[0].ok);
  EXPECT_EQ(
      result.tool_calls[0].result.value(QStringLiteral("action")).toString(),
      QStringLiteral("signals"));
  ASSERT_EQ(result.new_evidence_outcomes.size(), 1);
  EXPECT_FALSE(result.sources.isEmpty());
  ASSERT_FALSE(server.requestBodies().isEmpty());
  const QJsonObject first_request =
      QJsonDocument::fromJson(server.requestBodies().front()).object();
  EXPECT_EQ(first_request.value(QStringLiteral("tools")).toArray().size(), 9);
  QStringList tool_names;
  for (const QJsonValue& value :
       first_request.value(QStringLiteral("tools")).toArray()) {
    tool_names.append(
        value.toObject().value(QStringLiteral("function"))
            .toObject()
            .value(QStringLiteral("name"))
            .toString());
  }
  EXPECT_TRUE(tool_names.contains(QStringLiteral("read_log_window")));
  EXPECT_TRUE(tool_names.contains(QStringLiteral("show_log_window")));
  EXPECT_TRUE(tool_names.contains(QStringLiteral("run_analysis_workflow")));

  AssistantDraftRecord draft;
  draft.record_id = QStringLiteral("assistant-v06-evidence");
  draft.context = controller.context();
  draft.result = result;
  draft.settings = settings;
  draft.user_prompt = controller.currentUserPrompt();
  draft.draft_markdown = controller.draftMarkdown(result);
  draft.created_at = QDateTime::currentDateTimeUtc();
  QString output_directory;
  ASSERT_TRUE(saveAssistantRecord(
      draft, output_directory, project->error))
      << project->error.toStdString();
  ProjectLoadResult reopened =
      ProjectStore::loadProject(project->project.root_path);
  ASSERT_TRUE(reopened.project.has_value()) << reopened.error.toStdString();
  ASSERT_EQ(reopened.project->aircraft[0].evidence.size(), 1);
  EXPECT_EQ(
      reopened.project->aircraft[0].evidence[0].review_status.toStdString(),
      "待复核");
  EXPECT_TRUE(QFile::exists(
      QDir(output_directory).filePath(QStringLiteral("report.md"))));
  EXPECT_TRUE(QFile::exists(
      QDir(reopened.project->root_path)
          .filePath(QStringLiteral("evidence/%1/result.json")
                        .arg(reopened.project->aircraft[0].evidence[0].run_id))));
  QString document;
  ASSERT_TRUE(ProjectStore::loadAircraftDocument(
      *reopened.project, reopened.project->aircraft[0], document,
      project->error));
  EXPECT_TRUE(document.contains(QStringLiteral("../evidence/")));
  EXPECT_TRUE(document.contains(QStringLiteral("AI 辅助分析，待人工复核")));
}

TEST(AssistantController, UsesConfiguredRealBinThroughAssistantTool) {
  const QString real_bin = qEnvironmentVariable("PJ_TEST_REAL_BIN");
  if (real_bin.isEmpty() || !QFileInfo(real_bin).isFile()) {
    GTEST_SKIP() << "Set PJ_TEST_REAL_BIN to run the real BIN assistant tool test";
  }
  auto project = createProject();
  LogReference log = ProjectStore::makeLogReference(
      project->project.root_path, real_bin, QStringLiteral("真实 BIN"));
  project->first.logs.append(log);
  project->project.aircraft[0] = project->first;
  ASSERT_TRUE(ProjectStore::saveProject(
      project->project, project->project.root_path, project->error))
      << project->error.toStdString();

  MockDeepSeekServer server;
  ASSERT_TRUE(server.valid());
  server.enqueue(chatResponse(
      QString(), {},
      QJsonArray{toolCall(
          QStringLiteral("call-real-quality"),
          QStringLiteral("run_log_quality"),
          QJsonObject{{QStringLiteral("log_id"), log.id}})}));
  server.enqueue(chatResponse(QStringLiteral("真实 BIN 质量结果 [S1]")));
  ApiSettings settings;
  settings.base_url = server.baseUrl();
  settings.timeout_ms = 5000;
  settings.max_tool_rounds = 4;
  AssistantController controller(
      makeContext(project->project, project->first), settings,
      QStringLiteral("test-key"));
  const AssistantResult result =
      runTurn(controller, QStringLiteral("分析真实 BIN 质量"), 60000);
  ASSERT_TRUE(result.success) << result.error.toStdString();
  ASSERT_EQ(result.tool_calls.size(), 1);
  EXPECT_TRUE(result.tool_calls[0].ok) << result.tool_calls[0].error.toStdString();
  EXPECT_EQ(
      result.tool_calls[0].result.value(QStringLiteral("platform")).toString(),
      QStringLiteral("ardupilot"));
  ASSERT_EQ(result.new_analysis_outcomes.size(), 1);
  EXPECT_EQ(
      result.new_analysis_outcomes.front().context.action,
      AnalysisAction::kQuality);
  const QJsonObject real_result =
      result.new_analysis_outcomes.front()
          .response.value(QStringLiteral("result"))
          .toObject();
  for (const QJsonValue& value :
       real_result.value(QStringLiteral("data_completeness")).toArray()) {
    const QJsonObject item = value.toObject();
    const QString name = item.value(QStringLiteral("name")).toString();
    if ((name == QStringLiteral("Magnetometer") ||
         name == QStringLiteral("Motor")) &&
        item.value(QStringLiteral("status")).toString() ==
            QStringLiteral("observed")) {
      EXPECT_GT(item.value(QStringLiteral("samples")).toInteger(), 1);
    }
  }
}

TEST(AssistantRecord, SavesMetadataLinkAndNoApiKey) {
  auto project = createProject();
  AssistantDraftRecord draft;
  draft.record_id = QStringLiteral("assistant-record-test");
  draft.context = makeContext(project->project, project->first);
  draft.context.session_id = QStringLiteral("session-test");
  draft.result.success = true;
  draft.result.message_id = QStringLiteral("message-test");
  draft.result.started_at = QDateTime::currentDateTimeUtc().addSecs(-2);
  draft.result.content = QStringLiteral("资料事实 [S1]");
  draft.result.model = QStringLiteral("deepseek-chat");
  draft.result.finish_reason = QStringLiteral("stop");
  draft.result.completed_at = QDateTime::currentDateTimeUtc();
  draft.result.sources = {
      SourceRecord{
          QStringLiteral("S1"), QStringLiteral("aircraft_document"),
          QStringLiteral("档案"), QStringLiteral("aircraft/first.md#section-1"),
          QStringLiteral("限量档案片段"), {}, false, {}}};
  ExecutionEvent event;
  event.event_id = QStringLiteral("event-test");
  event.category = QStringLiteral("tool");
  event.summary = QStringLiteral("读取档案");
  event.status = QStringLiteral("success");
  event.timestamp = draft.result.started_at;
  draft.result.execution_events = {event};
  draft.settings.base_url = QUrl(QStringLiteral("https://api.deepseek.com"));
  draft.settings.model = QStringLiteral("deepseek-chat");
  draft.user_prompt = QStringLiteral("测试保存");
  draft.draft_markdown = QStringLiteral(
      "# AI 辅助分析，待人工复核\n\n资料事实 [S1]\n");
  draft.created_at = QDateTime::currentDateTimeUtc();

  QString output_directory;
  QString error;
  ASSERT_TRUE(saveAssistantRecord(draft, output_directory, error))
      << error.toStdString();
  const QStringList names{
      QStringLiteral("request.json"),
      QStringLiteral("response.json"),
      QStringLiteral("sources.json"),
      QStringLiteral("tool_calls.json"),
      QStringLiteral("execution_events.json"),
      QStringLiteral("report.md"),
  };
  for (const QString& name : names) {
    QFile file(QDir(output_directory).filePath(name));
    ASSERT_TRUE(file.open(QIODevice::ReadOnly)) << name.toStdString();
    const QByteArray bytes = file.readAll();
    EXPECT_FALSE(bytes.contains("sk-test-do-not-leak"));
  }
  QString document;
  ASSERT_TRUE(ProjectStore::loadAircraftDocument(
      project->project, project->first, document, error))
      << error.toStdString();
  EXPECT_TRUE(document.contains(
      QStringLiteral("../assistant/assistant-record-test/report.md")));
  EXPECT_TRUE(document.contains(QStringLiteral("message-test")));
  EXPECT_TRUE(document.contains(QStringLiteral("AI 辅助分析，待人工复核")));
  EXPECT_FALSE(document.contains(QStringLiteral("sk-test-do-not-leak")));

  AssistantDraftRecord conflicting = draft;
  conflicting.draft_markdown += QStringLiteral("\n冲突内容\n");
  QString conflicting_output;
  EXPECT_FALSE(saveAssistantRecord(
      conflicting, conflicting_output, error));
  EXPECT_TRUE(error.contains(QStringLiteral("拒绝覆盖")));
}

TEST(AssistantSourceStatus, DistinguishesValidExpiredAndUnknownSources) {
  QTemporaryDir temporary;
  ASSERT_TRUE(temporary.isValid());
  const QString relative = QStringLiteral("aircraft/source.md");
  const QString absolute = QDir(temporary.path()).filePath(relative);
  ASSERT_TRUE(QDir().mkpath(QFileInfo(absolute).absolutePath()));
  QFile file(absolute);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  ASSERT_TRUE(file.write("content-v1"));
  file.close();

  SourceRecord source;
  source.locator = relative + QStringLiteral("#section-1");
  source.content_version = QString::fromLatin1(
      QCryptographicHash::hash("content-v1", QCryptographicHash::Sha256).toHex());
  QString detail;
  EXPECT_EQ(
      sourceValidity(temporary.path(), source, detail),
      SourceValidity::kValid);

  ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
  ASSERT_TRUE(file.write("content-v2"));
  file.close();
  EXPECT_EQ(
      sourceValidity(temporary.path(), source, detail),
      SourceValidity::kExpired);

  source.content_version.clear();
  EXPECT_EQ(
      sourceValidity(temporary.path(), source, detail),
      SourceValidity::kUnknown);
}

}  // namespace
}  // namespace aircraft_knowledge::ai
