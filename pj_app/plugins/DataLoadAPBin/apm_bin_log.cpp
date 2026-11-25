// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#include "apm_bin_log.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QXmlStreamReader>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <sstream>

namespace pj_app::apbin {

namespace {

constexpr double kGpsToUnixOffsetSeconds = 315964800.0;
constexpr double kGpsLeapSeconds = -18.0;
constexpr double kSecondsPerGpsWeek = 7.0 * 24.0 * 60.0 * 60.0;
constexpr double kMinimumGpsSatellites = 4.0;

std::string readCString(const char* data, size_t capacity) {
  if (data == nullptr || capacity == 0) {
    return {};
  }
  const void* nul = std::memchr(data, '\0', capacity);
  const size_t length = nul == nullptr ? capacity : static_cast<const char*>(nul) - data;
  return std::string(data, length);
}

template <typename T>
T readLittleEndian(const uint8_t* data) {
  T value{};
  std::memcpy(&value, data, sizeof(T));
  return value;
}

const std::map<char, uint16_t>& formatSizes() {
  static const std::map<char, uint16_t> sizes = {
      {'a', static_cast<uint16_t>(sizeof(int16_t[32]))}, {'b', static_cast<uint16_t>(sizeof(int8_t))},
      {'B', static_cast<uint16_t>(sizeof(uint8_t))},     {'h', static_cast<uint16_t>(sizeof(int16_t))},
      {'H', static_cast<uint16_t>(sizeof(uint16_t))},    {'i', static_cast<uint16_t>(sizeof(int32_t))},
      {'I', static_cast<uint16_t>(sizeof(uint32_t))},    {'f', static_cast<uint16_t>(sizeof(float))},
      {'d', static_cast<uint16_t>(sizeof(double))},      {'n', static_cast<uint16_t>(sizeof(char[4]))},
      {'N', static_cast<uint16_t>(sizeof(char[16]))},    {'Z', static_cast<uint16_t>(sizeof(char[64]))},
      {'c', static_cast<uint16_t>(sizeof(int16_t))},     {'C', static_cast<uint16_t>(sizeof(uint16_t))},
      {'e', static_cast<uint16_t>(sizeof(int32_t))},     {'E', static_cast<uint16_t>(sizeof(uint32_t))},
      {'L', static_cast<uint16_t>(sizeof(int32_t))},     {'M', static_cast<uint16_t>(sizeof(uint8_t))},
      {'q', static_cast<uint16_t>(sizeof(int64_t))},     {'Q', static_cast<uint16_t>(sizeof(uint64_t))},
  };
  return sizes;
}

std::optional<uint32_t> fieldOffset(const log_Format& format, size_t field_index) {
  if (field_index >= sizeof(format.format)) {
    return std::nullopt;
  }
  uint32_t offset = LOG_PACKET_HEADER_LEN;
  for (size_t index = 0; index < field_index; ++index) {
    const auto size = formatSizes().find(format.format[index]);
    if (size == formatSizes().end()) {
      return std::nullopt;
    }
    offset += size->second;
  }
  return offset;
}

std::optional<uint32_t> fieldOffset(
    const log_Format& format, const std::map<std::string, uint8_t>& field_indices, const std::string& name) {
  const auto field = field_indices.find(name);
  if (field == field_indices.end()) {
    return std::nullopt;
  }
  return fieldOffset(format, field->second);
}

bool fieldFits(const log_Format& format, uint32_t offset, size_t size) {
  return static_cast<size_t>(offset) + size <= format.length;
}

std::string sanitizeComponent(std::string value, bool preserve_spaces) {
  for (char& character : value) {
    const auto byte = static_cast<unsigned char>(character);
    if (character == '/' || character == '\\' || (!preserve_spaces && std::isspace(byte)) || std::iscntrl(byte)) {
      character = '_';
    }
  }
  while (!value.empty() && value.back() == '_') {
    value.pop_back();
  }
  return value.empty() ? std::string("_") : value;
}

std::string errorSubsystemName(int subsystem) {
  switch (subsystem) {
    case 1:
      return "MAIN";
    case 2:
      return "RADIO";
    case 3:
      return "COMPASS";
    case 4:
      return "OPTFLOW";
    case 5:
      return "FAILSAFE_RADIO";
    case 6:
      return "FAILSAFE_BATT";
    case 7:
      return "FAILSAFE_GPS";
    case 8:
      return "FAILSAFE_GCS";
    case 9:
      return "FAILSAFE_FENCE";
    case 10:
      return "FLIGHT_MODE";
    case 11:
      return "GPS";
    case 12:
      return "CRASH_CHECK";
    case 13:
      return "FLIP";
    case 14:
      return "AUTOTUNE";
    case 15:
      return "PARACHUTES";
    case 16:
      return "EKFCHECK";
    case 17:
      return "FAILSAFE_EKFINAV";
    case 18:
      return "BARO";
    case 19:
      return "CPU";
    case 20:
      return "FAILSAFE_ADSB";
    case 21:
      return "TERRAIN";
    case 22:
      return "NAVIGATION";
    case 23:
      return "FAILSAFE_TERRAIN";
    case 24:
      return "EKF_PRIMARY";
    case 25:
      return "THRUST_LOSS_CHECK";
    case 26:
      return "FAILSAFE_SENSORS";
    case 27:
      return "FAILSAFE_LEAK";
    case 28:
      return "PILOT_INPUT";
    case 29:
      return "FAILSAFE_VIBE";
    case 30:
      return "INTERNAL_ERROR";
    default:
      return "UNKNOWN_" + std::to_string(subsystem);
  }
}

std::string errorCodeName(int subsystem, int error_code) {
  if (error_code == 0) {
    return "ERROR_RESOLVED";
  }
  if (error_code == 1) {
    return "FAILED_TO_INITIALISE";
  }
  if (error_code == 4) {
    return "UNHEALTHY";
  }

  switch (subsystem) {
    case 2:
      return error_code == 2 ? "RADIO_LATE_FRAME" : std::string{};
    case 11:
      return error_code == 2 ? "GPS_GLITCH" : std::string{};
    case 12:
      return error_code == 2 ? "CRASH_CHECK_LOSS_OF_CONTROL" : std::string{};
    case 13:
      return error_code == 2 ? "FLIP_ABANDONED" : std::string{};
    case 18:
      if (error_code == 2) {
        return "BARO_GLITCH";
      }
      return error_code == 3 ? "BAD_DEPTH" : std::string{};
    case 21:
      return error_code == 2 ? "MISSING_TERRAIN_DATA" : std::string{};
    case 22:
      switch (error_code) {
        case 2:
          return "FAILED_TO_SET_DESTINATION";
        case 3:
          return "RESTARTED_RTL";
        case 4:
          return "FAILED_CIRCLE_INIT";
        case 5:
          return "DEST_OUTSIDE_FENCE";
        case 6:
          return "RTL_MISSING_RNGFND";
        default:
          break;
      }
      break;
    case 30:
      return error_code == 1 ? "INTERNAL_ERRORS_DETECTED" : std::string{};
    case 15:
      if (error_code == 2) {
        return "PARACHUTE_TOO_LOW";
      }
      return error_code == 3 ? "PARACHUTE_LANDED" : std::string{};
    case 16:
      return error_code == 2 ? "EKFCHECK_BAD_VARIANCE" : std::string{};
    case 1:
      return error_code == 1 ? "MAIN_INS_DELAY" : std::string{};
    case 5:
    case 6:
    case 7:
    case 8:
    case 9:
    case 17:
    case 23:
    case 26:
    case 27:
    case 29:
      return error_code == 1 ? "FAILSAFE_OCCURRED" : std::string{};
    case 10: {
      static const char* const modes[] = {"Stabilize", "Acro",   "AltHold",  "Auto", "Guided",   "Loiter",
                                          "RTL",       "Circle", "Position", "Land", "OF_Loiter"};
      return error_code >= 0 && error_code < static_cast<int>(std::size(modes))
                 ? std::string("MODE_") + modes[error_code]
                 : std::string{};
    }
    default:
      break;
  }
  return "ECODE_" + std::to_string(error_code);
}

std::string logEventName(int event_id) {
  switch (event_id) {
    case 10:
      return "ARMED";
    case 11:
      return "DISARMED";
    case 15:
      return "AUTO_ARMED";
    case 17:
      return "LAND_COMPLETE_MAYBE";
    case 18:
      return "LAND_COMPLETE";
    case 19:
      return "LOST_GPS";
    case 21:
      return "FLIP_START";
    case 22:
      return "FLIP_END";
    case 25:
      return "SET_HOME";
    case 26:
      return "SET_SIMPLE_ON";
    case 27:
      return "SET_SIMPLE_OFF";
    case 28:
      return "NOT_LANDED";
    case 29:
      return "SET_SUPERSIMPLE_ON";
    case 30:
      return "AUTOTUNE_INITIALISED";
    case 31:
      return "AUTOTUNE_OFF";
    case 32:
      return "AUTOTUNE_RESTART";
    case 33:
      return "AUTOTUNE_SUCCESS";
    case 34:
      return "AUTOTUNE_FAILED";
    case 35:
      return "AUTOTUNE_REACHED_LIMIT";
    case 36:
      return "AUTOTUNE_PILOT_TESTING";
    case 37:
      return "AUTOTUNE_SAVEDGAINS";
    case 38:
      return "SAVE_TRIM";
    case 39:
      return "SAVEWP_ADD_WP";
    case 41:
      return "FENCE_ENABLE";
    case 42:
      return "FENCE_DISABLE";
    case 46:
      return "GRIPPER_GRAB";
    case 47:
      return "GRIPPER_RELEASE";
    case 49:
      return "PARACHUTE_DISABLED";
    case 50:
      return "PARACHUTE_ENABLED";
    case 51:
      return "PARACHUTE_RELEASED";
    case 52:
      return "LANDING_GEAR_DEPLOYED";
    case 53:
      return "LANDING_GEAR_RETRACTED";
    case 54:
      return "MOTORS_EMERGENCY_STOPPED";
    case 55:
      return "MOTORS_EMERGENCY_STOP_CLEARED";
    case 60:
      return "EKF_ALT_RESET";
    case 61:
      return "LAND_CANCELLED_BY_PILOT";
    case 62:
      return "EKF_YAW_RESET";
    case 63:
      return "AVOIDANCE_ADSB_ENABLE";
    case 64:
      return "AVOIDANCE_ADSB_DISABLE";
    case 65:
      return "AVOIDANCE_PROXIMITY_ENABLE";
    case 66:
      return "AVOIDANCE_PROXIMITY_DISABLE";
    case 67:
      return "GPS_PRIMARY_CHANGED";
    case 71:
      return "ZIGZAG_STORE_A";
    case 72:
      return "ZIGZAG_STORE_B";
    case 73:
      return "LAND_REPO_ACTIVE";
    case 74:
      return "STANDBY_ENABLE";
    case 75:
      return "STANDBY_DISABLE";
    case 90:
      return "AIRSPEED_PRIMARY_CHANGED";
    case 163:
      return "SURFACED";
    case 164:
      return "NOT_SURFACED";
    case 165:
      return "BOTTOMED";
    case 166:
      return "NOT_BOTTOMED";
    default:
      return "EVENT_" + std::to_string(event_id);
  }
}

TextKind classifyStatusText(std::string_view text, uint8_t severity) {
  if (severity >= 2) {
    return TextKind::kError;
  }
  if (severity == 1) {
    return TextKind::kWarning;
  }

  std::string lower(text);
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char character) {
    return static_cast<char>(std::tolower(character));
  });
  if (lower.find("error") != std::string::npos || lower.find("critical") != std::string::npos ||
      lower.find("failed") != std::string::npos || lower.starts_with("err") ||
      lower.find("err:") != std::string::npos) {
    return TextKind::kError;
  }
  if (lower.find("warn") != std::string::npos || lower.starts_with("prearm") ||
      lower.find("unhealthy") != std::string::npos || lower.find("failsafe") != std::string::npos) {
    return TextKind::kWarning;
  }
  return TextKind::kInfo;
}

double gpsToUnixTime(double week, double milliseconds_of_week) {
  return week * kSecondsPerGpsWeek + milliseconds_of_week / 1000.0 + kGpsToUnixOffsetSeconds + kGpsLeapSeconds;
}

int64_t secondsToNanoseconds(double seconds) {
  const long double nanoseconds = static_cast<long double>(seconds) * 1'000'000'000.0L;
  if (nanoseconds > static_cast<long double>(std::numeric_limits<int64_t>::max())) {
    return std::numeric_limits<int64_t>::max();
  }
  if (nanoseconds < static_cast<long double>(std::numeric_limits<int64_t>::min())) {
    return std::numeric_limits<int64_t>::min();
  }
  return static_cast<int64_t>(std::llround(nanoseconds));
}

}  // namespace

struct ApmBinLog::Private {};

ApmBinLog::ApmBinLog() : d_(std::make_unique<Private>()) {}

ApmBinLog::~ApmBinLog() = default;

void ApmBinLog::reset() {
  has_format_.fill(false);
  has_format_units_.fill(false);
  has_instance_.fill(false);
  instance_index_.fill(-1);
  instance_offset_.fill(0);
  formats_.fill({});
  format_units_.fill({});
  message_id_to_name_.fill({});
  message_name_to_id_.clear();
  field_name_to_index_.clear();
  multipliers_.clear();
  units_.clear();
  messages_.clear();
  parameters_.clear();
  status_records_.clear();
  all_text_events_.clear();
  message_descriptions_.clear();
  field_descriptions_.clear();
  semantic_resolver_.reset();
  info_ = {};
  format_count_ = 0;
  file_first_time_s_ = 0.0;
  start_plot_time_s_ = 0.0;
  time_offset_s_ = 0.0;
}

std::string ApmBinLog::parse(const QString& path) {
  reset();
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    return QStringLiteral("Cannot open ArduPilot BIN file '%1': %2").arg(path, file.errorString()).toStdString();
  }

  QElapsedTimer timer;
  timer.start();
  const QByteArray bytes = file.readAll();
  const auto* data = reinterpret_cast<const uint8_t*>(bytes.constData());
  const size_t size = static_cast<size_t>(bytes.size());
  size_t position = 0;
  uint32_t bytes_skipped = 0;
  uint32_t messages_skipped = 0;
  uint32_t messages_read = 0;

  while (size - position >= LOG_PACKET_HEADER_LEN) {
    if (data[position] != HEAD_BYTE1 || data[position + 1] != HEAD_BYTE2) {
      ++position;
      ++bytes_skipped;
      continue;
    }

    const uint8_t message_id = data[position + 2];
    if (message_id == LOG_FORMAT_MSG) {
      if (size - position < sizeof(log_Format)) {
        bytes_skipped += static_cast<uint32_t>(size - position);
        break;
      }
      log_Format format{};
      std::memcpy(&format, data + position, sizeof(format));
      const std::string name = readCString(format.name, sizeof(format.name));
      const std::string field_format = readCString(format.format, sizeof(format.format));
      const std::string labels = readCString(format.labels, sizeof(format.labels));
      if (name.empty() || field_format.empty() || labels.empty() || field_format.size() < 1 ||
          std::any_of(name.begin(), name.end(), [](unsigned char c) { return !std::isprint(c); })) {
        ++position;
        ++bytes_skipped;
        continue;
      }

      has_format_[format.type] = true;
      formats_[format.type] = format;
      message_id_to_name_[format.type] = name;
      message_name_to_id_[name] = format.type;
      ++format_count_;

      size_t label_start = 0;
      uint8_t field_index = 0;
      while (label_start <= labels.size() && field_index < sizeof(format.format)) {
        const size_t comma = labels.find(',', label_start);
        const std::string label =
            labels.substr(label_start, comma == std::string::npos ? std::string::npos : comma - label_start);
        if (!label.empty()) {
          field_name_to_index_[name][label] = field_index;
        }
        ++field_index;
        if (comma == std::string::npos) {
          break;
        }
        label_start = comma + 1;
      }
      position += sizeof(log_Format);
      ++messages_read;
      continue;
    }

    if (!has_format_[message_id]) {
      ++position;
      ++bytes_skipped;
      continue;
    }

    const log_Format& format = formats_[message_id];
    if (format.length < LOG_PACKET_HEADER_LEN) {
      ++position;
      ++bytes_skipped;
      continue;
    }
    if (size - position < format.length) {
      bytes_skipped += static_cast<uint32_t>(size - position);
      break;
    }

    const uint8_t* record = data + position;
    if (std::memcmp(format.name, "FMTU", 4) == 0) {
      constexpr uint32_t kFmtuTargetOffset = 11;
      constexpr uint32_t kFmtuUnitsOffset = 12;
      constexpr uint32_t kFmtuMultipliersOffset = 28;
      if (fieldFits(format, kFmtuTargetOffset, 1) && fieldFits(format, kFmtuUnitsOffset, 16) &&
          fieldFits(format, kFmtuMultipliersOffset, 16)) {
        log_Format_Units format_unit{};
        format_unit.format_type = readLittleEndian<uint8_t>(record + kFmtuTargetOffset);
        std::memcpy(format_unit.units, record + kFmtuUnitsOffset, sizeof(format_unit.units));
        std::memcpy(format_unit.multipliers, record + kFmtuMultipliersOffset, sizeof(format_unit.multipliers));
        const uint8_t target_id = format_unit.format_type;
        has_format_units_[target_id] = true;
        format_units_[target_id] = format_unit;
        if (!has_instance_[target_id]) {
          const std::string unit_chars = readCString(format_unit.units, sizeof(format_unit.units));
          const size_t instance_marker = unit_chars.find('#');
          if (instance_marker != std::string::npos && instance_marker <= std::numeric_limits<uint8_t>::max()) {
            const auto offset = fieldOffset(formats_[target_id], static_cast<size_t>(instance_marker));
            if (offset.has_value()) {
              has_instance_[target_id] = true;
              instance_index_[target_id] = static_cast<int>(instance_marker);
              instance_offset_[target_id] = *offset;
            }
          }
        }
      }
      position += format.length;
      ++messages_read;
      continue;
    }

    if (std::memcmp(format.name, "MULT", 4) == 0) {
      const std::string& message_name = message_id_to_name_[message_id];
      const auto& indices = field_name_to_index_[message_name];
      const auto id_offset = fieldOffset(format, indices, "Id");
      const auto multiplier_offset = fieldOffset(format, indices, "Mult");
      if (id_offset.has_value() && multiplier_offset.has_value() && fieldFits(format, *id_offset, sizeof(uint8_t)) &&
          fieldFits(format, *multiplier_offset, sizeof(double))) {
        const char key = static_cast<char>(readLittleEndian<uint8_t>(record + *id_offset));
        multipliers_[key] = readLittleEndian<double>(record + *multiplier_offset);
      }
      position += format.length;
      ++messages_read;
      continue;
    }

    if (std::memcmp(format.name, "UNIT", 4) == 0) {
      const std::string& message_name = message_id_to_name_[message_id];
      const auto& indices = field_name_to_index_[message_name];
      const auto id_offset = fieldOffset(format, indices, "Id");
      const auto label_offset = fieldOffset(format, indices, "Label");
      if (id_offset.has_value() && label_offset.has_value() && fieldFits(format, *id_offset, sizeof(uint8_t)) &&
          *label_offset < format.length) {
        const char key = static_cast<char>(readLittleEndian<uint8_t>(record + *id_offset));
        const size_t remaining = format.length - *label_offset;
        units_[key] =
            readCString(reinterpret_cast<const char*>(record + *label_offset), std::min<size_t>(remaining, 64));
      }
      position += format.length;
      ++messages_read;
      continue;
    }

    if (std::memcmp(format.name, "MSG", 3) == 0) {
      const std::string& message_name = message_id_to_name_[message_id];
      const auto& indices = field_name_to_index_[message_name];
      const auto time_offset = fieldOffset(format, indices, "TimeUS");
      const auto message_offset = fieldOffset(format, indices, "Message");
      if (time_offset.has_value() && message_offset.has_value() && fieldFits(format, *time_offset, sizeof(uint64_t)) &&
          *message_offset < format.length) {
        StatusRecord status;
        status.timestamp_us = readLittleEndian<uint64_t>(record + *time_offset);
        const size_t message_size = format.length - *message_offset;
        status.text = readCString(reinterpret_cast<const char*>(record + *message_offset), message_size);
        if (const auto severity_offset = fieldOffset(format, indices, "Severity");
            severity_offset.has_value() && fieldFits(format, *severity_offset, sizeof(uint8_t))) {
          status.severity = readLittleEndian<uint8_t>(record + *severity_offset);
        }
        status_records_.push_back(std::move(status));
      }
      position += format.length;
      ++messages_read;
      continue;
    }

    if (std::memcmp(format.name, "PARM", 4) == 0) {
      const std::string& message_name = message_id_to_name_[message_id];
      const auto& indices = field_name_to_index_[message_name];
      // PARM has a stable ArduPilot layout (TimeUS, Name[16], Value, Default).
      // Use names when present, but do not drop every parameter when an older
      // firmware emits the fixed struct with slightly different label spelling.
      const uint32_t name_offset = fieldOffset(format, indices, "Name").value_or(11);
      const uint32_t value_offset = fieldOffset(format, indices, "Value").value_or(27);
      const uint32_t default_offset = fieldOffset(format, indices, "Default").value_or(31);
      if (fieldFits(format, name_offset, 16) && fieldFits(format, value_offset, sizeof(float)) &&
          fieldFits(format, default_offset, sizeof(float))) {
        Parameter parameter{
            .name = readCString(reinterpret_cast<const char*>(record + name_offset), 16),
            .value = readLittleEndian<float>(record + value_offset),
            .default_value = readLittleEndian<float>(record + default_offset),
        };
        const auto previous = std::find_if(
            parameters_.begin(), parameters_.end(),
            [&parameter](const Parameter& candidate) { return candidate.name == parameter.name; });
        if (previous == parameters_.end()) {
          parameters_.push_back(std::move(parameter));
        } else {
          *previous = std::move(parameter);
        }
      }
      position += format.length;
      ++messages_read;
      continue;
    }

    if (std::memcmp(format.name, "ISBD", 4) == 0 || std::memcmp(format.name, "ISBH", 4) == 0) {
      position += format.length;
      ++messages_skipped;
      continue;
    }

    const std::string message_name = message_id_to_name_[message_id];
    if (!messages_.contains(message_name)) {
      messages_[message_name];
    }

    int8_t instance = 0;
    if (has_instance_[message_id]) {
      const uint32_t offset = instance_offset_[message_id];
      if (!fieldFits(format, offset, sizeof(uint8_t))) {
        position += format.length;
        ++messages_skipped;
        continue;
      }
      instance = static_cast<int8_t>(readLittleEndian<uint8_t>(record + offset));
    }

    auto& instance_map = messages_[message_name];
    if (!instance_map.contains(instance)) {
      MessageData message_data;
      const std::string labels = readCString(format.labels, sizeof(format.labels));
      size_t label_start = 0;
      while (label_start <= labels.size()) {
        const size_t comma = labels.find(',', label_start);
        const std::string label =
            labels.substr(label_start, comma == std::string::npos ? std::string::npos : comma - label_start);
        message_data.emplace_back(label, std::vector<double>{});
        if (comma == std::string::npos) {
          break;
        }
        label_start = comma + 1;
      }
      instance_map.emplace(instance, std::move(message_data));
    }

    MessageData& message_data = instance_map.at(instance);
    uint32_t offset = LOG_PACKET_HEADER_LEN;
    bool complete = true;
    std::vector<double> values;
    values.reserve(message_data.size());
    for (size_t field_index = 0; field_index < message_data.size(); ++field_index) {
      if (field_index >= sizeof(format.format)) {
        complete = false;
        break;
      }
      const char type = format.format[field_index];
      const auto type_size = formatSizes().find(type);
      if (type_size == formatSizes().end() || !fieldFits(format, offset, type_size->second)) {
        complete = false;
        break;
      }

      double value = 0.0;
      switch (type) {
        case 'b':
          value = readLittleEndian<int8_t>(record + offset);
          break;
        case 'B':
        case 'M':
          value = readLittleEndian<uint8_t>(record + offset);
          break;
        case 'h':
        case 'c':
          value = readLittleEndian<int16_t>(record + offset);
          break;
        case 'H':
        case 'C':
          value = readLittleEndian<uint16_t>(record + offset);
          break;
        case 'i':
        case 'e':
        case 'L':
          value = readLittleEndian<int32_t>(record + offset);
          break;
        case 'I':
        case 'E':
          value = readLittleEndian<uint32_t>(record + offset);
          break;
        case 'f':
          value = readLittleEndian<float>(record + offset);
          break;
        case 'd':
          value = readLittleEndian<double>(record + offset);
          break;
        case 'q':
          value = static_cast<double>(readLittleEndian<int64_t>(record + offset));
          break;
        case 'Q':
          value = static_cast<double>(readLittleEndian<uint64_t>(record + offset));
          break;
        case 'a':
        case 'n':
        case 'N':
        case 'Z':
          value = 0.0;
          break;
        default:
          complete = false;
          break;
      }
      if (!complete) {
        break;
      }
      values.push_back(value);
      offset += type_size->second;
    }
    if (complete && values.size() == message_data.size()) {
      for (size_t field_index = 0; field_index < message_data.size(); ++field_index) {
        message_data[field_index].second.push_back(values[field_index]);
      }
    } else {
      ++messages_skipped;
    }

    position += format.length;
    ++messages_read;
  }

  if (format_count_ == 0) {
    return "The selected file contains no ArduPilot DataFlash FMT records.";
  }

  // DataFlash TimeUS is microseconds. Convert before unit multipliers and GPS
  // synchronization so every later stage uses the same seconds-based clock.
  for (auto& [message_name, instances] : messages_) {
    const auto message_fields = field_name_to_index_.find(message_name);
    if (message_fields == field_name_to_index_.end()) {
      continue;
    }
    const auto time_index = message_fields->second.find("TimeUS");
    if (time_index == message_fields->second.end()) {
      continue;
    }
    for (auto& [instance, message_data] : instances) {
      static_cast<void>(instance);
      if (time_index->second >= message_data.size()) {
        continue;
      }
      for (double& timestamp : message_data[time_index->second].second) {
        timestamp /= 1'000'000.0;
      }
    }
  }

  std::optional<double> file_first_time;
  for (const auto& [message_name, instances] : messages_) {
    const auto message_fields = field_name_to_index_.find(message_name);
    if (message_fields == field_name_to_index_.end()) {
      continue;
    }
    const auto time_index = message_fields->second.find("TimeUS");
    if (time_index == message_fields->second.end()) {
      continue;
    }
    for (const auto& [instance, message_data] : instances) {
      static_cast<void>(instance);
      if (time_index->second >= message_data.size()) {
        continue;
      }
      for (const double timestamp : message_data[time_index->second].second) {
        if (std::isfinite(timestamp) && (!file_first_time.has_value() || timestamp < *file_first_time)) {
          file_first_time = timestamp;
        }
      }
    }
  }
  file_first_time_s_ = file_first_time.value_or(0.0);

  applyMultipliers();
  applyTimeSync();
  if (!parseLogMessagesResources()) {
    // Descriptions are optional; the log itself stays usable when resources are
    // damaged or omitted by a custom build.
  }
  semantic_resolver_ = std::make_unique<APMSemanticResolver>(parameters_);
  collectTextEvents();

  info_.file_name = QFileInfo(path).fileName();
  info_.file_path = path;
  info_.file_size = bytes.size();
  info_.elapsed_ms = timer.elapsed();
  info_.bytes_skipped = bytes_skipped;
  info_.messages_skipped = messages_skipped;
  info_.messages_read = messages_read;
  info_.message_types = messages_.size();
  info_.file_first_time_s = file_first_time_s_;
  info_.gps_time_offset_s = time_offset_s_;
  info_.gps_synchronized = std::abs(time_offset_s_) > 1e-9;
  info_.flight_start_s = flightStartTimeSeconds().value_or(file_first_time_s_ + time_offset_s_);
  info_.start_plot_time_s = start_plot_time_s_;
  info_.time_offset_s = time_offset_s_;
  for (const auto& [name, instances] : messages_) {
    static_cast<void>(name);
    info_.message_instances += instances.size();
  }
  return {};
}

void ApmBinLog::applyMultipliers() {
  for (auto& [message_name, instances] : messages_) {
    const auto id_it = message_name_to_id_.find(message_name);
    if (id_it == message_name_to_id_.end() || !has_format_units_[id_it->second]) {
      continue;
    }
    const uint8_t message_id = id_it->second;
    const std::string multiplier_chars =
        readCString(format_units_[message_id].multipliers, sizeof(format_units_[message_id].multipliers));
    for (auto& [instance, message_data] : instances) {
      static_cast<void>(instance);
      for (size_t index = 0; index < message_data.size() && index < multiplier_chars.size(); ++index) {
        // TimeUS was already converted from microseconds to seconds above.
        // FMTU multipliers describe the raw on-disk unit, so applying the time
        // multiplier here would scale the shared clock a second time.
        if (message_data[index].first == "TimeUS") {
          continue;
        }
        const auto multiplier = multipliers_.find(multiplier_chars[index]);
        if (multiplier == multipliers_.end() || std::abs(multiplier->second) < 1e-15 ||
            std::abs(multiplier->second - 1.0) < 1e-15) {
          continue;
        }
        for (double& value : message_data[index].second) {
          value *= multiplier->second;
        }
      }
    }
  }
}

void ApmBinLog::applyTimeSync() {
  const auto gps_message = messages_.find("GPS");
  if (gps_message == messages_.end() || gps_message->second.empty()) {
    return;
  }
  const auto& fields = field_name_to_index_.find("GPS");
  if (fields == field_name_to_index_.end()) {
    return;
  }
  const auto time_index = fields->second.find("TimeUS");
  const auto week_index = fields->second.find("GWk");
  const auto milliseconds_index = fields->second.find("GMS");
  const auto satellites_index = fields->second.find("NSats");
  if (time_index == fields->second.end() || week_index == fields->second.end() ||
      milliseconds_index == fields->second.end() || satellites_index == fields->second.end()) {
    return;
  }

  const MessageData& gps = gps_message->second.begin()->second;
  const auto& times = gps.at(time_index->second).second;
  const auto& weeks = gps.at(week_index->second).second;
  const auto& milliseconds = gps.at(milliseconds_index->second).second;
  const auto& satellites = gps.at(satellites_index->second).second;
  const size_t sample_count = std::min({times.size(), weeks.size(), milliseconds.size(), satellites.size()});

  std::optional<size_t> valid_sample;
  for (size_t index = 0; index < sample_count; ++index) {
    if (satellites[index] >= kMinimumGpsSatellites && times[index] != 0.0 && weeks[index] > 0.0 &&
        milliseconds[index] > 0.0) {
      valid_sample = index;
      break;
    }
  }
  if (!valid_sample.has_value()) {
    return;
  }

  start_plot_time_s_ = times[*valid_sample];
  time_offset_s_ = gpsToUnixTime(weeks[*valid_sample], milliseconds[*valid_sample]) - start_plot_time_s_;

  for (auto& [message_name, instances] : messages_) {
    const auto message_fields = field_name_to_index_.find(message_name);
    if (message_fields == field_name_to_index_.end()) {
      continue;
    }
    const auto timestamp = message_fields->second.find("TimeUS");
    if (timestamp == message_fields->second.end()) {
      continue;
    }
    for (auto& [instance, message_data] : instances) {
      static_cast<void>(instance);
      for (double& value : message_data[timestamp->second].second) {
        value += time_offset_s_;
      }
    }
  }
}

bool ApmBinLog::parseLogMessagesResources() {
  const std::array<QString, 2> resources = {
      QStringLiteral(":/DataLoadAPBin/LogMessageDescriptions/Copter.xml"),
      QStringLiteral(":/DataLoadAPBin/LogMessageDescriptions/Plane.xml"),
  };
  bool loaded = false;
  for (const QString& resource : resources) {
    QFile file(resource);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
      continue;
    }
    loaded = true;
    QXmlStreamReader xml(&file);
    std::string current_message;
    while (!xml.atEnd()) {
      xml.readNext();
      if (xml.isStartElement() && xml.name() == QLatin1String("logformat")) {
        current_message = xml.attributes().value(QLatin1String("name")).toString().toStdString();
      } else if (xml.isStartElement() && !current_message.empty() && xml.name() == QLatin1String("description")) {
        message_descriptions_.try_emplace(current_message, xml.readElementText().trimmed().toStdString());
      } else if (xml.isStartElement() && !current_message.empty() && xml.name() == QLatin1String("field")) {
        const std::string field = xml.attributes().value(QLatin1String("name")).toString().toStdString();
        while (!(xml.isEndElement() && xml.name() == QLatin1String("field")) && !xml.atEnd()) {
          xml.readNext();
          if (xml.isStartElement() && xml.name() == QLatin1String("description")) {
            field_descriptions_[current_message].try_emplace(field, xml.readElementText().trimmed().toStdString());
          }
        }
      }
    }
  }
  return loaded;
}

bool ApmBinLog::messageHasInstance(const std::string& message) const {
  const auto message_id = message_name_to_id_.find(message);
  return message_id != message_name_to_id_.end() && has_instance_[message_id->second];
}

int ApmBinLog::messageInstanceIndex(const std::string& message) const {
  const auto message_id = message_name_to_id_.find(message);
  return message_id == message_name_to_id_.end() ? -1 : instance_index_[message_id->second];
}

void ApmBinLog::collectTextEvents() {
  all_text_events_.clear();
  for (const StatusRecord& status : status_records_) {
    all_text_events_.push_back({
        .timestamp_s = static_cast<double>(status.timestamp_us) / 1'000'000.0 + time_offset_s_,
        .text = "MSG: " + status.text,
        .kind = classifyStatusText(status.text, status.severity),
        .source = "MSG",
    });
  }

  const auto event_message = messages_.find("EV");
  const auto event_fields = field_name_to_index_.find("EV");
  if (event_message != messages_.end() && event_fields != field_name_to_index_.end()) {
    const auto time_index = event_fields->second.find("TimeUS");
    const auto id_index = event_fields->second.find("Id");
    if (time_index != event_fields->second.end() && id_index != event_fields->second.end()) {
      for (const auto& [instance, event_data] : event_message->second) {
        static_cast<void>(instance);
        if (time_index->second >= event_data.size() || id_index->second >= event_data.size()) {
          continue;
        }
        const auto& times = event_data[time_index->second].second;
        const auto& ids = event_data[id_index->second].second;
        const size_t count = std::min(times.size(), ids.size());
        for (size_t index = 0; index < count; ++index) {
          const int id = static_cast<int>(std::llround(ids[index]));
          all_text_events_.push_back({
              .timestamp_s = times[index],
              .text = "EV: " + logEventName(id) + " (" + std::to_string(id) + ")",
              .kind = TextKind::kEvent,
              .source = "EV",
          });
        }
      }
    }
  }

  const auto error_message = messages_.find("ERR");
  const auto error_fields = field_name_to_index_.find("ERR");
  if (error_message != messages_.end() && error_fields != field_name_to_index_.end()) {
    const auto time_index = error_fields->second.find("TimeUS");
    const auto subsystem_index = error_fields->second.find("Subsys");
    const auto code_index = error_fields->second.find("ECode");
    if (time_index != error_fields->second.end() && subsystem_index != error_fields->second.end() &&
        code_index != error_fields->second.end()) {
      for (const auto& [instance, error_data] : error_message->second) {
        static_cast<void>(instance);
        if (time_index->second >= error_data.size() || subsystem_index->second >= error_data.size() ||
            code_index->second >= error_data.size()) {
          continue;
        }
        const auto& times = error_data[time_index->second].second;
        const auto& subsystems = error_data[subsystem_index->second].second;
        const auto& codes = error_data[code_index->second].second;
        const size_t count = std::min({times.size(), subsystems.size(), codes.size()});
        for (size_t index = 0; index < count; ++index) {
          const int subsystem = static_cast<int>(std::llround(subsystems[index]));
          const int code = static_cast<int>(std::llround(codes[index]));
          all_text_events_.push_back({
              .timestamp_s = times[index],
              .text = "ERR: " + errorSubsystemName(subsystem) + " - " + errorCodeName(subsystem, code),
              .kind = TextKind::kError,
              .source = "ERR",
          });
        }
      }
    }
  }

  std::stable_sort(all_text_events_.begin(), all_text_events_.end(), [](const TextPoint& left, const TextPoint& right) {
    return left.timestamp_s < right.timestamp_s;
  });
}

std::optional<double> ApmBinLog::flightStartTimeSeconds() const {
  for (const TextPoint& point : all_text_events_) {
    if (point.text == "EV: ARMED (10)" || point.text == "EV: AUTO_ARMED (15)") {
      return point.timestamp_s;
    }
  }

  const auto event_message = messages_.find("EV");
  const auto event_fields = field_name_to_index_.find("EV");
  if (event_message != messages_.end() && event_fields != field_name_to_index_.end()) {
    const auto time_index = event_fields->second.find("TimeUS");
    const auto id_index = event_fields->second.find("Id");
    if (time_index != event_fields->second.end() && id_index != event_fields->second.end()) {
      std::optional<double> armed_time;
      for (const auto& [instance, event_data] : event_message->second) {
        static_cast<void>(instance);
        if (time_index->second >= event_data.size() || id_index->second >= event_data.size()) {
          continue;
        }
        const auto& times = event_data[time_index->second].second;
        const auto& ids = event_data[id_index->second].second;
        const size_t count = std::min(times.size(), ids.size());
        for (size_t index = 0; index < count; ++index) {
          const int id = static_cast<int>(std::llround(ids[index]));
          if ((id == 10 || id == 15) && (!armed_time.has_value() || times[index] < *armed_time)) {
            armed_time = times[index];
          }
        }
      }
      if (armed_time.has_value()) {
        return armed_time;
      }
    }
  }

  std::optional<double> first_time;
  for (const auto& [message_name, instances] : messages_) {
    static_cast<void>(message_name);
    for (const auto& [instance, message_data] : instances) {
      static_cast<void>(instance);
      const auto time_field = std::find_if(
          message_data.begin(), message_data.end(), [](const auto& field) { return field.first == "TimeUS"; });
      if (time_field == message_data.end()) {
        continue;
      }
      for (const double timestamp : time_field->second) {
        if (std::isfinite(timestamp) && (!first_time.has_value() || timestamp < *first_time)) {
          first_time = timestamp;
        }
      }
    }
  }
  return first_time;
}

std::optional<double> ApmBinLog::lastTimestampSeconds() const {
  std::optional<double> last_time;
  for (const auto& [message_name, instances] : messages_) {
    static_cast<void>(message_name);
    for (const auto& [instance, message_data] : instances) {
      static_cast<void>(instance);
      const auto time_field = std::find_if(
          message_data.begin(), message_data.end(), [](const auto& field) { return field.first == "TimeUS"; });
      if (time_field == message_data.end()) {
        continue;
      }
      for (const double timestamp : time_field->second) {
        if (std::isfinite(timestamp) && (!last_time.has_value() || timestamp > *last_time)) {
          last_time = timestamp;
        }
      }
    }
  }
  return last_time;
}

std::string ApmBinLog::messageDescription(const std::string& message) const {
  const auto description = message_descriptions_.find(message);
  return description == message_descriptions_.end() ? std::string{} : description->second;
}

std::string ApmBinLog::fieldDescription(const std::string& message, const std::string& field) const {
  const auto message_description = field_descriptions_.find(message);
  if (message_description == field_descriptions_.end()) {
    return {};
  }
  const auto description = message_description->second.find(field);
  return description == message_description->second.end() ? std::string{} : description->second;
}

APMSemanticInfo ApmBinLog::semanticInfo(const std::string& message, int instance, const std::string& field) const {
  return semantic_resolver_ == nullptr ? APMSemanticInfo{} : semantic_resolver_->resolve(message, instance, field);
}

std::string ApmBinLog::fieldUnit(const std::string& message, const std::string& field) const {
  const auto message_id = message_name_to_id_.find(message);
  const auto message_fields = field_name_to_index_.find(message);
  if (message_id == message_name_to_id_.end() || message_fields == field_name_to_index_.end() ||
      !has_format_units_[message_id->second]) {
    return {};
  }
  const auto field_index = message_fields->second.find(field);
  if (field_index == message_fields->second.end() ||
      field_index->second >= sizeof(format_units_[message_id->second].units)) {
    return {};
  }
  const char unit_id = format_units_[message_id->second].units[field_index->second];
  const auto unit = units_.find(unit_id);
  return unit == units_.end() ? std::string{} : unit->second;
}

std::string ApmBinLog::sanitizedFieldName(const std::string& field) const {
  return sanitizeComponent(field, true);
}

std::string ApmBinLog::displayFieldName(const std::string& message, int instance, const std::string& field) const {
  std::string display_name = sanitizedFieldName(field);
  const APMSemanticInfo semantics = semanticInfo(message, instance, field);
  if (!semantics.display_suffix.empty()) {
    display_name += " " + sanitizeComponent(semantics.display_suffix, true);
  }
  const std::string unit = fieldUnit(message, field);
  if (!unit.empty()) {
    display_name += " [" + sanitizeComponent(unit, true) + "]";
  }
  return display_name;
}

int64_t ApmBinLog::parameterTimestampNs() const {
  std::optional<double> earliest;
  for (const auto& [message_name, instances] : messages_) {
    const auto message_fields = field_name_to_index_.find(message_name);
    if (message_fields == field_name_to_index_.end()) {
      continue;
    }
    const auto time_index = message_fields->second.find("TimeUS");
    if (time_index == message_fields->second.end()) {
      continue;
    }
    for (const auto& [instance, data] : instances) {
      static_cast<void>(instance);
      if (time_index->second >= data.size() || data[time_index->second].second.empty()) {
        continue;
      }
      const double timestamp = data[time_index->second].second.front();
      if (!earliest.has_value() || timestamp < *earliest) {
        earliest = timestamp;
      }
    }
  }
  return earliest.has_value() ? secondsToNanoseconds(*earliest) : secondsToNanoseconds(300.0);
}

double ApmBinLog::fileFirstTimeSeconds() const {
  return file_first_time_s_;
}

double ApmBinLog::gpsTimeOffsetSeconds() const {
  return time_offset_s_;
}

}  // namespace pj_app::apbin
