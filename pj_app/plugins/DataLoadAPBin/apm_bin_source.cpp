// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#include "apm_bin_source.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringList>
#include <QTextStream>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <pj_base/builtin/plot_markers_codec.hpp>
#include <pj_base/sdk/data_source_patterns.hpp>
#include <pj_plugins/sdk/dialog_plugin_typed.hpp>
#include <pj_plugins/sdk/widget_data.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "apbin_dialog_ui.hpp"
#include "apm_parameter_metadata.h"
#include "plugin_manifest.hpp"

constexpr const char* kApmBinDialogManifest = R"({
  "id": "data_load_apbin_dialog",
  "name": "ArduPilot BIN",
  "version": "1.3.0",
  "description": "Inspect ArduPilot parameters, status text, and decoded file statistics."
})";

namespace pj_app::apbin {

namespace {

QString formatNumber(double value, int precision = 12) {
  return QString::number(value, 'g', precision);
}

std::string sanitizePathComponent(std::string value, size_t max_length = 0) {
  for (char& character : value) {
    const auto byte = static_cast<unsigned char>(character);
    if (character == '/' || character == '\\' || std::iscntrl(byte)) {
      character = '_';
    }
  }
  if (max_length != 0 && value.size() > max_length) {
    value.resize(max_length);
  }
  return value.empty() ? std::string("unnamed") : value;
}

QString severityName(uint8_t severity) {
  switch (severity) {
    case 0:
      return QStringLiteral("INFO");
    case 1:
      return QStringLiteral("WARNING");
    case 2:
      return QStringLiteral("ERROR");
    default:
      return QString::number(severity);
  }
}

QString parameterDescription(const Parameter& parameter, const APMParameterMetadataMap& metadata) {
  QStringList parts;
  const auto metadata_it = metadata.find(parameter.name);
  if (metadata_it != metadata.end()) {
    const APMParameterMetadata& details = metadata_it->second;
    if (!details.human_name.empty()) {
      parts.push_back(QString::fromStdString(details.human_name));
    }
    if (!details.description.empty()) {
      parts.push_back(QString::fromStdString(details.description));
    }
    if (!details.range.empty()) {
      parts.push_back(QStringLiteral("Range: ") + QString::fromStdString(details.range));
    }
    if (!details.options.empty()) {
      parts.push_back(QStringLiteral("Options: ") + QString::fromStdString(details.options));
    }
    for (const auto& [code, meaning] : details.value_descriptions) {
      bool is_number = false;
      const double number = QString::fromStdString(code).toDouble(&is_number);
      if (is_number && std::abs(number - parameter.value) < 1e-9) {
        parts.push_back(QStringLiteral("Current option: ") + QString::fromStdString(meaning));
        break;
      }
    }
  }

  const QString name = QString::fromStdString(parameter.name);
  if (name.startsWith(QStringLiteral("RCMAP_"))) {
    const QString control = name.mid(QStringLiteral("RCMAP_").size()).toLower();
    parts.push_back(
        QStringLiteral("Current mapping: RC channel %1 -> %2 input").arg(formatNumber(parameter.value, 0), control));
  } else {
    static const QRegularExpression servo_function_regex(QStringLiteral("^SERVO(\\d+)_FUNCTION$"));
    static const QRegularExpression rc_option_regex(QStringLiteral("^RC(\\d+)_OPTION$"));
    static const QRegularExpression flight_mode_regex(QStringLiteral("^FLTMODE(\\d+)$"));
    const auto servo_match = servo_function_regex.match(name);
    const auto rc_match = rc_option_regex.match(name);
    const auto flight_mode_match = flight_mode_regex.match(name);
    if (servo_match.hasMatch()) {
      parts.push_back(QStringLiteral("Current mapping: SERVO%1 output -> %2")
                          .arg(servo_match.captured(1), formatNumber(parameter.value)));
    } else if (rc_match.hasMatch()) {
      parts.push_back(QStringLiteral("Current mapping: RC channel %1 -> %2")
                          .arg(rc_match.captured(1), formatNumber(parameter.value)));
    } else if (flight_mode_match.hasMatch()) {
      parts.push_back(QStringLiteral("Current mapping: flight mode slot %1 -> %2")
                          .arg(flight_mode_match.captured(1), formatNumber(parameter.value)));
    }
  }
  return parts.isEmpty() ? QStringLiteral("-") : parts.join(QLatin1Char('\n'));
}

PJ::Timestamp toTimestamp(double seconds) {
  const long double nanoseconds = static_cast<long double>(seconds) * 1'000'000'000.0L;
  if (nanoseconds >= static_cast<long double>(std::numeric_limits<int64_t>::max())) {
    return std::numeric_limits<int64_t>::max();
  }
  if (nanoseconds <= static_cast<long double>(std::numeric_limits<int64_t>::min())) {
    return std::numeric_limits<int64_t>::min();
  }
  return static_cast<PJ::Timestamp>(std::llround(nanoseconds));
}

std::optional<size_t> indexOf(const std::map<std::string, uint8_t>& fields, const char* name) {
  const auto field = fields.find(name);
  return field == fields.end() ? std::nullopt : std::optional<size_t>(field->second);
}

}  // namespace

/// Embedded PJ4 dialog for inspecting the APBin decode before import.
///
/// DialogPluginBase is intentionally default-constructible: the SDK also uses
/// the exported dialog factory for metadata-only catalog probes. A borrowed
/// source-owned instance receives its source through setSource().
class ApmBinDialog final : public PJ::DialogPluginTyped {
 public:
  std::string manifest() const override {
    return kApmBinDialogManifest;
  }

  std::string ui_content() const override {
    return kApmBinDialogUi;
  }

  std::string widget_data() override {
    PJ::WidgetData data;
    data.setOkEnabled(source_ != nullptr && source_->log().valid());
    if (source_ == nullptr || !source_->log().valid()) {
      data.setText("fileSummary", "No decoded ArduPilot BIN file is available.");
      data.setEnabled("exportParameters", false);
      return data.toJson();
    }

    const ApmBinLog& log = source_->log();
    const LoadInfo& info = log.info();
    const MarkerOptions& options = source_->markerOptions();
    const VehicleProfile profile = resolveVehicleProfile(log, options.vehicle_profile);
    data.setChecked("alignToFlightStart", options.align_to_flight_start);
    data.setChecked("showModeBackground", options.show_mode_regions);
    data.setChecked("showEventMarkers", options.show_events);
    data.setChecked("showWarningMarkers", options.show_warnings);
    data.setChecked("showErrorMarkers", options.show_errors);
    data.setChecked("showInfoMarkers", options.show_info_messages);
    data.setCurrentIndex(
        "vehicleProfile", options.vehicle_profile == VehicleProfile::kAuto     ? 0
                          : options.vehicle_profile == VehicleProfile::kCopter ? 1
                                                                               : 2);
    data.setText(
        "fileSummary", QStringLiteral("%1\n%2 parameters, %3 status messages, %4 message types, %5 instances\n"
                                      "Mode profile: %6; alignment offset: %7 s")
                           .arg(info.file_name)
                           .arg(log.parameters().size())
                           .arg(log.statusRecords().size())
                           .arg(info.message_types)
                           .arg(info.message_instances)
                           .arg(profile == VehicleProfile::kPlane ? "Plane" : "Copter")
                           .arg(formatNumber(source_->alignmentShiftSeconds(), 6))
                           .toStdString());

    const APMParameterMetadataMap& metadata = getAPMParameterMetadata();
    data.setTableHeaders(
        "parameterTable", std::vector<std::string>{"Name", "Value", "Default", "Units", "Description"});
    std::vector<std::vector<PJ::TableItem>> parameter_rows;
    std::vector<int> visible_rows;
    parameter_rows.reserve(log.parameters().size());
    for (const Parameter& parameter : log.parameters()) {
      const auto metadata_it = metadata.find(parameter.name);
      const QString units = metadata_it == metadata.end() || metadata_it->second.units.empty()
                                ? QStringLiteral("-")
                                : QString::fromStdString(metadata_it->second.units);
      const QString description = parameterDescription(parameter, metadata);
      std::vector<PJ::TableItem> row;
      row.push_back(QString::fromStdString(parameter.name).toStdString());
      row.push_back(PJ::TableItem(parameter.value, formatNumber(parameter.value).toStdString()));
      row.push_back(PJ::TableItem(parameter.default_value, formatNumber(parameter.default_value).toStdString()));
      row.push_back(units.toStdString());
      row.push_back(description.toStdString());

      const QString searchable = QString::fromStdString(parameter.name) + QLatin1Char(' ') +
                                 formatNumber(parameter.value) + QLatin1Char(' ') + units + QLatin1Char(' ') +
                                 description;
      if (parameter_filter_.isEmpty() || searchable.contains(parameter_filter_, Qt::CaseInsensitive)) {
        visible_rows.push_back(static_cast<int>(parameter_rows.size()));
      }
      parameter_rows.push_back(std::move(row));
    }
    data.setTableRows("parameterTable", parameter_rows);
    data.setVisibleRows("parameterTable", visible_rows);
    for (size_t row = 0; row < parameter_rows.size(); ++row) {
      const QString tooltip = QString::fromStdString(parameter_rows[row][4].text);
      for (int column = 0; column < 5; ++column) {
        data.setCellTooltip("parameterTable", static_cast<int>(row), column, tooltip.toStdString());
      }
    }

    data.setTableHeaders("statusTable", std::vector<std::string>{"Time (s)", "Severity", "Message"});
    std::vector<std::vector<PJ::TableItem>> status_rows;
    status_rows.reserve(log.statusRecords().size());
    for (const StatusRecord& status : log.statusRecords()) {
      const double absolute_seconds = static_cast<double>(status.timestamp_us) / 1'000'000.0 + info.time_offset_s;
      const double relative_seconds = absolute_seconds - info.start_plot_time_s;
      status_rows.push_back({
          PJ::TableItem(relative_seconds, QString::number(relative_seconds, 'f', 3).toStdString()),
          severityName(status.severity).toStdString(),
          status.text,
      });
    }
    data.setTableRows("statusTable", status_rows);

    data.setTableHeaders(
        "messageTable", std::vector<std::string>{"Message", "Instance", "Field", "Unit", "Semantic", "Description"});
    std::vector<std::vector<PJ::TableItem>> message_rows;
    for (const auto& [message_name, instances] : log.messages()) {
      const std::string message_description = log.messageDescription(message_name);
      for (const auto& [instance, message_data] : instances) {
        for (const auto& [field_name, field_values] : message_data) {
          static_cast<void>(field_values);
          if (field_name == "TimeUS") {
            continue;
          }
          const APMSemanticInfo semantics =
              log.semanticInfo(message_name, log.messageHasInstance(message_name) ? instance : -1, field_name);
          std::string description = log.fieldDescription(message_name, field_name);
          if (description.empty()) {
            description = message_description;
          }
          if (!semantics.tooltip.empty()) {
            if (!description.empty()) {
              description += "\n";
            }
            description += semantics.tooltip;
          }
          message_rows.push_back({
              message_name,
              log.messageHasInstance(message_name) ? "#" + std::to_string(static_cast<int>(instance))
                                                   : std::string("-"),
              field_name,
              log.fieldUnit(message_name, field_name),
              semantics.display_suffix,
              description,
          });
        }
      }
    }
    data.setTableRows("messageTable", message_rows);
    for (size_t row = 0; row < message_rows.size(); ++row) {
      const QString tooltip = QString::fromStdString(message_rows[row][5].text);
      if (!tooltip.isEmpty()) {
        data.setCellTooltip("messageTable", static_cast<int>(row), 2, tooltip.toStdString());
      }
    }

    data.setTableHeaders("infoTable", std::vector<std::string>{"Property", "Value"});
    std::vector<std::vector<std::string>> info_rows = {
        {"File", info.file_name.toStdString()},
        {"Path", info.file_path.toStdString()},
        {"File size", std::to_string(info.file_size) + " bytes"},
        {"Decode time", std::to_string(info.elapsed_ms) + " ms"},
        {"Messages read", std::to_string(info.messages_read)},
        {"Messages skipped", std::to_string(info.messages_skipped)},
        {"Bytes skipped", std::to_string(info.bytes_skipped)},
        {"Message types", std::to_string(info.message_types)},
        {"Message instances", std::to_string(info.message_instances)},
        {"Parameters", std::to_string(log.parameters().size())},
        {"Status messages", std::to_string(log.statusRecords().size())},
        {"Start plot time", formatNumber(info.start_plot_time_s, 6).toStdString() + " s"},
        {"Time offset", formatNumber(info.time_offset_s, 6).toStdString() + " s"},
    };
    data.setTableRows("infoTable", info_rows);

    data.setSaveFilePicker(
        "exportParameters", "Export Parameters...", "APM parameter files (*.param);;All files (*)",
        "Export ArduPilot Parameters", "param");
    data.setEnabled("exportParameters", !log.parameters().empty());
    data.setText("exportStatus", export_status_.toStdString());
    return data.toJson();
  }

  bool onTextChanged(std::string_view widget_name, std::string_view text) override {
    if (widget_name == "parameterFilter") {
      parameter_filter_ = QString::fromUtf8(text.data(), static_cast<int>(text.size()));
      return true;
    }
    return false;
  }

  bool onToggled(std::string_view widget_name, bool checked) override {
    if (source_ == nullptr) {
      return false;
    }
    MarkerOptions options = source_->markerOptions();
    if (widget_name == "alignToFlightStart") {
      options.align_to_flight_start = checked;
    } else if (widget_name == "showModeBackground") {
      options.show_mode_regions = checked;
    } else if (widget_name == "showEventMarkers") {
      options.show_events = checked;
    } else if (widget_name == "showWarningMarkers") {
      options.show_warnings = checked;
    } else if (widget_name == "showErrorMarkers") {
      options.show_errors = checked;
    } else if (widget_name == "showInfoMarkers") {
      options.show_info_messages = checked;
    } else {
      return false;
    }
    source_->setMarkerOptions(options);
    return true;
  }

  bool onIndexChanged(std::string_view widget_name, int index) override {
    if (source_ == nullptr || widget_name != "vehicleProfile") {
      return false;
    }
    MarkerOptions options = source_->markerOptions();
    options.vehicle_profile = index == 1   ? VehicleProfile::kCopter
                              : index == 2 ? VehicleProfile::kPlane
                                           : VehicleProfile::kAuto;
    source_->setMarkerOptions(options);
    return true;
  }

  bool onFileSelected(std::string_view widget_name, std::string_view path) override {
    if (widget_name != "exportParameters" || source_ == nullptr || !source_->log().valid()) {
      return false;
    }

    QString file_name = QString::fromUtf8(path.data(), static_cast<int>(path.size()));
    if (QFileInfo(file_name).suffix().isEmpty()) {
      file_name += QStringLiteral(".param");
    }
    QSaveFile file(file_name);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
      export_status_ = QStringLiteral("Export failed: ") + file.errorString();
      return true;
    }
    QTextStream output(&file);
    output.setEncoding(QStringConverter::Utf8);
    for (const Parameter& parameter : source_->log().parameters()) {
      output << QString::fromStdString(parameter.name) << '\t' << formatNumber(parameter.value) << '\n';
    }
    if (!file.commit()) {
      export_status_ = QStringLiteral("Export failed: ") + file.errorString();
      return true;
    }
    export_status_ =
        QStringLiteral("Exported %1 parameters to %2").arg(source_->log().parameters().size()).arg(file_name);
    return true;
  }

  std::string saveConfig() const override {
    return source_ == nullptr ? std::string("{}") : source_->saveConfig();
  }

  bool loadConfig(std::string_view config_json) override {
    const auto config = nlohmann::json::parse(config_json, nullptr, false);
    return !config.is_discarded() && config.is_object();
  }

  void setSource(ApmBinSource* source) {
    source_ = source;
  }

 private:
  ApmBinSource* source_ = nullptr;
  QString parameter_filter_;
  QString export_status_;
};

ApmBinSource::ApmBinSource() : log_(std::make_unique<ApmBinLog>()), dialog_(std::make_unique<ApmBinDialog>()) {
  dialog_->setSource(this);
}

ApmBinSource::~ApmBinSource() = default;

PJ_borrowed_dialog_t ApmBinSource::getDialog() {
  return PJ::borrowDialog(*dialog_);
}

std::string ApmBinSource::saveConfig() const {
  const char* profile = marker_options_.vehicle_profile == VehicleProfile::kCopter  ? "copter"
                        : marker_options_.vehicle_profile == VehicleProfile::kPlane ? "plane"
                                                                                    : "auto";
  return nlohmann::json{
      {"filepath", log_->filePath().toStdString()},
      {"align_to_flight_start", marker_options_.align_to_flight_start},
      {"show_mode_regions", marker_options_.show_mode_regions},
      {"show_events", marker_options_.show_events},
      {"show_warnings", marker_options_.show_warnings},
      {"show_errors", marker_options_.show_errors},
      {"show_info_messages", marker_options_.show_info_messages},
      {"vehicle_profile", profile},
  }
      .dump();
}

PJ::Status ApmBinSource::loadConfig(std::string_view config_json) {
  const auto config = nlohmann::json::parse(config_json, nullptr, false);
  if (config.is_discarded() || !config.is_object()) {
    return PJ::unexpected("ArduPilot BIN configuration must be a JSON object");
  }
  const auto path = config.find("filepath");
  if (path == config.end() || !path->is_string() || path->get_ref<const std::string&>().empty()) {
    return PJ::unexpected("ArduPilot BIN configuration has no filepath");
  }

  MarkerOptions options;
  options.align_to_flight_start = config.value("align_to_flight_start", true);
  options.show_mode_regions = config.value("show_mode_regions", true);
  options.show_events = config.value("show_events", true);
  options.show_warnings = config.value("show_warnings", true);
  options.show_errors = config.value("show_errors", true);
  options.show_info_messages = config.value("show_info_messages", false);
  const std::string profile = config.value("vehicle_profile", std::string("auto"));
  options.vehicle_profile = profile == "plane"    ? VehicleProfile::kPlane
                            : profile == "copter" ? VehicleProfile::kCopter
                                                  : VehicleProfile::kAuto;
  marker_options_ = options;

  const QString file_path = QString::fromStdString(path->get<std::string>());
  if (log_->valid() && log_->filePath() == file_path) {
    return PJ::okStatus();
  }
  const std::string error = log_->parse(file_path);
  if (!error.empty()) {
    return PJ::unexpected(error);
  }
  return PJ::okStatus();
}

double ApmBinSource::alignmentShiftSeconds() const {
  return static_cast<double>(alignmentShiftNanoseconds()) / 1'000'000'000.0;
}

PJ::Timestamp ApmBinSource::alignmentShiftNanoseconds() const {
  if (!marker_options_.align_to_flight_start) {
    return 0;
  }
  const std::optional<double> flight_start = log_->flightStartTimeSeconds();
  return flight_start.has_value() ? -toTimestamp(*flight_start) : 0;
}

PJ::Timestamp ApmBinSource::outputTimestamp(double source_seconds) const {
  const PJ::Timestamp raw = toTimestamp(source_seconds);
  const PJ::Timestamp shift = alignmentShiftNanoseconds();
  if (shift > 0 && raw > std::numeric_limits<PJ::Timestamp>::max() - shift) {
    return std::numeric_limits<PJ::Timestamp>::max();
  }
  if (shift < 0 && raw < std::numeric_limits<PJ::Timestamp>::min() - shift) {
    return std::numeric_limits<PJ::Timestamp>::min();
  }
  return raw + shift;
}

PJ::Status ApmBinSource::importData() {
  if (!log_->valid()) {
    return PJ::unexpected("No decoded ArduPilot BIN file is available");
  }
  return publish();
}

PJ::Status ApmBinSource::publish() {
  const bool progress_started =
      runtimeHost()
          .progressStart("Importing ArduPilot BIN", static_cast<uint64_t>(log_->messages().size() + 3), true)
          .has_value();
  const auto finish_progress = [this, progress_started]() {
    if (progress_started) {
      runtimeHost().progressFinish();
    }
  };

  if (auto status = publishParameters(); !status) {
    finish_progress();
    return status;
  }
  if (auto status = publishMessages(); !status) {
    finish_progress();
    return status;
  }
  if (auto status = publishEvents(); !status) {
    finish_progress();
    return status;
  }
  if (auto status = publishMarkerOverlay(); !status) {
    finish_progress();
    return status;
  }

  nlohmann::json snapshot = nlohmann::json::object();
  const auto& parameter_metadata = getAPMParameterMetadata();
  for (const Parameter& parameter : log_->parameters()) {
    // Stay below the host's 16,384-node metadata limit. The import dialog
    // still shows the complete list, as does the published parameter topic.
    if (snapshot.size() >= 3000) break;
    const auto details = parameter_metadata.find(parameter.name);
    snapshot[QString::fromUtf8(parameter.name).toStdString()] = {
        parameter.value, parameter.default_value,
        details == parameter_metadata.end() ? "" : details->second.units};
  }
  const nlohmann::json metadata = {
      {"format", "ardupilot_dataflash_bin"},
      {"message_types", log_->info().message_types},
      {"message_instances", log_->info().message_instances},
      {"parameters", log_->parameters().size()},
      {"parameter_snapshot", std::move(snapshot)},
      {"status_messages", log_->statusRecords().size()},
      {"time_basis",
       {
           {"name", "ardupilot_file_timeus_with_optional_gps_and_armed_alignment"},
           {"file_first_timeus_ns", toTimestamp(log_->info().file_first_time_s)},
           {"gps_time_offset_ns", toTimestamp(log_->info().gps_time_offset_s)},
           {"gps_synchronized", log_->info().gps_synchronized},
           {"flight_start_ns", toTimestamp(log_->info().flight_start_s)},
           {"align_to_flight_start", marker_options_.align_to_flight_start},
           {"alignment_shift_ns", alignmentShiftNanoseconds()},
           {"published_file_first_ns",
            outputTimestamp(log_->info().file_first_time_s + log_->info().gps_time_offset_s)},
       }},
  };
  (void)runtimeHost().setDatasetMetadata(metadata.dump());
  finish_progress();
  return PJ::okStatus();
}

PJ::Status ApmBinSource::publishParameters() {
  if (log_->parameters().empty()) {
    return PJ::okStatus();
  }
  auto topic = writeHost().ensureTopic("APM/Parameters");
  if (!topic) {
    return PJ::unexpected(topic.error());
  }

  std::vector<PJ::sdk::NamedFieldValue> fields;
  fields.reserve(log_->parameters().size());
  for (const Parameter& parameter : log_->parameters()) {
    fields.push_back(
        {.name = sanitizePathComponent(parameter.name, 64), .value = static_cast<double>(parameter.value)});
  }
  const double parameter_seconds = static_cast<double>(log_->parameterTimestampNs()) / 1'000'000'000.0;
  auto status = writeHost().appendRecord(*topic, outputTimestamp(parameter_seconds), fields);
  return status ? PJ::okStatus() : PJ::unexpected(status.error());
}

PJ::Status ApmBinSource::publishMessages() {
  uint64_t progress = 0;
  for (const auto& [message_name, instances] : log_->messages()) {
    if (runtimeHost().isStopRequested()) {
      return PJ::unexpected("Import cancelled");
    }
    for (const auto& [instance, message_data] : instances) {
      const auto time_field = std::find_if(
          message_data.begin(), message_data.end(), [](const auto& field) { return field.first == "TimeUS"; });
      if (time_field == message_data.end()) {
        continue;
      }
      const size_t time_index = static_cast<size_t>(std::distance(message_data.begin(), time_field));

      std::vector<size_t> field_indices;
      std::vector<std::string> field_names;
      const int instance_field = log_->messageInstanceIndex(message_name);
      for (size_t index = 0; index < message_data.size(); ++index) {
        if (index == time_index || (instance_field >= 0 && index == static_cast<size_t>(instance_field))) {
          continue;
        }
        field_indices.push_back(index);
        field_names.push_back(log_->displayFieldName(message_name, instance, message_data[index].first));
      }
      if (field_indices.empty()) {
        continue;
      }

      std::string topic_name = "APM/" + sanitizePathComponent(message_name);
      if (log_->messageHasInstance(message_name)) {
        topic_name += "/#" + std::to_string(static_cast<int>(instance));
      }
      auto topic = writeHost().ensureTopic(topic_name);
      if (!topic) {
        return PJ::unexpected(topic.error());
      }

      const auto& timestamps = time_field->second;
      for (size_t sample = 0; sample < timestamps.size(); ++sample) {
        std::vector<PJ::sdk::NamedFieldValue> values;
        values.reserve(field_indices.size());
        for (size_t output_index = 0; output_index < field_indices.size(); ++output_index) {
          const auto& values_for_field = message_data[field_indices[output_index]].second;
          if (sample >= values_for_field.size()) {
            continue;
          }
          values.push_back({.name = field_names[output_index], .value = static_cast<double>(values_for_field[sample])});
        }
        if (values.empty()) {
          continue;
        }
        auto status = writeHost().appendRecord(*topic, outputTimestamp(timestamps[sample]), values);
        if (!status) {
          return PJ::unexpected(status.error());
        }
      }
    }
    ++progress;
    if (progress % 16 == 0 && !runtimeHost().progressUpdate(progress)) {
      return PJ::unexpected("Import cancelled");
    }
  }
  return PJ::okStatus();
}

PJ::Status ApmBinSource::publishEvents() {
  if (!log_->statusRecords().empty()) {
    auto status_topic = writeHost().ensureTopic("APM/Events/StatusText");
    if (!status_topic) {
      return PJ::unexpected(status_topic.error());
    }
    uint64_t index = 0;
    for (const StatusRecord& status : log_->statusRecords()) {
      const double timestamp_s = static_cast<double>(status.timestamp_us) / 1'000'000.0 + log_->info().time_offset_s;
      auto status_result = writeHost().appendRecord(
          *status_topic, outputTimestamp(timestamp_s),
          {{.name = "severity", .value = static_cast<uint64_t>(status.severity)},
           {.name = "message", .value = std::string_view(status.text)}});
      if (!status_result) {
        return PJ::unexpected(status_result.error());
      }
      ++index;
    }
  }

  if (log_->allTextEvents().empty()) {
    return PJ::okStatus();
  }

  std::vector<const TextPoint*> enabled_events;
  for (const TextPoint& point : log_->allTextEvents()) {
    if (isApmEventEnabled(point.kind, marker_options_)) {
      enabled_events.push_back(&point);
    }
  }
  if (enabled_events.empty()) {
    return PJ::okStatus();
  }

  auto all_topic = writeHost().ensureTopic("APM/Events/All");
  auto timeline_topic = writeHost().ensureTopic("APM/Events/Timeline");
  if (!all_topic) {
    return PJ::unexpected(all_topic.error());
  }
  if (!timeline_topic) {
    return PJ::unexpected(timeline_topic.error());
  }
  std::map<std::string, std::vector<const TextPoint*>> grouped_events;
  std::map<TextKind, std::vector<const TextPoint*>> category_events;
  for (const TextPoint* event : enabled_events) {
    const auto status_result = writeHost().appendRecord(
        *all_topic, outputTimestamp(event->timestamp_s), {{.name = "message", .value = std::string_view(event->text)}});
    if (!status_result) {
      return PJ::unexpected(status_result.error());
    }
  }

  const auto category_name = [](TextKind kind) -> const char* {
    switch (kind) {
      case TextKind::kError:
        return "Errors";
      case TextKind::kWarning:
        return "Warnings";
      case TextKind::kEvent:
        return "Events";
      case TextKind::kInfo:
        return "Info";
    }
    return "Info";
  };
  for (const TextPoint* point : enabled_events) {
    category_events[point->kind].push_back(point);
    grouped_events[point->text].push_back(point);
    const std::size_t event_index =
        static_cast<std::size_t>(std::distance(log_->allTextEvents().data(), point));
    const std::string event_key = apmEventKey(event_index, *point);
    const std::string category = "apm_" + point->source;
    const std::string label = point->text;
    const std::string description = point->text;
    const double end_seconds = static_cast<double>(outputTimestamp(point->timestamp_s)) / 1'000'000'000.0;
    const double severity = static_cast<double>(point->kind == TextKind::kError     ? PJ::sdk::MarkerSeverity::kError
                                                : point->kind == TextKind::kWarning ? PJ::sdk::MarkerSeverity::kWarning
                                                                                    : PJ::sdk::MarkerSeverity::kInfo);
    const auto appended = writeHost().appendRecord(
        *timeline_topic, outputTimestamp(point->timestamp_s),
        {{.name = "kind", .value = std::string_view("event")},
         {.name = "category", .value = std::string_view(category)},
         {.name = "label", .value = std::string_view(label)},
         {.name = "description", .value = std::string_view(description)},
         {.name = "end_time_s", .value = end_seconds},
         {.name = "severity", .value = severity},
         {.name = "event_key", .value = std::string_view(event_key)}});
    if (!appended) {
      return PJ::unexpected(appended.error());
    }
  }
  for (const auto& [kind, points] : category_events) {
    auto topic = writeHost().ensureTopic(std::string("APM/Events/") + category_name(kind));
    if (!topic) {
      return PJ::unexpected(topic.error());
    }
    for (const TextPoint* point : points) {
      auto status = writeHost().appendRecord(
          *topic, outputTimestamp(point->timestamp_s), {{.name = "message", .value = std::string_view(point->text)}});
      if (!status) {
        return PJ::unexpected(status.error());
      }
    }
  }

  size_t group_index = 0;
  for (const auto& [event_text, points] : grouped_events) {
    const std::string event_label = sanitizePathComponent(event_text, 80);
    const std::string topic_name = "APM/Events/Types/Event_" + std::to_string(++group_index) + "_" + event_label;
    auto topic = writeHost().ensureTopic(topic_name);
    if (!topic) {
      return PJ::unexpected(topic.error());
    }
    for (const TextPoint* point : points) {
      auto status = writeHost().appendRecord(
          *topic, outputTimestamp(point->timestamp_s), {{.name = "message", .value = std::string_view(point->text)}});
      if (!status) {
        return PJ::unexpected(status.error());
      }
    }
  }
  return PJ::okStatus();
}

PJ::Status ApmBinSource::publishMarkerOverlay() {
  const PJ::sdk::SourceObjectWriteHostView* object_host = objectWriteHost();
  if (object_host == nullptr) {
    runtimeHost().reportMessage(
        PJ::DataSourceMessageLevel::kWarning,
        "PJ4 host did not expose object writes; APM mode/event overlays are unavailable");
    return PJ::okStatus();
  }

  MarkerBuildResult markers = buildApmPlotMarkers(*log_, marker_options_, alignmentShiftNanoseconds());
  if (markers.markers.empty()) {
    return PJ::okStatus();
  }

  const std::string metadata =
      nlohmann::json{
          {"builtin_object_type", "kPlotMarkers"},
          {"pj_derived", "markers"},
          {"pj_marker_scope", "dataset"},
          {"apm_vehicle_profile", markers.resolved_profile == VehicleProfile::kPlane ? "plane" : "copter"},
      }
          .dump();
  const std::string object_topic_name = PJ::sdk::markerObjectTopicName(PJ::sdk::kGlobalMarkerTopic);
  auto object_topic = object_host->registerTopic(object_topic_name, metadata);
  if (!object_topic) {
    runtimeHost().reportMessage(
        PJ::DataSourceMessageLevel::kWarning, "Could not register APM marker overlay: " + object_topic.error());
    return PJ::okStatus();
  }

  const std::vector<uint8_t> payload = PJ::serializePlotMarkers(markers.markers);
  auto status = object_host->pushOwned(*object_topic, PJ::Timestamp{0}, payload);
  if (!status) {
    runtimeHost().reportMessage(
        PJ::DataSourceMessageLevel::kWarning, "Could not publish APM marker overlay: " + status.error());
  }
  return PJ::okStatus();
}

}  // namespace pj_app::apbin

PJ_DATA_SOURCE_PLUGIN(pj_app::apbin::ApmBinSource, kPluginManifest)
PJ_DIALOG_PLUGIN(pj_app::apbin::ApmBinDialog, ::kApmBinDialogManifest)
