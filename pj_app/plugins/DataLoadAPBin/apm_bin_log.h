// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QString>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "apm_semantic_resolver.h"
#include "logformat.h"

namespace pj_app::apbin {

/// A field value vector paired with the field's stable ArduPilot label.
using MessageData = std::vector<std::pair<std::string, std::vector<double>>>;

/// Decoded samples for one message instance. An empty map key means that the
/// message format does not expose an instance field.
using InstanceMap = std::map<int8_t, MessageData>;

/// One status-text record from an ArduPilot MSG message.
struct StatusRecord {
  uint64_t timestamp_us = 0;
  uint8_t severity = 0;
  std::string text;
};

/// Semantic class used to select and color APM timeline annotations.
enum class TextKind {
  kInfo,
  kEvent,
  kWarning,
  kError,
};

/// One named text event derived from EV, ERR, or MSG records.
struct TextPoint {
  double timestamp_s = 0.0;
  std::string text;
  TextKind kind = TextKind::kInfo;
  std::string source;
};

/// File-level facts shown by the plugin dialog and useful in diagnostics.
struct LoadInfo {
  QString file_name;
  QString file_path;
  qint64 file_size = 0;
  qint64 elapsed_ms = 0;
  uint32_t bytes_skipped = 0;
  uint32_t messages_skipped = 0;
  uint32_t messages_read = 0;
  size_t message_instances = 0;
  size_t message_types = 0;
  double file_first_time_s = 0.0;
  double gps_time_offset_s = 0.0;
  bool gps_synchronized = false;
  double flight_start_s = 0.0;
  double start_plot_time_s = 0.0;
  double time_offset_s = 0.0;
};

/// Result of decoding one ArduPilot DataFlash log into PJ4-independent values.
///
/// The decoder intentionally separates reading from publication. The source
/// plugin can therefore decorate its configuration dialog from the same decode
/// that is later written to the PJ4 datastore, without parsing the file twice.
class ApmBinLog {
 public:
  ApmBinLog();
  ~ApmBinLog();

  ApmBinLog(const ApmBinLog&) = delete;
  ApmBinLog& operator=(const ApmBinLog&) = delete;

  /// Decode `path`, replacing all previous log state.
  /// @return An empty string on success, otherwise a user-facing error.
  std::string parse(const QString& path);

  /// Whether the most recent parse produced at least one FMT record.
  [[nodiscard]] bool valid() const {
    return format_count_ > 0;
  }

  [[nodiscard]] const QString& filePath() const {
    return info_.file_path;
  }

  [[nodiscard]] const LoadInfo& info() const {
    return info_;
  }

  [[nodiscard]] const std::vector<Parameter>& parameters() const {
    return parameters_;
  }

  [[nodiscard]] const std::vector<StatusRecord>& statusRecords() const {
    return status_records_;
  }

  [[nodiscard]] const std::map<std::string, InstanceMap>& messages() const {
    return messages_;
  }

  /// Whether a message format declares an instance field through FMTU.
  [[nodiscard]] bool messageHasInstance(const std::string& message) const;

  /// Field index of the instance byte, or -1 when the message has no instance.
  [[nodiscard]] int messageInstanceIndex(const std::string& message) const;

  /// Description of a message type from the bundled ArduPilot LogMessages XML.
  [[nodiscard]] std::string messageDescription(const std::string& message) const;

  /// Description of a message field from the bundled LogMessages XML.
  [[nodiscard]] std::string fieldDescription(const std::string& message, const std::string& field) const;

  /// Semantic label and tooltip for a field, derived from decoded parameters.
  [[nodiscard]] APMSemanticInfo semanticInfo(const std::string& message, int instance, const std::string& field) const;

  /// Unit declared by FMTU/UNIT for a field, or an empty string.
  [[nodiscard]] std::string fieldUnit(const std::string& message, const std::string& field) const;

  /// Field name exposed to PJ4. Semantic suffix and unit are appended because
  /// the SDK data-source write surface carries names, not per-field tooltips.
  [[nodiscard]] std::string displayFieldName(const std::string& message, int instance, const std::string& field) const;

  /// Numeric parameter values at the first decoded message timestamp.
  [[nodiscard]] int64_t parameterTimestampNs() const;

  /// Earliest decoded TimeUS before GPS synchronization or source alignment.
  [[nodiscard]] double fileFirstTimeSeconds() const;

  /// GPS-derived offset added to the file clock, or zero without GPS sync.
  [[nodiscard]] double gpsTimeOffsetSeconds() const;

  /// Text events in timestamp order, used by the combined event stream.
  [[nodiscard]] const std::vector<TextPoint>& allTextEvents() const {
    return all_text_events_;
  }

  /// First ARMED/AUTO_ARMED event, or the first message timestamp when EV is absent.
  [[nodiscard]] std::optional<double> flightStartTimeSeconds() const;

  /// Last timestamp across all decoded messages.
  [[nodiscard]] std::optional<double> lastTimestampSeconds() const;

 private:
  static constexpr size_t kMaxFormats = 256;
  struct Private;
  std::unique_ptr<Private> d_;

  void reset();
  bool parseLogMessagesResources();
  void applyMultipliers();
  void applyTimeSync();
  void collectTextEvents();
  void buildLoadInfo();
  [[nodiscard]] std::string sanitizedFieldName(const std::string& field) const;

  std::array<bool, kMaxFormats> has_format_{};
  std::array<bool, kMaxFormats> has_format_units_{};
  std::array<bool, kMaxFormats> has_instance_{};
  std::array<int, kMaxFormats> instance_index_{};
  std::array<uint32_t, kMaxFormats> instance_offset_{};
  std::array<log_Format, kMaxFormats> formats_{};
  std::array<log_Format_Units, kMaxFormats> format_units_{};
  std::array<std::string, kMaxFormats> message_id_to_name_{};
  std::map<std::string, uint8_t> message_name_to_id_;
  std::map<std::string, std::map<std::string, uint8_t>> field_name_to_index_;
  std::map<char, double> multipliers_;
  std::map<char, std::string> units_;

  std::map<std::string, InstanceMap> messages_;
  std::vector<Parameter> parameters_;
  std::vector<StatusRecord> status_records_;
  std::vector<TextPoint> all_text_events_;
  std::map<std::string, std::string> message_descriptions_;
  std::map<std::string, std::map<std::string, std::string>> field_descriptions_;
  std::unique_ptr<APMSemanticResolver> semantic_resolver_;

  LoadInfo info_;
  size_t format_count_ = 0;
  double file_first_time_s_ = 0.0;
  double start_plot_time_s_ = 0.0;
  double time_offset_s_ = 0.0;
};

}  // namespace pj_app::apbin
