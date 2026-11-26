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
#include <string_view>
#include <vector>

#include "slg_plugin_manifest.hpp"

namespace pj_app::slg {
namespace {

constexpr char kMagic[] = "SLog\x02\x13\x36\x02";
constexpr qsizetype kMaxFields = 4096;
using Fields = std::vector<PJ::sdk::NamedFieldValue>;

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
    qsizetype rows = 0, skipped = 0, messages = 0, changes = 0, records = 0;
    std::optional<PJ::Timestamp> first;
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
          for (const Column& column : layout->columns) {
            values.push_back({.name = column.name, .value = number(column.type, bytes + 2 + column.offset)});
          }
          if (auto added = writeHost().appendRecord(*topic, *time, values); !added) {
            return PJ::unexpected(added.error());
          }
          first = first ? std::min(*first, *time) : *time;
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
    const QJsonObject metadata{{"format", "svehicle_slog"},        {"telemetry_records", rows},
                               {"skipped_data_records", skipped},  {"timed_messages", messages},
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
