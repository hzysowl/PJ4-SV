// SPDX-License-Identifier: MPL-2.0

#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QWidget>
#include <pj_plugins/sdk/widget_plugin_base.hpp>

#include <stdexcept>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "aircraft_knowledge_widget.h"
#include "pj4_host_data_bridge.h"
#include "plugin_manifest.hpp"

namespace aircraft_knowledge {

/// One Widget-plugin instance per open knowledge-base panel. Project files are
/// owned by the user; this object owns only the Qt widget created for the host.
class AircraftKnowledgePlugin final : public PJ::WidgetPluginBase {
 public:
  explicit AircraftKnowledgePlugin(std::string_view type) {
    if (type != "knowledge-base") {
      throw std::invalid_argument("unsupported aircraft knowledge widget type");
    }
  }

  ~AircraftKnowledgePlugin() override {
    delete widget_.data();
  }

  std::vector<PJ::WidgetInput> inputs() const override {
    return {};
  }

  void* createWidget(void* parent) override {
    auto* parent_widget = static_cast<QWidget*>(parent);
    widget_ = new AircraftKnowledgeWidget(parent_widget);
    widget_->setPj4DataProvider(
        std::make_shared<Pj4HostDataBridge>(parent_widget));
    if (!config_json_.empty()) {
      const QJsonDocument document = QJsonDocument::fromJson(QByteArray::fromStdString(config_json_));
      if (document.isObject()) {
        QString error;
        if (!widget_->restoreState(document.object(), error) && widgetHostBound()) {
          widgetHost().reportWidgetMessage(
              PJ::WidgetMessageLevel::kWarning,
              error.isEmpty() ? "无法恢复飞机知识库面板状态" : error.toStdString());
        }
      }
    }
    return widget_.data();
  }

  void onUpdate(PJ::Span<const PJ_widget_value_t>, double) override {}

  std::string saveConfig() const override {
    if (widget_ != nullptr) {
      return QJsonDocument(widget_->stateJson()).toJson(QJsonDocument::Compact).toStdString();
    }
    return config_json_.empty() ? "{}" : config_json_;
  }

  PJ::Status loadConfig(std::string_view config_json) override {
    const QJsonDocument document =
        QJsonDocument::fromJson(QByteArray::fromRawData(config_json.data(), static_cast<qsizetype>(config_json.size())));
    if (!document.isObject()) {
      return PJ::unexpected("aircraft knowledge configuration must be a JSON object");
    }
    config_json_ = QJsonDocument(document.object()).toJson(QJsonDocument::Compact).toStdString();
    if (widget_ != nullptr) {
      QString error;
      if (!widget_->restoreState(document.object(), error)) {
        return PJ::unexpected(error.toStdString());
      }
    }
    return PJ::okStatus();
  }

 private:
  std::string config_json_ = "{}";
  QPointer<AircraftKnowledgeWidget> widget_;
};

}  // namespace aircraft_knowledge

PJ_WIDGET_PLUGIN_NAMED(
    aircraft_knowledge::AircraftKnowledgePlugin, AircraftKnowledgePlugin, kAircraftKnowledgeManifest)
