// SPDX-License-Identifier: MPL-2.0
// Wire format reference: SVehicleDataploter's DataLoadULog/ulog_parser.cpp.

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QtEndian>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <pj_base/sdk/data_source_patterns.hpp>
#include <pj_base/builtin/plot_markers_codec.hpp>
#include <pj_base/builtin/plot_markers.hpp>
#include <string_view>
#include <vector>

#include "slg_plugin_manifest.hpp"

namespace pj_app::slg {
namespace {

constexpr char kMagic[] = "SLog\x02\x13\x36\x02";
constexpr qsizetype kMaxFields = 4096;
using Fields = std::vector<PJ::sdk::NamedFieldValue>;
using Markers = PJ::sdk::PlotMarkers;

PJ::Timestamp toTimestamp(double seconds) {
  const long double ns = static_cast<long double>(seconds) * 1'000'000'000.0L;
  if (ns >= static_cast<long double>(std::numeric_limits<PJ::Timestamp>::max())) {
    return std::numeric_limits<PJ::Timestamp>::max();
  }
  if (ns <= static_cast<long double>(std::numeric_limits<PJ::Timestamp>::min())) {
    return std::numeric_limits<PJ::Timestamp>::min();
  }
  return static_cast<PJ::Timestamp>(std::llround(ns));
}

PJ::sdk::ColorRGBA markerColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
  return {r, g, b, a};
}

std::string navStateName(int state) {
  switch (state) {
    case 0: return "MANUAL";
    case 1: return "ALTCTL";
    case 2: return "POSCTL";
    case 3: return "AUTO_MISSION";
    case 4: return "AUTO_LOITER";
    case 5: return "AUTO_RTL";
    case 6: return "AUTO_LAND";
    case 8: return "AUTO_FOLLOW_TARGET";
    case 9: return "AUTO_PRECLAND";
    case 10: return "ORBIT";
    case 11: return "AUTO_VTOL_TAKEOFF";
    case 12: return "OFFBOARD";
    case 13: return "STAB";
    case 14: return "RATTITUDE";
    case 15: return "AUTO_TAKEOFF";
    case 17: return "ACRO";
    case 18: return "DESCEND";
    case 19: return "TERMINATION";
    default: return "NAV_STATE_" + std::to_string(state);
  }
}

PJ::sdk::ColorRGBA navStateColor(int state) {
  switch (state) {
    case 3: case 4: case 5: case 6: case 9: case 11: case 15:
      return markerColor(59, 130, 246, 48);
    case 12:
      return markerColor(20, 184, 166, 48);
    case 19:
      return markerColor(220, 38, 38, 56);
    case 0: case 1: case 2: case 13: case 14: case 17:
      return markerColor(34, 197, 94, 42);
    default:
      return markerColor(148, 163, 184, 40);
  }
}

void appendEventMarker(
    Markers& markers, PJ::Timestamp time, std::string label, std::string description, std::string category,
    PJ::sdk::MarkerSeverity severity = PJ::sdk::MarkerSeverity::kInfo) {
  PJ::sdk::PlotMarker marker;
  marker.kind = PJ::sdk::MarkerKind::kEvent;
  marker.t_start = time;
  marker.label = std::move(label);
  marker.description = std::move(description);
  marker.category = std::move(category);
  marker.severity = severity;
  markers.markers.push_back(std::move(marker));
}

struct Field {
  QByteArray type;
  QByteArray name;
  qsizetype count = 1;
};

std::optional<Field> parseField(QByteArray declaration) {
  declaration = declaration.trimmed();
  const auto at = declaration.indexOf(' ');
  if (at <= 0) {
    return {};
  }
  Field field{declaration.left(at), declaration.mid(at + 1).trimmed()};
  if (const auto bracket = field.type.indexOf('['); bracket >= 0) {
    bool ok = false;
    field.count = field.type.mid(bracket + 1).chopped(1).toLongLong(&ok);
    if (!field.type.endsWith(']') || !ok || field.count < 1 || field.count > kMaxFields) {
      return {};
    }
    field.type.truncate(bracket);
  }
  return field.name.isEmpty() ? std::nullopt : std::optional<Field>(std::move(field));
}

qsizetype width(const QByteArray& type) {
  if (type == "bool" || type == "char" || type == "uint8_t" || type == "int8_t") {
    return 1;
  }
  if (type == "uint16_t" || type == "int16_t") {
    return 2;
  }
  if (type == "float" || type == "uint32_t" || type == "int32_t") {
    return 4;
  }
  if (type == "double" || type == "uint64_t" || type == "int64_t") {
    return 8;
  }
  return 0;
}

double number(const QByteArray& type, const char* bytes) {
  if (type == "bool") {
    return *bytes != 0 ? 1.0 : 0.0;
  }
  if (type == "int8_t") {
    return static_cast<qint8>(*bytes);
  }
  if (type == "int16_t") {
    return qFromLittleEndian<qint16>(bytes);
  }
  if (type == "int32_t") {
    return qFromLittleEndian<qint32>(bytes);
  }
  if (type == "int64_t") {
    return static_cast<double>(qFromLittleEndian<qint64>(bytes));
  }
  if (type == "uint16_t") {
    return qFromLittleEndian<quint16>(bytes);
  }
  if (type == "uint32_t") {
    return qFromLittleEndian<quint32>(bytes);
  }
  if (type == "uint64_t") {
    return static_cast<double>(qFromLittleEndian<quint64>(bytes));
  }
  if (type == "float") {
    return std::bit_cast<float>(qFromLittleEndian<quint32>(bytes));
  }
  if (type == "double") {
    return std::bit_cast<double>(qFromLittleEndian<quint64>(bytes));
  }
  return static_cast<quint8>(*bytes);
}

QString textValue(QByteArrayView bytes) {
  const auto nul = bytes.indexOf('\0');
  return QString::fromUtf8(nul < 0 ? bytes : bytes.first(nul));
}

struct Column {
  QByteArray type;
  std::string name;
  qsizetype offset;
};
struct Layout {
  std::vector<Column> columns;
  qsizetype bytes = 0;
  qsizetype time_offset = -1;
  // Bounds schema expansion even when a nested definition consumes no bytes.
  qsizetype steps_left = 16384;
};
using Definitions = std::map<QByteArray, std::vector<Field>>;
enum class Padding { kNested, kNone, kAll };

// The wire format is packed. Standard SLog omits top-level trailing padding
// but keeps the padding of nested structs. Older schemas also exist with all
// padding omitted. Only a layout matching the complete payload may be read.
bool flatten(
    const Definitions& definitions, const QByteArray& type, const std::string& prefix, Padding padding, Layout& layout,
    int depth = 0) {
  const auto schema = definitions.find(type);
  if (depth > 12 || schema == definitions.end()) {
    return false;
  }
  for (const Field& field : schema->second) {
    if (--layout.steps_left < 0) {
      return false;
    }
    const qsizetype size = width(field.type);
    if (field.name.startsWith("_padding")) {
      if (padding == Padding::kAll || (padding == Padding::kNested && depth > 0)) {
        if (size == 0) {
          return false;
        }
        layout.bytes += size * field.count;
      }
      continue;
    }
    for (qsizetype i = 0; i < field.count; ++i) {
      if (--layout.steps_left < 0 || layout.bytes > 65533 || prefix.size() + field.name.size() > 1024 ||
          layout.columns.size() >= static_cast<size_t>(kMaxFields)) {
        return false;
      }
      std::string name = prefix + field.name.toStdString();
      if (field.count > 1) {
        name += (i < 10 ? ".0" : ".") + std::to_string(i);
      }
      if (size == 0) {
        if (!flatten(definitions, field.type, name + "/", padding, layout, depth + 1)) {
          return false;
        }
      } else {
        if (depth == 0 && field.name == "timestamp" && field.type == "uint64_t" && field.count == 1) {
          layout.time_offset = layout.bytes;
        } else {
          layout.columns.push_back({field.type, std::move(name), layout.bytes});
        }
        layout.bytes += size;
      }
    }
  }
  return true;
}

std::optional<PJ::Timestamp> stamp(const char* bytes) {
  const auto us = qFromLittleEndian<quint64>(bytes);
  if (us > static_cast<quint64>(std::numeric_limits<PJ::Timestamp>::max() / 1000)) {
    return {};
  }
  return static_cast<PJ::Timestamp>(us * 1000);
}

struct Subscription {
  QByteArray name;
  unsigned instance = 0;
  std::map<qsizetype, std::optional<Layout>> layouts;
};

}  // namespace

class SlgSource final : public PJ::FileSourceBase {
 public:
  uint64_t extraCapabilities() const override {
    return PJ::kCapabilityDirectIngest;
  }
  std::string saveConfig() const override {
    return QJsonDocument(QJsonObject{{"filepath", path_}}).toJson(QJsonDocument::Compact).toStdString();
  }
  PJ::Status loadConfig(std::string_view config) override {
    path_ = QJsonDocument::fromJson(QByteArray(config.data(), static_cast<qsizetype>(config.size())))
                .object()
                .value("filepath")
                .toString();
    return path_.isEmpty() ? PJ::Status(PJ::unexpected("Missing SLog filepath")) : PJ::okStatus();
  }

  PJ::Status importData() override {
    QFile file(path_);
    if (!file.open(QIODevice::ReadOnly)) {
      return PJ::unexpected(file.errorString().toStdString());
    }
    const QByteArray header = file.read(16);
    if (header.size() != 16 || !header.startsWith(QByteArrayView(kMagic, 8))) {
      return PJ::unexpected("Invalid SVehicle SLog header");
    }
    const bool progress =
        runtimeHost().progressStart("Importing SVehicle SLog", static_cast<uint64_t>(file.size()), true).has_value();
    const PJ::Status status = decode(file, progress);
    if (progress) {
      runtimeHost().progressFinish();
    }
    return status;
  }

 private:
  PJ::Status decode(QFile& file, bool progress) {
    Definitions definitions;
    std::map<quint16, Subscription> subscriptions;
    QJsonObject information;
    QJsonObject parameters;
    QJsonObject changed_parameters;
    Markers markers;
    std::map<std::pair<std::string, unsigned>, std::pair<int, double>> active_modes;
    std::map<std::string, double> previous_states;
    qsizetype rows = 0, skipped = 0, messages = 0, changes = 0, records = 0;
    std::optional<PJ::Timestamp> first;
    double last_data_seconds = 0.0;
    while (!file.atEnd()) {
      if ((records++ % 512 == 0) && (runtimeHost().isStopRequested() ||
                                     (progress && !runtimeHost().progressUpdate(static_cast<uint64_t>(file.pos()))))) {
        return PJ::unexpected("SLog import cancelled");
      }
      const QByteArray record = file.read(3);
      if (record.size() != 3) {
        return PJ::unexpected("Truncated SLog record header");
      }
      const auto length = qFromLittleEndian<quint16>(record.constData());
      const QByteArray payload = file.read(length);
      if (payload.size() != length) {
        return PJ::unexpected("Truncated SLog record payload");
      }
      const char* bytes = payload.constData();
      switch (record[2]) {
        case 'F': {
          const auto colon = payload.indexOf(':');
          if (colon <= 0) {
            break;
          }
          std::vector<Field> fields;
          for (const QByteArray& declaration : payload.mid(colon + 1).split(';')) {
            if (declaration.trimmed().isEmpty()) {
              continue;
            }
            auto field = parseField(declaration);
            if (!field) {
              fields.clear();
              break;
            }
            fields.push_back(std::move(*field));
          }
          if (!fields.empty()) {
            definitions.insert_or_assign(payload.left(colon), std::move(fields));
          }
          break;
        }
        case 'A': {
          if (length < 4) {
            break;
          }
          const auto id = qFromLittleEndian<quint16>(bytes + 1);
          subscriptions.insert_or_assign(
              id,
              Subscription{textValue(QByteArrayView(payload).sliced(3)).toUtf8(), static_cast<quint8>(bytes[0]), {}});
          break;
        }
        case 'R':
          if (length >= 2) {
            subscriptions.erase(qFromLittleEndian<quint16>(bytes));
          }
          break;
        case 'D': {
          auto it = length >= 2 ? subscriptions.find(qFromLittleEndian<quint16>(bytes)) : subscriptions.end();
          if (it == subscriptions.end()) {
            ++skipped;
            break;
          }
          auto& sub = it->second;
          // Avoid expanding arbitrarily many malformed lengths for one schema.
          if (sub.layouts.size() >= 8 && !sub.layouts.contains(length - 2)) {
            ++skipped;
            break;
          }
          auto [entry, inserted] = sub.layouts.try_emplace(length - 2);
          if (inserted) {
            for (const auto padding : {Padding::kNested, Padding::kNone, Padding::kAll}) {
              Layout candidate;
              if (flatten(definitions, sub.name, {}, padding, candidate) && candidate.bytes == length - 2 &&
                  candidate.time_offset >= 0) {
                entry->second = std::move(candidate);
                break;
              }
            }
          }
          const auto& layout = entry->second;
          const auto time = layout ? stamp(bytes + 2 + layout->time_offset) : std::nullopt;
          if (!time || layout->columns.empty()) {
            ++skipped;
            break;
          }
          std::string path = "SLG/" + sub.name.toStdString();
          if (sub.instance != 0) {
            path += "/#" + std::to_string(sub.instance);
          }
          auto topic = writeHost().ensureTopic(path);
          if (!topic) {
            return PJ::unexpected(topic.error());
          }
          Fields values;
          values.reserve(layout->columns.size());
          std::map<std::string, double> numeric_values;
          for (const Column& column : layout->columns) {
            const double value = number(column.type, bytes + 2 + column.offset);
            values.push_back({.name = column.name, .value = value});
            numeric_values.emplace(column.name, value);
          }
          if (auto added = writeHost().appendRecord(*topic, *time, values); !added) {
            return PJ::unexpected(added.error());
          }
          first = first ? std::min(*first, *time) : *time;
          const double seconds = static_cast<double>(*time) / 1'000'000'000.0;
          last_data_seconds = std::max(last_data_seconds, seconds);

          const auto valueOf = [&numeric_values](std::string_view name) -> std::optional<double> {
            const auto found = numeric_values.find(std::string(name));
            return found == numeric_values.end() ? std::nullopt : std::optional<double>(found->second);
          };
          if (sub.name == "vehicle_status") {
            if (const auto nav = valueOf("nav_state"); nav && std::isfinite(*nav)) {
              const int state = static_cast<int>(std::llround(*nav));
              const auto key = std::make_pair(sub.name.toStdString(), sub.instance);
              const auto old = active_modes.find(key);
              if (old == active_modes.end()) {
                active_modes.emplace(key, std::make_pair(state, seconds));
                appendEventMarker(markers, *time, navStateName(state), "Flight mode entered: " + navStateName(state),
                                  "slg_mode");
              } else if (old->second.first != state) {
                PJ::sdk::PlotMarker region;
                region.kind = PJ::sdk::MarkerKind::kRegion;
                region.t_start = toTimestamp(old->second.second);
                region.t_end = *time;
                region.label = navStateName(old->second.first);
                region.description = "PX4 navigation state " + std::to_string(old->second.first);
                region.category = "slg_mode";
                region.color = navStateColor(old->second.first);
                markers.markers.push_back(std::move(region));
                old->second = std::make_pair(state, seconds);
                appendEventMarker(markers, *time, navStateName(state), "Flight mode entered: " + navStateName(state),
                                  "slg_mode");
              }
            }
          }

          const std::string topic_name = sub.name.toStdString();
          const std::vector<std::string_view> watched_fields =
              topic_name == "vehicle_status"
                  ? std::vector<std::string_view>{"arming_state", "failsafe", "rc_signal_lost", "data_link_lost",
                                                  "engine_failure", "in_transition_mode", "flight_terminated"}
              : topic_name == "actuator_armed"
                  ? std::vector<std::string_view>{"armed", "lockdown", "force_failsafe"}
              : topic_name == "vehicle_land_detected"
                  ? std::vector<std::string_view>{"landed", "ground_contact", "maybe_landed", "freefall"}
                  : std::vector<std::string_view>{};
          for (const std::string_view field_name : watched_fields) {
            const auto current = valueOf(field_name);
            if (!current || !std::isfinite(*current)) {
              continue;
            }
            const std::string state_key = topic_name + "/#" + std::to_string(sub.instance) + "/" +
                                          std::string(field_name);
            const auto prior = previous_states.find(state_key);
            if (prior != previous_states.end() && prior->second != *current) {
              const bool active = *current != 0.0;
              std::string label(field_name);
              label += active ? " active" : " cleared";
              const auto severity = active &&
                                            (field_name == "failsafe" || field_name == "engine_failure" ||
                                             field_name == "flight_terminated" || field_name == "lockdown" ||
                                             field_name == "force_failsafe" || field_name == "freefall")
                                        ? PJ::sdk::MarkerSeverity::kWarning
                                        : PJ::sdk::MarkerSeverity::kInfo;
              appendEventMarker(markers, *time, label, topic_name + "." + std::string(field_name) + " = " +
                                                         std::to_string(static_cast<int>(*current)),
                                "slg_state", severity);
            }
            previous_states.insert_or_assign(state_key, *current);
          }

          if (sub.name == "event") {
            const int event_id = static_cast<int>(std::llround(valueOf("id").value_or(-1.0)));
            const int sequence = static_cast<int>(std::llround(valueOf("event_sequence").value_or(-1.0)));
            const int level = static_cast<int>(std::llround(valueOf("log_levels").value_or(0.0)));
            const PJ::sdk::MarkerSeverity severity =
                level >= 4 ? PJ::sdk::MarkerSeverity::kCritical
                : level == 3 ? PJ::sdk::MarkerSeverity::kError
                : level == 2 ? PJ::sdk::MarkerSeverity::kWarning
                             : PJ::sdk::MarkerSeverity::kInfo;
            appendEventMarker(markers, *time, "PX4 event " + std::to_string(event_id),
                              "event id=" + std::to_string(event_id) + ", sequence=" + std::to_string(sequence) +
                                  ", log_levels=" + std::to_string(level),
                              "slg_event", severity);
          }
          ++rows;
          break;
        }
        case 'I':
        case 'P':
        case 'Q': {
          const char type = record[2];
          const int prefix = type == 'Q' ? 2 : 1;
          if (length < prefix) {
            break;
          }
          const auto key_size = static_cast<quint8>(bytes[prefix - 1]);
          if (length < prefix + key_size) {
            break;
          }
          const QByteArray key = payload.mid(prefix, key_size);
          const auto declaration = parseField(key);
          if (!declaration) {
            break;
          }
          const QByteArrayView data = QByteArrayView(payload).sliced(prefix + key_size);
          const QString name = QString::fromUtf8(declaration->name);
          if (type == 'I' && declaration->type == "char") {
            if (information.size() < 128) {
              information.insert(name, textValue(data.first(std::min<qsizetype>(data.size(), 512))));
            }
          } else if (
              width(declaration->type) > 0 && data.size() == width(declaration->type) && declaration->count == 1) {
            const double value = number(declaration->type, data.data());
            if (!std::isfinite(value)) {
              break;
            }
            if (type == 'P' && (parameters.size() < 3000 || parameters.contains(name))) {
              parameters.insert(name, value);
            }
            if (type == 'Q') {
              ++changes;
              if (changed_parameters.size() < 3000 || changed_parameters.contains(name)) {
                changed_parameters.insert(name, value);
              }
            }
            if (type == 'I' && information.size() < 128) {
              information.insert(name, value);
            }
          }
          break;
        }
        case 'L': {
          if (length < 9) {
            break;
          }
          const auto time = stamp(bytes + 1);
          if (!time) {
            break;
          }
          auto topic = writeHost().ensureTopic("SLG/Events/Log");
          if (!topic) {
            return PJ::unexpected(topic.error());
          }
          const std::string message = textValue(QByteArrayView(payload).sliced(9)).toStdString();
          const std::string level(1, bytes[0]);
          const Fields fields{
              {.name = "level", .value = std::string_view(level)},
              {.name = "message", .value = std::string_view(message)}};
          if (auto added = writeHost().appendRecord(*topic, *time, fields); !added) {
            return PJ::unexpected(added.error());
          }
          const char log_level = bytes[0];
          const std::string label = textValue(QByteArrayView(payload).sliced(9)).toStdString();
          const int level_code = log_level >= '0' && log_level <= '7' ? log_level - '0' : 6;
          const PJ::sdk::MarkerSeverity severity =
              level_code <= 2 ? PJ::sdk::MarkerSeverity::kCritical
              : level_code == 3 ? PJ::sdk::MarkerSeverity::kError
              : level_code == 4 ? PJ::sdk::MarkerSeverity::kWarning
                           : PJ::sdk::MarkerSeverity::kInfo;
          appendEventMarker(markers, *time, label.substr(0, 96), label, "slg_log", severity);
          ++messages;
          break;
        }
        default:
          break;
      }
    }
    if (!first) {
      return PJ::unexpected("No decodable telemetry in this SLog file");
    }
    if (!parameters.isEmpty()) {
      auto topic = writeHost().ensureTopic("SLG/Parameters");
      if (!topic) {
        return PJ::unexpected(topic.error());
      }
      std::map<std::string, double> named;
      for (auto it = parameters.begin(); it != parameters.end(); ++it) {
        named.emplace(it.key().toStdString(), it.value().toDouble());
      }
      Fields values;
      for (const auto& [key, value] : named) {
        values.push_back({.name = key, .value = value});
      }
      if (auto added = writeHost().appendRecord(*topic, *first, values); !added) {
        return PJ::unexpected(added.error());
      }
    }
    for (const auto& [key, active] : active_modes) {
      static_cast<void>(key);
      double end_seconds = std::max(active.second, last_data_seconds);
      if (end_seconds <= active.second) {
        end_seconds = active.second + 1e-6;
      }
      PJ::sdk::PlotMarker region;
      region.kind = PJ::sdk::MarkerKind::kRegion;
      region.t_start = toTimestamp(active.second);
      region.t_end = toTimestamp(end_seconds);
      region.label = navStateName(active.first);
      region.description = "PX4 navigation state " + std::to_string(active.first);
      region.category = "slg_mode";
      region.color = navStateColor(active.first);
      markers.markers.push_back(std::move(region));
    }
    if (!markers.empty()) {
      auto timeline = writeHost().ensureTopic("SLG/Events/Timeline");
      if (!timeline) {
        return PJ::unexpected(timeline.error());
      }
      for (const PJ::sdk::PlotMarker& marker : markers.markers) {
        const std::string kind = marker.kind == PJ::sdk::MarkerKind::kRegion ? "mode_region" : "event";
        const std::string category = marker.category;
        const std::string label = marker.label;
        const std::string description = marker.description;
        const PJ::Timestamp end_time = marker.kind == PJ::sdk::MarkerKind::kRegion ? marker.t_end : marker.t_start;
        const double end_seconds = static_cast<double>(end_time) / 1'000'000'000.0;
        const double severity = static_cast<double>(marker.severity);
        const Fields fields{
            {.name = "kind", .value = std::string_view(kind)},
            {.name = "category", .value = std::string_view(category)},
            {.name = "label", .value = std::string_view(label)},
            {.name = "description", .value = std::string_view(description)},
            {.name = "end_time_s", .value = end_seconds},
            {.name = "severity", .value = severity},
        };
        if (const auto added = writeHost().appendRecord(*timeline, marker.t_start, fields); !added) {
          return PJ::unexpected(added.error());
        }
      }
    }
    if (!markers.empty()) {
      if (const auto* object_host = objectWriteHost(); object_host != nullptr) {
        const std::string metadata =
            QJsonDocument(QJsonObject{{"builtin_object_type", "kPlotMarkers"},
                                      {"pj_derived", "markers"},
                                      {"pj_marker_scope", "dataset"},
                                      {"source_format", "svehicle_slog"}})
                .toJson(QJsonDocument::Compact)
                .toStdString();
        const std::string object_topic_name = PJ::sdk::markerObjectTopicName(PJ::sdk::kGlobalMarkerTopic);
        const auto object_topic = object_host->registerTopic(object_topic_name, metadata);
        if (object_topic) {
          const std::vector<uint8_t> payload = PJ::serializePlotMarkers(markers);
          if (const auto saved = object_host->pushOwned(*object_topic, PJ::Timestamp{0}, payload); !saved) {
            runtimeHost().reportMessage(PJ::DataSourceMessageLevel::kWarning,
                                        "Could not publish SLog plot markers: " + saved.error());
          }
        } else {
          runtimeHost().reportMessage(PJ::DataSourceMessageLevel::kWarning,
                                      "Could not register SLog plot markers: " + object_topic.error());
        }
      } else {
        runtimeHost().reportMessage(PJ::DataSourceMessageLevel::kWarning,
                                    "PJ4 host did not expose object writes; SLog mode/event overlays are unavailable");
      }
    }
    const QJsonObject metadata{{"format", "svehicle_slog"},        {"telemetry_records", rows},
                               {"skipped_data_records", skipped},  {"timed_messages", messages},
                               {"plot_markers", static_cast<qint64>(markers.markers.size())},
                               {"parameter_changes", changes},     {"info", information},
                               {"parameter_snapshot", parameters}, {"changed_parameter_values", changed_parameters}};
    if (auto saved =
            runtimeHost().setDatasetMetadata(QJsonDocument(metadata).toJson(QJsonDocument::Compact).toStdString());
        !saved) {
      runtimeHost().reportMessage(PJ::DataSourceMessageLevel::kWarning, saved.error());
    }
    if (skipped != 0) {
      runtimeHost().reportMessage(
          PJ::DataSourceMessageLevel::kWarning,
          "Skipped " + std::to_string(skipped) + " SLog data records with unresolved schema, size or timestamp");
    }
    return PJ::okStatus();
  }

  QString path_;
};

}  // namespace pj_app::slg

PJ_DATA_SOURCE_PLUGIN(pj_app::slg::SlgSource, kSlgManifest)
