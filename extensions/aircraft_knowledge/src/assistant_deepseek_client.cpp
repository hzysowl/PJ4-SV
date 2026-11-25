// SPDX-License-Identifier: MPL-2.0

#include "assistant_deepseek_client.h"

#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUuid>

namespace aircraft_knowledge::ai {
namespace {

constexpr qsizetype kMaxResponseBytes = 4 * 1024 * 1024;

QString errorCode(const QJsonObject& error) {
  const QJsonValue value = error.value(QStringLiteral("code"));
  if (value.isString()) {
    return value.toString();
  }
  if (value.isDouble()) {
    return QString::number(value.toInteger());
  }
  return {};
}

DeepSeekError httpError(int status, const QByteArray& body) {
  DeepSeekError error;
  error.http_status = status;
  QJsonParseError parse_error;
  const QJsonDocument document = QJsonDocument::fromJson(body, &parse_error);
  QString detail;
  if (parse_error.error == QJsonParseError::NoError && document.isObject()) {
    const QJsonObject object = document.object();
    const QJsonObject api_error = object.value(QStringLiteral("error")).toObject();
    detail = api_error.value(QStringLiteral("message")).toString();
    error.code = errorCode(api_error);
    if (detail.isEmpty()) {
      detail = object.value(QStringLiteral("message")).toString();
    }
  }
  if (detail.isEmpty()) {
    detail = QString::fromUtf8(body.left(600)).trimmed();
  }
  if (status == 401 || status == 403) {
    error.kind = DeepSeekErrorKind::kAuthentication;
    error.message = QStringLiteral("DeepSeek 鉴权失败（HTTP %1）：%2").arg(status).arg(detail);
  } else if (status == 429) {
    error.kind = DeepSeekErrorKind::kRateLimited;
    error.message = QStringLiteral("DeepSeek 请求被限流（HTTP 429）：%1").arg(detail);
  } else {
    error.kind = DeepSeekErrorKind::kHttp;
    error.message = QStringLiteral("DeepSeek 返回 HTTP %1：%2").arg(status).arg(detail);
  }
  return error;
}

}  // namespace

DeepSeekClient::DeepSeekClient(QObject* parent)
    : QObject(parent),
      network_(new QNetworkAccessManager(this)),
      timeout_timer_(new QTimer(this)) {
  timeout_timer_->setSingleShot(true);
  connect(timeout_timer_, &QTimer::timeout, this, [this]() {
    if (reply_ == nullptr) {
      return;
    }
    timed_out_ = true;
    emit stateChanged(QStringLiteral("DeepSeek 请求超时，正在停止"));
    reply_->abort();
  });
}

DeepSeekClient::~DeepSeekClient() {
  cancel();
}

QUrl DeepSeekClient::completionsUrl(const QUrl& base_url) {
  QUrl url = base_url;
  QString path = url.path();
  while (path.endsWith(u'/')) {
    path.chop(1);
  }
  if (!path.endsWith(QStringLiteral("/chat/completions"))) {
    path += QStringLiteral("/chat/completions");
  }
  url.setPath(path);
  url.setQuery({});
  url.setFragment({});
  return url;
}

bool DeepSeekClient::isBusy() const {
  return reply_ != nullptr;
}

QJsonObject DeepSeekClient::makePayload(
    const ApiSettings& settings, const QJsonArray& messages,
    const QJsonArray& tools, int max_tokens) const {
  QJsonObject payload{
      {QStringLiteral("model"), settings.model},
      {QStringLiteral("messages"), messages},
      {QStringLiteral("stream"), false},
      {QStringLiteral("max_tokens"), max_tokens},
  };
  if (!tools.isEmpty()) {
    payload.insert(QStringLiteral("tools"), tools);
    payload.insert(QStringLiteral("tool_choice"), QStringLiteral("auto"));
  }
  return payload;
}

void DeepSeekClient::sendChat(
    const ApiSettings& settings, const QString& api_key,
    const QJsonArray& messages, const QJsonArray& tools) {
  if (isBusy()) {
    finishWithError(
        {DeepSeekErrorKind::kConfiguration,
         QStringLiteral("已有 DeepSeek 请求正在运行"), 0, {}});
    return;
  }
  if (api_key.trimmed().isEmpty()) {
    finishWithError(
        {DeepSeekErrorKind::kConfiguration,
         QStringLiteral("尚未配置 DeepSeek API Key"), 0, {}});
    return;
  }
  const QString scheme = settings.base_url.scheme().toLower();
  const QString host = settings.base_url.host().toLower();
  const bool loopback =
      host == QStringLiteral("localhost") || host == QStringLiteral("127.0.0.1") ||
      host == QStringLiteral("::1");
  if (!settings.base_url.isValid() ||
      (scheme != QStringLiteral("https") &&
       !(scheme == QStringLiteral("http") && loopback))) {
    finishWithError(
        {DeepSeekErrorKind::kConfiguration,
         QStringLiteral("API 地址必须是 HTTPS URL；本地回环地址可使用 HTTP 进行模拟测试"),
         0,
         {}});
    return;
  }
  if (settings.model.trimmed().isEmpty()) {
    finishWithError(
        {DeepSeekErrorKind::kConfiguration,
         QStringLiteral("模型名不能为空"), 0, {}});
    return;
  }

  QNetworkRequest request(completionsUrl(settings.base_url));
  request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
  request.setRawHeader("Authorization", QByteArray("Bearer ") + api_key.trimmed().toUtf8());
  request.setRawHeader("User-Agent", "PlotJuggler-Aircraft-Knowledge/0.3");
  request.setAttribute(
      QNetworkRequest::RedirectPolicyAttribute,
      QNetworkRequest::NoLessSafeRedirectPolicy);

  user_cancelled_ = false;
  timed_out_ = false;
  response_too_large_ = false;
  response_bytes_.clear();
  const QByteArray body =
      QJsonDocument(makePayload(settings, messages, tools, settings.max_tokens))
          .toJson(QJsonDocument::Compact);
  reply_ = network_->post(request, body);
  const QString client_request_id =
      QUuid::createUuid().toString(QUuid::WithoutBraces);
  emit requestStarted(client_request_id, settings.model);
  timeout_timer_->start(settings.timeout_ms);
  emit stateChanged(QStringLiteral("等待 DeepSeek 回复"));

  QNetworkReply* current = reply_;
  connect(current, &QNetworkReply::readyRead, this, [this, current]() {
    if (current != reply_ || response_too_large_) {
      current->readAll();
      return;
    }
    response_bytes_.append(current->readAll());
    if (response_bytes_.size() > kMaxResponseBytes) {
      response_too_large_ = true;
      current->abort();
    }
  });
  connect(current, &QNetworkReply::finished, this, [this, current, settings, client_request_id]() {
    if (current != reply_) {
      current->deleteLater();
      return;
    }
    timeout_timer_->stop();
    if (response_too_large_) {
      clearRequest();
      emit requestFailed(
          {DeepSeekErrorKind::kResponseTooLarge,
           QStringLiteral("DeepSeek 响应超过 4 MiB 限制"), 0, {}});
      emit stateChanged(QStringLiteral("DeepSeek 响应过大"));
      return;
    }
    if (user_cancelled_) {
      clearRequest();
      emit requestCancelled();
      return;
    }
    if (timed_out_) {
      current->deleteLater();
      reply_ = nullptr;
      emit requestFailed(
          {DeepSeekErrorKind::kTimeout,
           QStringLiteral("DeepSeek 请求超时"), 0, {}});
      emit stateChanged(QStringLiteral("DeepSeek 请求超时"));
      return;
    }

    const int status =
        current->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    response_bytes_.append(current->readAll());
    const QByteArray bytes = response_bytes_;
    const QNetworkReply::NetworkError network_error = current->error();
    const QString network_text = current->errorString();
    const QString request_id =
        QString::fromUtf8(current->rawHeader("x-request-id"));
    current->deleteLater();
    reply_ = nullptr;
    response_bytes_.clear();

    if (status == 0 && network_error != QNetworkReply::NoError) {
      emit requestFailed(
          {DeepSeekErrorKind::kNetwork,
           QStringLiteral("DeepSeek 网络请求失败：%1").arg(network_text), 0, {}});
      emit stateChanged(QStringLiteral("DeepSeek 网络失败"));
      return;
    }
    if (status >= 400) {
      emit requestFailed(httpError(status, bytes));
      emit stateChanged(QStringLiteral("DeepSeek 请求失败"));
      return;
    }
    if (bytes.size() > kMaxResponseBytes) {
      emit requestFailed(
          {DeepSeekErrorKind::kResponseTooLarge,
           QStringLiteral("DeepSeek 响应超过 4 MiB 限制"), status, {}});
      emit stateChanged(QStringLiteral("DeepSeek 响应过大"));
      return;
    }

    QJsonParseError parse_error;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
      emit requestFailed(
          {DeepSeekErrorKind::kInvalidJson,
           QStringLiteral("DeepSeek 响应不是合法 JSON：%1")
               .arg(parse_error.errorString()),
           status, {}});
      emit stateChanged(QStringLiteral("DeepSeek 响应格式错误"));
      return;
    }
    const QJsonObject root = document.object();
    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    if (choices.isEmpty() || !choices.first().isObject()) {
      emit requestFailed(
          {DeepSeekErrorKind::kInvalidJson,
           QStringLiteral("DeepSeek 响应缺少 choices[0]"), status, {}});
      emit stateChanged(QStringLiteral("DeepSeek 空响应"));
      return;
    }
    const QJsonObject choice = choices.first().toObject();
    const QJsonObject message = choice.value(QStringLiteral("message")).toObject();
    if (message.isEmpty() || message.value(QStringLiteral("role")).toString() !=
                                 QStringLiteral("assistant")) {
      emit requestFailed(
          {DeepSeekErrorKind::kInvalidJson,
           QStringLiteral("DeepSeek 响应缺少 assistant message"), status, {}});
      emit stateChanged(QStringLiteral("DeepSeek 响应格式错误"));
      return;
    }

    DeepSeekReply reply;
    reply.message = message;
    reply.usage = root.value(QStringLiteral("usage")).toObject();
    reply.model = root.value(QStringLiteral("model")).toString(settings.model);
    reply.client_request_id = client_request_id;
    reply.request_id = root.value(QStringLiteral("id")).toString(request_id);
    reply.finish_reason = choice.value(QStringLiteral("finish_reason")).toString();
    emit stateChanged(QStringLiteral("DeepSeek 回复已收到"));
    emit replyReady(reply);
  });
  connect(current, &QNetworkReply::errorOccurred, this, [current](QNetworkReply::NetworkError) {
    Q_UNUSED(current);
  });
}

void DeepSeekClient::testConnection(
    const ApiSettings& settings, const QString& api_key) {
  ApiSettings probe = settings;
  probe.max_tokens = 1;
  const QJsonArray messages{
      QJsonObject{
          {QStringLiteral("role"), QStringLiteral("user")},
          {QStringLiteral("content"), QStringLiteral("只回复 OK")},
      },
  };
  sendChat(probe, api_key, messages);
}

void DeepSeekClient::cancel() {
  if (reply_ == nullptr) {
    return;
  }
  user_cancelled_ = true;
  timeout_timer_->stop();
  emit stateChanged(QStringLiteral("正在取消 DeepSeek 请求"));
  reply_->abort();
}

void DeepSeekClient::finishWithError(const DeepSeekError& error) {
  emit requestFailed(error);
}

void DeepSeekClient::clearRequest() {
  timeout_timer_->stop();
  response_bytes_.clear();
  if (reply_ != nullptr) {
    reply_->deleteLater();
    reply_ = nullptr;
  }
}

}  // namespace aircraft_knowledge::ai
