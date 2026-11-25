// SPDX-License-Identifier: MPL-2.0

#include "assistant_types.h"

#include <QJsonValue>

namespace aircraft_knowledge::ai {

QJsonObject ChatMessage::toJson() const {
  QJsonObject object{{QStringLiteral("role"), role}};
  object.insert(
      QStringLiteral("content"),
      content_is_null ? QJsonValue(QJsonValue::Null) : QJsonValue(content));
  if (!reasoning_content.isEmpty()) {
    object.insert(QStringLiteral("reasoning_content"), reasoning_content);
  }
  if (!tool_calls.isEmpty()) {
    object.insert(QStringLiteral("tool_calls"), tool_calls);
  }
  if (!tool_call_id.isEmpty()) {
    object.insert(QStringLiteral("tool_call_id"), tool_call_id);
  }
  return object;
}

ChatMessage ChatMessage::fromJson(const QJsonObject& object) {
  ChatMessage message;
  message.role = object.value(QStringLiteral("role")).toString();
  const QJsonValue content = object.value(QStringLiteral("content"));
  message.content_is_null = content.isNull();
  message.content = content.toString();
  message.reasoning_content =
      object.value(QStringLiteral("reasoning_content")).toString();
  message.tool_calls = object.value(QStringLiteral("tool_calls")).toArray();
  message.tool_call_id =
      object.value(QStringLiteral("tool_call_id")).toString();
  return message;
}

QJsonObject SourceRecord::toJson() const {
  QJsonObject object{
      {QStringLiteral("id"), id},
      {QStringLiteral("type"), type},
      {QStringLiteral("title"), title},
      {QStringLiteral("locator"), locator},
      {QStringLiteral("excerpt"), excerpt},
      {QStringLiteral("content_version"), content_version},
      {QStringLiteral("truncated"), truncated},
  };
  if (!run_id.isEmpty()) {
    object.insert(QStringLiteral("run_id"), run_id);
  }
  return object;
}

QJsonObject ExecutionEvent::toJson() const {
  return {
      {QStringLiteral("event_id"), event_id},
      {QStringLiteral("message_id"), message_id},
      {QStringLiteral("timestamp"), timestamp.toUTC().toString(Qt::ISODateWithMs)},
      {QStringLiteral("category"), category},
      {QStringLiteral("summary"), summary},
      {QStringLiteral("technical_detail"), technical_detail},
      {QStringLiteral("request_id"), request_id},
      {QStringLiteral("tool_call_id"), tool_call_id},
      {QStringLiteral("run_id"), run_id},
      {QStringLiteral("status"), status},
      {QStringLiteral("cache_state"), cache_state},
      {QStringLiteral("process_executed"), process_executed},
  };
}

QJsonObject ToolCallLog::toJson() const {
  return {
      {QStringLiteral("call_id"), call_id},
      {QStringLiteral("name"), name},
      {QStringLiteral("arguments"), arguments},
      {QStringLiteral("result"), result},
      {QStringLiteral("ok"), ok},
      {QStringLiteral("error"), error},
  };
}

QString boundedText(QString text, int limit, bool& truncated) {
  truncated = limit >= 0 && text.size() > limit;
  if (truncated) {
    text.truncate(limit);
    text += QStringLiteral("\n\n[内容已截断：仅发送前 %1 个字符]").arg(limit);
  }
  return text;
}

QJsonArray sourcesToJson(const QList<SourceRecord>& sources) {
  QJsonArray array;
  for (const SourceRecord& source : sources) {
    array.append(source.toJson());
  }
  return array;
}

QJsonArray toolCallsToJson(const QList<ToolCallLog>& calls) {
  QJsonArray array;
  for (const ToolCallLog& call : calls) {
    array.append(call.toJson());
  }
  return array;
}

QJsonArray executionEventsToJson(const QList<ExecutionEvent>& events) {
  QJsonArray array;
  for (const ExecutionEvent& event : events) {
    array.append(event.toJson());
  }
  return array;
}

}  // namespace aircraft_knowledge::ai
