// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "logformat.h"

/// Display hint and explanation derived from one message field and parameters.
struct APMSemanticInfo {
  std::string display_suffix;
  std::string tooltip;

  std::vector<std::string> functions;
  std::vector<std::string> related_parameters;
  std::unordered_map<std::string, std::string> properties;
};

/// Resolves GPS/IMU/compass/barometer instances and RC channel functions.
class APMSemanticResolver {
 public:
  explicit APMSemanticResolver(const std::vector<Parameter>& parameters);

  APMSemanticInfo resolve(const std::string& message, int instance, const std::string& field) const;

 private:
  const std::vector<Parameter>& _parameters;
};
