#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUrl>

#include "assistant_types.h"

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace aircraft_knowledge::ai {

enum class DeepSeekErrorKind {
  kConfiguration,
  kNetwork,
  kTimeout,
  kAuthentication,
  kRateLimited,
  kHttp,
  kInvalidJson,
  kResponseTooLarge,
};

struct DeepSeekError {
  DeepSeekErrorKind kind = DeepSeekErrorKind::kNetwork;
  QString message;
  int http_status = 0;
  QString code;
};

struct DeepSeekReply {
  QJsonObject message;
  QJsonObject usage;
  QString model;
  QString client_request_id;
  QString request_id;
  QString finish_reason;
};

/// Asynchronous non-streaming DeepSeek Chat Completions client. It sends only
/// the documented messages/tools fields, keeps the bearer token out of URLs
/// and logs, and handles one request at a time.
class DeepSeekClient final : public QObject {
  Q_OBJECT

 public:
  explicit DeepSeekClient(QObject* parent = nullptr);
  ~DeepSeekClient() override;

  [[nodiscard]] static QUrl completionsUrl(const QUrl& base_url);
  void sendChat(
      const ApiSettings& settings, const QString& api_key,
      const QJsonArray& messages, const QJsonArray& tools = {});
  void testConnection(
      const ApiSettings& settings, const QString& api_key);
  void cancel();
  [[nodiscard]] bool isBusy() const;

 signals:
  void replyReady(aircraft_knowledge::ai::DeepSeekReply reply);
  void requestFailed(aircraft_knowledge::ai::DeepSeekError error);
  void requestCancelled();
  void requestStarted(const QString& client_request_id, const QString& model);
  void stateChanged(const QString& state);

 private:
  void finishWithError(const DeepSeekError& error);
  void clearRequest();
  [[nodiscard]] QJsonObject makePayload(
      const ApiSettings& settings, const QJsonArray& messages,
      const QJsonArray& tools, int max_tokens) const;

  QNetworkAccessManager* network_ = nullptr;
  QNetworkReply* reply_ = nullptr;
  QTimer* timeout_timer_ = nullptr;
  QByteArray response_bytes_;
  bool user_cancelled_ = false;
  bool timed_out_ = false;
  bool response_too_large_ = false;
};

}  // namespace aircraft_knowledge::ai

Q_DECLARE_METATYPE(aircraft_knowledge::ai::DeepSeekReply)
Q_DECLARE_METATYPE(aircraft_knowledge::ai::DeepSeekError)
