#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QJsonObject>
#include <QString>

namespace aircraft_knowledge {

/// Narrow read-only bridge from the aircraft-knowledge plugin to PJ4's
/// datastore-backed Custom Widget host. Implementations must never load files
/// or fall back to an independent parser.
class Pj4DataProvider {
 public:
  virtual ~Pj4DataProvider() = default;

  [[nodiscard]] virtual bool available() const = 0;
  [[nodiscard]] virtual QString description() const = 0;
  [[nodiscard]] virtual QJsonObject catalog() const = 0;
  [[nodiscard]] virtual QJsonObject readWindow(
      qint64 dataset_id, const QString& field_key, double t0_s, double t1_s,
      int max_points) const = 0;

  /// Asks the host to run its normal load path for an already-linked source.
  /// The default implementation keeps old/narrow providers read-only.
  [[nodiscard]] virtual QJsonObject requestSourceLoad(
      const QString&) const {
    return QJsonObject{
        {"ok", false},
        {"error",
         QJsonObject{
             {"code", "pj4_load_unavailable"},
             {"message", "PJ4 host does not expose source loading"},
         }},
    };
  }

  [[nodiscard]] virtual QJsonObject sourceLoadStatus(qint64) const {
    return QJsonObject{
        {"ok", false},
        {"error",
         QJsonObject{
             {"code", "pj4_load_unavailable"},
             {"message", "PJ4 host does not expose source-load status"},
         }},
    };
  }

  /// Calls one of PJ4's public agent tools through the running host MCP
  /// endpoint. The implementation must preserve the host's native source and
  /// ownership semantics; an unavailable endpoint is an explicit error.
  [[nodiscard]] virtual QJsonObject nativeToolCall(
      const QString&, const QJsonObject&) const {
    return QJsonObject{
        {"ok", false},
        {"error", QJsonObject{{"code", "pj4_mcp_unavailable"},
                               {"message", "PJ4 native MCP is unavailable"}}},
    };
  }
};

}  // namespace aircraft_knowledge
