// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#include "apm_semantic_resolver.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <sstream>

#include "apm_parameter_metadata.h"

namespace {
const Parameter* find_parameter(const std::vector<Parameter>& parameters, const std::string& name) {
  const auto it = std::find_if(
      parameters.begin(), parameters.end(), [&name](const Parameter& parameter) { return parameter.name == name; });
  return it == parameters.end() ? nullptr : &(*it);
}

std::string format_value(double value) {
  std::ostringstream stream;
  stream << std::setprecision(12) << value;
  return stream.str();
}

bool value_matches(double value, int expected) {
  return std::abs(value - static_cast<double>(expected)) < 1e-9;
}

int channel_number_from_field(const std::string& field_name) {
  if (field_name.size() < 2 || field_name.front() != 'C') {
    return -1;
  }

  char* end = nullptr;
  const long channel = std::strtol(field_name.c_str() + 1, &end, 10);
  if (end == field_name.c_str() + 1 || *end != '\0' || channel < 1 || channel > 32) {
    return -1;
  }
  return static_cast<int>(channel);
}

std::string parameter_value_description(
    const APMParameterMetadataMap& metadata, const std::string& parameter_name, double value) {
  const auto metadata_it = metadata.find(parameter_name);
  if (metadata_it == metadata.end()) {
    return {};
  }

  for (const auto& [code, description] : metadata_it->second.value_descriptions) {
    char* end = nullptr;
    const double code_value = std::strtod(code.c_str(), &end);
    if (end != code.c_str() && *end == '\0' && std::abs(code_value - value) < 1e-9) {
      return description;
    }
  }
  return {};
}

void add_unique(std::vector<std::string>& values, const std::string& value) {
  if (!value.empty() && std::find(values.begin(), values.end(), value) == values.end()) {
    values.push_back(value);
  }
}

std::string join_values(const std::vector<std::string>& values, const std::string& separator) {
  std::string text;
  for (size_t i = 0; i < values.size(); ++i) {
    if (i > 0) {
      text += separator;
    }
    text += values[i];
  }
  return text;
}

std::string join_lines(const std::vector<std::string>& lines) {
  return join_values(lines, "; ");
}

std::string make_tooltip(
    int channel, const std::vector<std::string>& functions, const std::vector<std::string>& parameter_values,
    const std::string& direction) {
  std::ostringstream stream;
  stream << (direction == "input" ? "RC Channel: " : "Output Channel: ") << channel;

  if (!functions.empty()) {
    stream << "\nFunction: " << join_values(functions, " + ");
  } else {
    stream << "\nFunction: none recorded";
  }

  if (!parameter_values.empty()) {
    stream << "\nSource: " << join_lines(parameter_values);
  }

  return stream.str();
}

struct ParameterMatch {
  const Parameter* parameter = nullptr;
  std::string name;
};

ParameterMatch find_parameter_from_names(
    const std::vector<Parameter>& parameters, const std::vector<std::string>& names) {
  for (const auto& name : names) {
    if (const Parameter* parameter = find_parameter(parameters, name)) {
      return {parameter, name};
    }
  }
  return {};
}

std::string indexed_parameter_name(const std::string& prefix, const std::string& suffix, int instance) {
  return prefix + (instance > 0 ? std::to_string(instance + 1) : std::string{}) + suffix;
}

std::string readable_value(const APMParameterMetadataMap& metadata, const std::string& parameter_name, double value) {
  const std::string description = parameter_value_description(metadata, parameter_name, value);
  if (description == "uBlox") {
    return "u-blox";
  }
  return description.empty() ? format_value(value) : description;
}

void append_source(
    std::vector<std::string>& sources, const ParameterMatch& parameter, const APMParameterMetadataMap& metadata) {
  if (parameter.parameter == nullptr) {
    return;
  }

  const std::string raw_value = format_value(parameter.parameter->value);
  const std::string value = readable_value(metadata, parameter.name, parameter.parameter->value);
  sources.push_back(parameter.name + " = " + raw_value + (value == raw_value ? std::string{} : " (" + value + ")"));
}

std::string make_instance_tooltip(
    const std::string& title, int instance, const std::vector<std::string>& details,
    const std::vector<std::string>& sources) {
  std::ostringstream stream;
  stream << title << " Instance: " << std::max(0, instance);
  for (const auto& detail : details) {
    stream << "\n" << detail;
  }
  if (!sources.empty()) {
    stream << "\nSource: ";
    for (size_t i = 0; i < sources.size(); ++i) {
      if (i > 0) {
        stream << "; ";
      }
      stream << sources[i];
    }
  }
  return stream.str();
}
}  // namespace

APMSemanticResolver::APMSemanticResolver(const std::vector<Parameter>& parameters) : _parameters(parameters) {}

APMSemanticInfo APMSemanticResolver::resolve(const std::string& message, int instance, const std::string& field) const {
  APMSemanticInfo result;
  const bool is_input = message == "RCIN" || message == "RCI2" || message == "RCIN2";
  const bool is_output = message == "RCOU" || message == "RCO2" || message == "RCO3";
  const int channel = channel_number_from_field(field);

  if (!is_input && !is_output) {
    const auto& metadata = getAPMParameterMetadata();
    const int sensor_instance = std::max(0, instance);
    std::vector<std::string> details;
    std::vector<std::string> sources;

    if (message == "GPS") {
      const int gps_number = sensor_instance + 1;
      const ParameterMatch type_parameter = find_parameter_from_names(
          _parameters, {sensor_instance == 0 ? "GPS_TYPE" : "GPS_TYPE" + std::to_string(gps_number),
                        "GPS" + std::to_string(gps_number) + "_TYPE"});
      const std::string type = type_parameter.parameter == nullptr
                                   ? "not recorded"
                                   : readable_value(metadata, type_parameter.name, type_parameter.parameter->value);
      details.push_back("Type: " + type);
      if (type_parameter.parameter != nullptr) {
        result.functions.push_back(type);
        result.related_parameters.push_back(type_parameter.name);
        append_source(sources, type_parameter, metadata);
        result.display_suffix = "[" + type + "]";
      }

      const ParameterMatch primary_parameter = find_parameter_from_names(_parameters, {"GPS_PRIMARY"});
      if (primary_parameter.parameter != nullptr) {
        const bool is_primary = value_matches(primary_parameter.parameter->value, sensor_instance);
        details.push_back(std::string("Role: ") + (is_primary ? "Primary" : "Secondary"));
        result.related_parameters.push_back(primary_parameter.name);
        append_source(sources, primary_parameter, metadata);
      }

      result.properties["sensor"] = "GPS";
      result.properties["instance"] = std::to_string(sensor_instance);
      result.tooltip = make_instance_tooltip("GPS", sensor_instance, details, sources);
    } else if (message == "MAG") {
      const int priority = sensor_instance + 1;
      const ParameterMatch device_parameter =
          find_parameter_from_names(_parameters, {"COMPASS_PRIO" + std::to_string(priority) + "_ID"});
      const std::string device =
          device_parameter.parameter == nullptr ? "not recorded" : format_value(device_parameter.parameter->value);
      details.push_back("Priority: " + std::to_string(priority));
      details.push_back("Device ID: " + device);
      result.functions.push_back("Priority " + std::to_string(priority));
      if (device_parameter.parameter != nullptr) {
        result.functions.push_back("Device " + device);
        result.related_parameters.push_back(device_parameter.name);
        append_source(sources, device_parameter, metadata);
      }
      if (device_parameter.parameter != nullptr) {
        result.display_suffix = "[Priority " + std::to_string(priority) + " / Device " + device + "]";
      }
      result.properties["sensor"] = "MAG";
      result.properties["instance"] = std::to_string(sensor_instance);
      result.tooltip = make_instance_tooltip("Compass", sensor_instance, details, sources);
    } else if (message == "BARO") {
      const int barometer_number = sensor_instance + 1;
      const ParameterMatch device_parameter =
          find_parameter_from_names(_parameters, {"BARO" + std::to_string(barometer_number) + "_DEVID"});
      const std::string device =
          device_parameter.parameter == nullptr ? "not recorded" : format_value(device_parameter.parameter->value);
      details.push_back("Device ID: " + device);
      if (device_parameter.parameter != nullptr) {
        result.functions.push_back("Device " + device);
        result.related_parameters.push_back(device_parameter.name);
        append_source(sources, device_parameter, metadata);
      }
      if (device_parameter.parameter != nullptr) {
        result.display_suffix = "[Device " + device + "]";
      }
      result.properties["sensor"] = "BARO";
      result.properties["instance"] = std::to_string(sensor_instance);
      result.tooltip = make_instance_tooltip("Barometer", sensor_instance, details, sources);
    } else if (message == "IMU") {
      const ParameterMatch accelerometer_parameter =
          find_parameter_from_names(_parameters, {indexed_parameter_name("INS_ACC", "_ID", sensor_instance)});
      const ParameterMatch gyroscope_parameter =
          find_parameter_from_names(_parameters, {indexed_parameter_name("INS_GYR", "_ID", sensor_instance)});
      const std::string accelerometer = accelerometer_parameter.parameter == nullptr
                                            ? "not recorded"
                                            : format_value(accelerometer_parameter.parameter->value);
      const std::string gyroscope = gyroscope_parameter.parameter == nullptr
                                        ? "not recorded"
                                        : format_value(gyroscope_parameter.parameter->value);
      details.push_back("Accelerometer ID: " + accelerometer);
      details.push_back("Gyroscope ID: " + gyroscope);
      std::vector<std::string> suffix_parts;
      if (accelerometer_parameter.parameter != nullptr) {
        suffix_parts.push_back("ACC " + accelerometer);
        result.related_parameters.push_back(accelerometer_parameter.name);
        append_source(sources, accelerometer_parameter, metadata);
      }
      if (gyroscope_parameter.parameter != nullptr) {
        suffix_parts.push_back("GYR " + gyroscope);
        result.related_parameters.push_back(gyroscope_parameter.name);
        append_source(sources, gyroscope_parameter, metadata);
      }

      const ParameterMatch enable_mask = find_parameter_from_names(_parameters, {"INS_ENABLE_MASK"});
      if (enable_mask.parameter != nullptr) {
        const uint32_t mask = static_cast<uint32_t>(std::lround(enable_mask.parameter->value));
        const bool used = sensor_instance < 32 && (mask & (uint32_t(1) << sensor_instance)) != 0;
        details.push_back(std::string("Used: ") + (used ? "Yes" : "No"));
        result.related_parameters.push_back(enable_mask.name);
        append_source(sources, enable_mask, metadata);
      }

      if (!suffix_parts.empty()) {
        result.display_suffix = "[" + join_values(suffix_parts, " / ") + "]";
      }
      result.properties["sensor"] = "IMU";
      result.properties["instance"] = std::to_string(sensor_instance);
      result.tooltip = make_instance_tooltip("IMU", sensor_instance, details, sources);
    }

    return result;
  }

  if (channel < 1) {
    return result;
  }

  const auto& metadata = getAPMParameterMetadata();
  std::vector<std::string> parameter_values;

  if (is_input) {
    struct InputMapping {
      const char* parameter_name;
      const char* function_name;
    };

    static const InputMapping input_mappings[] = {
        {"RCMAP_ROLL", "ROLL"}, {"RCMAP_PITCH", "PITCH"},     {"RCMAP_THROTTLE", "THROTTLE"},
        {"RCMAP_YAW", "YAW"},   {"RCMAP_FORWARD", "FORWARD"}, {"RCMAP_LATERAL", "LATERAL"},
    };

    for (const auto& mapping : input_mappings) {
      const Parameter* parameter = find_parameter(_parameters, mapping.parameter_name);
      if (parameter != nullptr && value_matches(parameter->value, channel)) {
        add_unique(result.functions, mapping.function_name);
        add_unique(result.related_parameters, mapping.parameter_name);
        parameter_values.push_back(mapping.parameter_name + std::string(" = ") + format_value(parameter->value));
      }
    }

    const Parameter* flight_mode_channel = find_parameter(_parameters, "FLTMODE_CH");
    if (flight_mode_channel != nullptr && value_matches(flight_mode_channel->value, channel)) {
      add_unique(result.functions, "FlightMode");
      add_unique(result.related_parameters, "FLTMODE_CH");
      parameter_values.push_back("FLTMODE_CH = " + format_value(flight_mode_channel->value));
    }

    const std::string option_name = "RC" + std::to_string(channel) + "_OPTION";
    const Parameter* option_parameter = find_parameter(_parameters, option_name);
    if (option_parameter != nullptr) {
      const std::string option_description =
          parameter_value_description(metadata, option_name, option_parameter->value);
      if (!value_matches(option_parameter->value, 0)) {
        add_unique(
            result.functions,
            option_description.empty() ? "Option " + format_value(option_parameter->value) : option_description);
        add_unique(result.related_parameters, option_name);
        parameter_values.push_back(option_name + " = " + format_value(option_parameter->value));
      }
    }

    result.display_suffix = result.functions.empty() ? std::string{} : "[" + join_values(result.functions, " + ") + "]";
    result.properties["direction"] = "input";
    result.properties["channel"] = std::to_string(channel);
    result.tooltip = make_tooltip(channel, result.functions, parameter_values, "input");
  } else {
    const std::string function_name = "SERVO" + std::to_string(channel) + "_FUNCTION";
    const Parameter* function_parameter = find_parameter(_parameters, function_name);
    if (function_parameter != nullptr) {
      const std::string function_description =
          parameter_value_description(metadata, function_name, function_parameter->value);
      add_unique(
          result.functions,
          function_description.empty() ? "Function " + format_value(function_parameter->value) : function_description);
      add_unique(result.related_parameters, function_name);
      parameter_values.push_back(function_name + " = " + format_value(function_parameter->value));
    }

    result.display_suffix = result.functions.empty() ? std::string{} : "[" + result.functions.front() + "]";
    result.properties["direction"] = "output";
    result.properties["channel"] = std::to_string(channel);
    result.tooltip = make_tooltip(channel, result.functions, parameter_values, "output");
  }

  return result;
}
