#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QPointer>

#include "pj4_data_provider.h"

class QObject;

namespace aircraft_knowledge {

/// Calls the minimal read-only bridge implemented by PJ4's
/// CustomWidgetDockWidget. The QPointer prevents use after host teardown.
class Pj4HostDataBridge final : public Pj4DataProvider {
 public:
  explicit Pj4HostDataBridge(QObject* host);

  [[nodiscard]] bool available() const override;
  [[nodiscard]] QString description() const override;
  [[nodiscard]] QJsonObject catalog() const override;
  [[nodiscard]] QJsonObject readWindow(
      qint64 dataset_id, const QString& field_key, double t0_s, double t1_s,
      int max_points) const override;
  [[nodiscard]] QJsonObject requestSourceLoad(
      const QString& source_path) const override;
  [[nodiscard]] QJsonObject sourceLoadStatus(
      qint64 request_id) const override;
  [[nodiscard]] QJsonObject nativeToolCall(
      const QString& name, const QJsonObject& arguments) const override;

 private:
  [[nodiscard]] bool hasMethod(const char* signature) const;

  QPointer<QObject> host_;
};

}  // namespace aircraft_knowledge
