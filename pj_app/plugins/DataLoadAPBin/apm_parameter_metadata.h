// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <map>
#include <string>

/// Documentation attached to one ArduPilot parameter in the bundled XML.
struct APMParameterMetadata {
  std::string human_name;
  std::string units;
  std::string description;
  std::string range;
  std::string options;
  std::map<std::string, std::string> value_descriptions;
};

using APMParameterMetadataMap = std::map<std::string, APMParameterMetadata>;

/// Lazily parses and caches Copter/Plane parameter documentation resources.
const APMParameterMetadataMap& getAPMParameterMetadata();
