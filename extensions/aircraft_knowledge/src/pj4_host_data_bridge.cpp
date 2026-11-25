// SPDX-License-Identifier: MPL-2.0

#include "pj4_host_data_bridge.h"

#include <QMetaObject>
#include <QDir>
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QHostAddress>
#include <QObject>

namespace aircraft_knowledge {
namespace {

QJsonObject unavailable(const QString& message) {
  return QJsonObject{
      {"ok", false},
      {"backend", "pj4_datastore"},
      {"error",
       QJsonObject{
           {"code", "pj4_host_unavailable"},
           {"message", message},
       }},
  };
}

QJsonObject mcpFailure(const QString& code, const QString& message) {
  return QJsonObject{{"ok", false}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

QJsonObject nativeMcpCall(const QString& name, const QJsonObject& arguments) {
  const QString root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  const QDir directory(QDir(root).filePath(QStringLiteral("mcp-instances")));
  const QString discovery = directory.filePath(QStringLiteral("%1.json").arg(QCoreApplication::applicationPid()));
  QFile file(discovery);
  if (!file.open(QIODevice::ReadOnly)) {
    return mcpFailure(QStringLiteral("pj4_mcp_unavailable"),
                      QStringLiteral("PJ4 MCP discovery file is unavailable"));
  }
  QJsonParseError parse_error;
  const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parse_error);
  if (!document.isObject()) {
    return mcpFailure(QStringLiteral("pj4_mcp_unavailable"), parse_error.errorString());
  }
  const QJsonObject instance = document.object();
  const quint16 port = static_cast<quint16>(instance.value(QStringLiteral("port")).toInt());
  const QString token = instance.value(QStringLiteral("token")).toString();
  if (port == 0 || token.isEmpty()) {
    return mcpFailure(QStringLiteral("pj4_mcp_unavailable"),
                      QStringLiteral("PJ4 MCP discovery record is incomplete"));
  }
  QTcpSocket socket;
  socket.connectToHost(QHostAddress::LocalHost, port);
  if (!socket.waitForConnected(1500)) {
    return mcpFailure(QStringLiteral("pj4_mcp_unavailable"), socket.errorString());
  }
  static qint64 request_id = 1;
  const QJsonObject request{
      {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
      {QStringLiteral("id"), request_id++},
      {QStringLiteral("method"), QStringLiteral("tools/call")},
      {QStringLiteral("params"), QJsonObject{{QStringLiteral("name"), name},
                                              {QStringLiteral("arguments"), arguments}}},
  };
  const QByteArray body = QJsonDocument(request).toJson(QJsonDocument::Compact);
  const QByteArray http = "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                          "Content-Type: application/json\r\nAccept: application/json\r\n"
                          "Authorization: Bearer " + token.toUtf8() + "\r\n"
                          "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                          "Connection: close\r\n\r\n" + body;
  socket.write(http);
  if (!socket.waitForBytesWritten(1500)) {
    return mcpFailure(QStringLiteral("pj4_mcp_failed"), socket.errorString());
  }
  QByteArray response;
  while (socket.waitForReadyRead(1500)) {
    response += socket.readAll();
  }
  const int separator = response.indexOf("\r\n\r\n");
  if (separator < 0) {
    return mcpFailure(QStringLiteral("pj4_mcp_failed"),
                      QStringLiteral("PJ4 MCP returned an invalid HTTP response"));
  }
  const QJsonDocument rpc = QJsonDocument::fromJson(response.mid(separator + 4), &parse_error);
  if (!rpc.isObject()) {
    return mcpFailure(QStringLiteral("pj4_mcp_failed"), parse_error.errorString());
  }
  const QJsonObject result = rpc.object().value(QStringLiteral("result")).toObject();
  const QJsonArray content = result.value(QStringLiteral("content")).toArray();
  for (const QJsonValue& value : content) {
    const QJsonObject block = value.toObject();
    if (block.value(QStringLiteral("type")).toString() == QStringLiteral("text")) {
      QJsonParseError inner_error;
      const QJsonDocument inner = QJsonDocument::fromJson(block.value(QStringLiteral("text")).toString().toUtf8(), &inner_error);
      if (inner.isObject()) {
        return inner.object();
      }
    }
  }
  return result.isEmpty() ? rpc.object() : result;
}

}  // namespace

Pj4HostDataBridge::Pj4HostDataBridge(QObject* host) : host_(host) {}

bool Pj4HostDataBridge::hasMethod(const char* signature) const {
  return host_ != nullptr &&
         host_->metaObject()->indexOfMethod(signature) >= 0;
}

bool Pj4HostDataBridge::available() const {
  return hasMethod("pj4DatasetSources()") &&
         hasMethod(
             "pj4ReadWindowData(qint64,QString,double,double,int)");
}

QString Pj4HostDataBridge::description() const {
  if (!available()) {
    return QStringLiteral(
        "PJ4 datastore bridge unavailable: CustomWidgetDockWidget read-only "
        "methods are not bound");
  }
  return QStringLiteral(
      "pj4_datastore via CustomWidgetDockWidget SessionManager + "
      "CatalogModel + DataReader");
}

QJsonObject Pj4HostDataBridge::catalog() const {
  if (!available()) {
    return unavailable(description());
  }
  QJsonObject result;
  const bool invoked = QMetaObject::invokeMethod(
      host_, "pj4DatasetSources", Qt::DirectConnection,
      Q_RETURN_ARG(QJsonObject, result));
  return invoked ? result : unavailable(QStringLiteral("宿主目录调用失败"));
}

QJsonObject Pj4HostDataBridge::readWindow(
    qint64 dataset_id, const QString& field_key, double t0_s, double t1_s,
    int max_points) const {
  if (!available()) {
    return unavailable(description());
  }
  QJsonObject result;
  const bool invoked = QMetaObject::invokeMethod(
      host_, "pj4ReadWindowData", Qt::DirectConnection,
      Q_RETURN_ARG(QJsonObject, result), Q_ARG(qint64, dataset_id),
      Q_ARG(QString, field_key), Q_ARG(double, t0_s), Q_ARG(double, t1_s),
      Q_ARG(int, max_points));
  return invoked ? result
                 : unavailable(QStringLiteral("宿主窗口读取调用失败"));
}

QJsonObject Pj4HostDataBridge::requestSourceLoad(
    const QString& source_path) const {
  if (!hasMethod("pj4RequestSourceLoad(QString)")) {
    return unavailable(
        QStringLiteral("PJ4 host does not expose source loading"));
  }
  QJsonObject result;
  const bool invoked = QMetaObject::invokeMethod(
      host_, "pj4RequestSourceLoad", Qt::DirectConnection,
      Q_RETURN_ARG(QJsonObject, result), Q_ARG(QString, source_path));
  return invoked ? result
                 : unavailable(
                       QStringLiteral("PJ4 source-load request failed"));
}

QJsonObject Pj4HostDataBridge::sourceLoadStatus(qint64 request_id) const {
  if (!hasMethod("pj4SourceLoadStatus(qint64)")) {
    return unavailable(
        QStringLiteral("PJ4 host does not expose source-load status"));
  }
  QJsonObject result;
  const bool invoked = QMetaObject::invokeMethod(
      host_, "pj4SourceLoadStatus", Qt::DirectConnection,
      Q_RETURN_ARG(QJsonObject, result), Q_ARG(qint64, request_id));
  return invoked ? result
                 : unavailable(
                       QStringLiteral("PJ4 source-load status failed"));
}

QJsonObject Pj4HostDataBridge::nativeToolCall(
    const QString& name, const QJsonObject& arguments) const {
  if (name.trimmed().isEmpty()) {
    return mcpFailure(QStringLiteral("pj4_mcp_invalid"),
                      QStringLiteral("native PJ4 tool name is empty"));
  }
  return nativeMcpCall(name, arguments);
}

}  // namespace aircraft_knowledge
