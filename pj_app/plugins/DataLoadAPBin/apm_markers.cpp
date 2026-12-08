// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#include "apm_markers.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pj_app::apbin {

namespace {

constexpr size_t kMaxMarkerLabelBytes = 96;

PJ::Timestamp toTimestamp(double seconds) {
  const long double nanoseconds = static_cast<long double>(seconds) * 1'000'000'000.0L;
  if (nanoseconds >= static_cast<long double>(std::numeric_limits<PJ::Timestamp>::max())) {
    return std::numeric_limits<PJ::Timestamp>::max();
  }
  if (nanoseconds <= static_cast<long double>(std::numeric_limits<PJ::Timestamp>::min())) {
    return std::numeric_limits<PJ::Timestamp>::min();
  }
  return static_cast<PJ::Timestamp>(std::llround(nanoseconds));
}

PJ::Timestamp shiftedTimestamp(double seconds, PJ::Timestamp shift_ns) {
  const PJ::Timestamp raw = toTimestamp(seconds);
  if (shift_ns > 0 && raw > std::numeric_limits<PJ::Timestamp>::max() - shift_ns) {
    return std::numeric_limits<PJ::Timestamp>::max();
  }
  if (shift_ns < 0 && raw < std::numeric_limits<PJ::Timestamp>::min() - shift_ns) {
    return std::numeric_limits<PJ::Timestamp>::min();
  }
  return raw + shift_ns;
}

PJ::sdk::ColorRGBA color(std::string_view hex, uint8_t alpha = 255) {
  if (hex.size() != 7 || hex.front() != '#') {
    return {80, 140, 255, alpha};
  }
  const auto byte_at = [hex](size_t index) {
    const char high = hex[index];
    const char low = hex[index + 1];
    const auto nibble = [](char character) -> uint8_t {
      if (character >= '0' && character <= '9') {
        return static_cast<uint8_t>(character - '0');
      }
      if (character >= 'a' && character <= 'f') {
        return static_cast<uint8_t>(character - 'a' + 10);
      }
      if (character >= 'A' && character <= 'F') {
        return static_cast<uint8_t>(character - 'A' + 10);
      }
      return 0;
    };
    return static_cast<uint8_t>((nibble(high) << 4) | nibble(low));
  };
  return {byte_at(1), byte_at(3), byte_at(5), alpha};
}

std::string truncateUtf8(std::string value, size_t max_bytes) {
  if (value.size() <= max_bytes) {
    return value;
  }
  size_t end = max_bytes;
  while (end > 0 && (static_cast<unsigned char>(value[end]) & 0xC0) == 0x80) {
    --end;
  }
  value.resize(end);
  value += "...";
  return value;
}

std::string copterModeName(int mode) {
  switch (mode) {
    case 0:
      return "STABILIZE";
    case 1:
      return "ACRO";
    case 2:
      return "ALT_HOLD";
    case 3:
      return "AUTO";
    case 4:
      return "GUIDED";
    case 5:
      return "LOITER";
    case 6:
      return "RTL";
    case 7:
      return "CIRCLE";
    case 9:
      return "LAND";
    case 11:
      return "DRIFT";
    case 13:
      return "SPORT";
    case 14:
      return "FLIP";
    case 15:
      return "AUTOTUNE";
    case 16:
      return "POSHOLD";
    case 17:
      return "BRAKE";
    case 18:
      return "THROW";
    case 19:
      return "AVOID_ADSB";
    case 20:
      return "GUIDED_NOGPS";
    case 21:
      return "SMART_RTL";
    case 22:
      return "FLOWHOLD";
    case 23:
      return "FOLLOW";
    case 24:
      return "ZIGZAG";
    case 25:
      return "SYSTEMID";
    case 26:
      return "AUTOROTATE";
    case 27:
      return "AUTO_RTL";
    case 28:
      return "TURTLE";
    case 29:
      return "FOLLOWPOD";
    case 30:
      return "AUTO_ATTACK_C";
    default:
      return "UNKNOWN (" + std::to_string(mode) + ")";
  }
}

std::string planeModeName(int mode) {
  switch (mode) {
    case 0:
      return "MANUAL";
    case 1:
      return "CIRCLE";
    case 2:
      return "STABILIZE";
    case 3:
      return "TRAINING";
    case 4:
      return "ACRO";
    case 5:
      return "FLY_BY_WIRE_A";
    case 6:
      return "FLY_BY_WIRE_B";
    case 7:
      return "CRUISE";
    case 8:
      return "AUTOTUNE";
    case 10:
      return "AUTO";
    case 11:
      return "RTL";
    case 12:
      return "LOITER";
    case 13:
      return "TAKEOFF";
    case 14:
      return "AVOID_ADSB";
    case 15:
      return "GUIDED";
    case 16:
      return "INITIALISING";
    case 17:
      return "QSTABILIZE";
    case 18:
      return "QHOVER";
    case 19:
      return "QLOITER";
    case 20:
      return "QLAND";
    case 21:
      return "QRTL";
    case 22:
      return "QAUTOTUNE";
    case 23:
      return "QACRO";
    case 24:
      return "THERMAL";
    case 25:
      return "LOITER_ALT_QLAND";
    case 30:
      return "AUTO_ATTACK_P";
    default:
      return "UNKNOWN (" + std::to_string(mode) + ")";
  }
}

PJ::sdk::ColorRGBA copterModeColor(int mode) {
  switch (mode) {
    case 0:
      return color("#2E86C1");
    case 1:
      return color("#2471A3");
    case 2:
      return color("#1E8449");
    case 3:
      return color("#28B463");
    case 4:
      return color("#17A589");
    case 5:
      return color("#52BE80");
    case 6:
      return color("#D68910");
    case 7:
      return color("#3498DB");
    case 9:
      return color("#7F8C8D");
    case 11:
      return color("#2874A6");
    case 13:
      return color("#1F618D");
    case 14:
      return color("#C0392B");
    case 15:
      return color("#7D3C98");
    case 16:
      return color("#239B56");
    case 17:
      return color("#B9770E");
    case 18:
      return color("#CA6F1E");
    case 19:
      return color("#B7950B");
    case 20:
      return color("#138D75");
    case 21:
      return color("#A04000");
    case 22:
      return color("#1ABC9C");
    case 23:
      return color("#16A085");
    case 24:
      return color("#2ECC71");
    case 25:
      return color("#8E44AD");
    case 26:
      return color("#D35400");
    case 27:
      return color("#BA4A00");
    case 28:
      return color("#A93226");
    case 29:
      return color("#117864");
    case 30:
      return color("#922B21");
    default:
      return color("#566573");
  }
}

PJ::sdk::ColorRGBA planeModeColor(int mode) {
  switch (mode) {
    case 0:
      return color("#2E86C1");
    case 1:
      return color("#3498DB");
    case 2:
      return color("#1E8449");
    case 3:
      return color("#7F8C8D");
    case 4:
      return color("#2471A3");
    case 5:
      return color("#28B463");
    case 6:
      return color("#2ECC71");
    case 7:
      return color("#17A589");
    case 8:
      return color("#7D3C98");
    case 10:
      return color("#138D75");
    case 11:
      return color("#D68910");
    case 12:
      return color("#52BE80");
    case 13:
      return color("#A04000");
    case 14:
      return color("#B7950B");
    case 15:
      return color("#117864");
    case 16:
      return color("#566573");
    case 17:
      return color("#239B56");
    case 18:
      return color("#1ABC9C");
    case 19:
      return color("#16A085");
    case 20:
      return color("#CA6F1E");
    case 21:
      return color("#BA4A00");
    case 22:
      return color("#8E44AD");
    case 23:
      return color("#1F618D");
    case 24:
      return color("#D35400");
    case 25:
      return color("#B9770E");
    case 30:
      return color("#922B21");
    default:
      return color("#566573");
  }
}

bool hasParameter(const ApmBinLog& log, std::string_view name) {
  return std::ranges::any_of(log.parameters(), [name](const Parameter& parameter) { return parameter.name == name; });
}

void appendModeRegions(
    const ApmBinLog& log, VehicleProfile profile, PJ::Timestamp time_shift_ns, MarkerBuildResult& result) {
  const auto mode_message = log.messages().find("MODE");
  if (mode_message == log.messages().end()) {
    return;
  }
  const auto log_end = log.lastTimestampSeconds();
  for (const auto& [instance, data] : mode_message->second) {
    static_cast<void>(instance);
    const auto time_field =
        std::find_if(data.begin(), data.end(), [](const auto& field) { return field.first == "TimeUS"; });
    auto mode_field =
        std::find_if(data.begin(), data.end(), [](const auto& field) { return field.first == "ModeNum"; });
    if (mode_field == data.end()) {
      mode_field = std::find_if(data.begin(), data.end(), [](const auto& field) { return field.first == "Mode"; });
    }
    if (time_field == data.end() || mode_field == data.end()) {
      continue;
    }

    std::optional<int> current_mode;
    std::optional<double> segment_start;
    const size_t sample_count = std::min(time_field->second.size(), mode_field->second.size());
    for (size_t index = 0; index < sample_count; ++index) {
      const double timestamp = time_field->second[index];
      const double raw_mode = mode_field->second[index];
      if (!std::isfinite(timestamp) || !std::isfinite(raw_mode)) {
        continue;
      }
      const int mode = static_cast<int>(std::llround(raw_mode));
      if (!current_mode.has_value() || mode != *current_mode) {
        if (current_mode.has_value() && segment_start.has_value()) {
          PJ::sdk::PlotMarker marker;
          marker.kind = PJ::sdk::MarkerKind::kRegion;
          marker.t_start = shiftedTimestamp(*segment_start, time_shift_ns);
          marker.t_end = shiftedTimestamp(timestamp, time_shift_ns);
          marker.label =
              profile == VehicleProfile::kPlane ? planeModeName(*current_mode) : copterModeName(*current_mode);
          marker.description = "ArduPilot mode " + std::to_string(*current_mode);
          marker.category = "apm_mode";
          marker.color =
              profile == VehicleProfile::kPlane ? planeModeColor(*current_mode) : copterModeColor(*current_mode);
          marker.metadata = {
              {.key = "mode", .value = std::to_string(*current_mode)},
              {.key = "vehicle_profile", .value = profile == VehicleProfile::kPlane ? "plane" : "copter"},
          };
          result.markers.markers.push_back(std::move(marker));
          ++result.counts.mode_regions;
        }
        current_mode = mode;
        segment_start = timestamp;
      }
    }

    if (current_mode.has_value() && segment_start.has_value()) {
      double segment_end = log_end.value_or(*segment_start);
      if (segment_end <= *segment_start) {
        segment_end = *segment_start + 1e-6;
      }
      PJ::sdk::PlotMarker marker;
      marker.kind = PJ::sdk::MarkerKind::kRegion;
      marker.t_start = shiftedTimestamp(*segment_start, time_shift_ns);
      marker.t_end = shiftedTimestamp(segment_end, time_shift_ns);
      marker.label = profile == VehicleProfile::kPlane ? planeModeName(*current_mode) : copterModeName(*current_mode);
      marker.description = "ArduPilot mode " + std::to_string(*current_mode);
      marker.category = "apm_mode";
      marker.color = profile == VehicleProfile::kPlane ? planeModeColor(*current_mode) : copterModeColor(*current_mode);
      marker.metadata = {
          {.key = "mode", .value = std::to_string(*current_mode)},
          {.key = "vehicle_profile", .value = profile == VehicleProfile::kPlane ? "plane" : "copter"},
      };
      result.markers.markers.push_back(std::move(marker));
      ++result.counts.mode_regions;
    }
  }
}

PJ::sdk::MarkerSeverity severityFor(TextKind kind) {
  switch (kind) {
    case TextKind::kError:
      return PJ::sdk::MarkerSeverity::kError;
    case TextKind::kWarning:
      return PJ::sdk::MarkerSeverity::kWarning;
    case TextKind::kEvent:
    case TextKind::kInfo:
      return PJ::sdk::MarkerSeverity::kInfo;
  }
  return PJ::sdk::MarkerSeverity::kInfo;
}

void appendTextEvents(
    const ApmBinLog& log, const MarkerOptions& options, PJ::Timestamp time_shift_ns, MarkerBuildResult& result) {
  for (std::size_t event_index = 0; event_index < log.allTextEvents().size(); ++event_index) {
    const TextPoint& event = log.allTextEvents()[event_index];
    if (!std::isfinite(event.timestamp_s) || !isApmEventEnabled(event.kind, options)) {
      continue;
    }
    PJ::sdk::PlotMarker marker;
    marker.kind = PJ::sdk::MarkerKind::kEvent;
    marker.t_start = shiftedTimestamp(event.timestamp_s, time_shift_ns);
    marker.severity = severityFor(event.kind);
    marker.label = truncateUtf8(event.text, kMaxMarkerLabelBytes);
    marker.description = event.text;
    marker.category = "apm_" + event.source;
    if (event.kind == TextKind::kEvent) {
      marker.color = color("#6C5CE7");
    }
    marker.metadata = {
        {.key = "source", .value = event.source},
        {.key = "event_key", .value = apmEventKey(event_index, event)},
        {.key = "text_kind",
         .value = event.kind == TextKind::kError     ? "error"
                  : event.kind == TextKind::kWarning ? "warning"
                  : event.kind == TextKind::kEvent   ? "event"
                                                     : "info"},
    };
    result.markers.markers.push_back(std::move(marker));
    switch (event.kind) {
      case TextKind::kError:
        ++result.counts.errors;
        break;
      case TextKind::kWarning:
        ++result.counts.warnings;
        break;
      case TextKind::kEvent:
        ++result.counts.events;
        break;
      case TextKind::kInfo:
        ++result.counts.info_messages;
        break;
    }
  }
}

}  // namespace

bool isApmEventEnabled(TextKind kind, const MarkerOptions& options) {
  switch (kind) {
    case TextKind::kError:
      return options.show_errors;
    case TextKind::kWarning:
      return options.show_warnings;
    case TextKind::kEvent:
      return options.show_events;
    case TextKind::kInfo:
      return options.show_info_messages;
  }
  return false;
}

std::string apmEventKey(std::size_t event_index, const TextPoint& event) {
  return "apm:" + std::to_string(event_index) + ":" + event.source + ":" +
         std::to_string(std::llround(event.timestamp_s * 1.e6));
}

VehicleProfile resolveVehicleProfile(const ApmBinLog& log, VehicleProfile requested_profile) {
  if (requested_profile != VehicleProfile::kAuto) {
    return requested_profile;
  }
  if (hasParameter(log, "FRAME_CLASS") || hasParameter(log, "MOT_THST_HOVER") || hasParameter(log, "ATC_RAT_RLL_P")) {
    if (!hasParameter(log, "ARSPD_TYPE") && !hasParameter(log, "TKOFF_THR_MINACC") && !hasParameter(log, "Q_ENABLE")) {
      return VehicleProfile::kCopter;
    }
  }
  if (hasParameter(log, "ARSPD_TYPE") || hasParameter(log, "TKOFF_THR_MINACC") || hasParameter(log, "Q_ENABLE") ||
      hasParameter(log, "PTCH2SRV_P")) {
    return VehicleProfile::kPlane;
  }
  return VehicleProfile::kCopter;
}

MarkerBuildResult buildApmPlotMarkers(const ApmBinLog& log, const MarkerOptions& options, PJ::Timestamp time_shift_ns) {
  MarkerBuildResult result;
  result.resolved_profile = resolveVehicleProfile(log, options.vehicle_profile);
  if (options.show_mode_regions) {
    appendModeRegions(log, result.resolved_profile, time_shift_ns, result);
  }
  appendTextEvents(log, options, time_shift_ns, result);
  return result;
}

}  // namespace pj_app::apbin
