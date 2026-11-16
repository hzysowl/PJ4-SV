// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <cstddef>

#include "apm_bin_log.h"
#include "pj_base/builtin/plot_markers.hpp"

namespace pj_app::apbin {

/// Vehicle interpretation used by the APM mode-number to name/color tables.
enum class VehicleProfile {
  kAuto,
  kCopter,
  kPlane,
};

/// User-selected annotation classes written into the dataset-level marker set.
struct MarkerOptions {
  bool align_to_flight_start = true;
  bool show_mode_regions = true;
  bool show_events = true;
  bool show_warnings = true;
  bool show_errors = true;
  bool show_info_messages = false;
  VehicleProfile vehicle_profile = VehicleProfile::kAuto;
};

struct MarkerCounts {
  size_t mode_regions = 0;
  size_t events = 0;
  size_t warnings = 0;
  size_t errors = 0;
  size_t info_messages = 0;
};

struct MarkerBuildResult {
  PJ::sdk::PlotMarkers markers;
  MarkerCounts counts;
  VehicleProfile resolved_profile = VehicleProfile::kCopter;
};

/// Select the mode name/color table from parameters when the user chose Auto.
[[nodiscard]] VehicleProfile resolveVehicleProfile(const ApmBinLog& log, VehicleProfile requested_profile);

/// Build the dataset-scope PlotMarkers set consumed by PJ4's marker overlay.
///
/// `time_shift_ns` is the same alignment shift used for scalar records, so mode
/// regions and event markers land on exactly the same display axis as curves.
[[nodiscard]] MarkerBuildResult buildApmPlotMarkers(
    const ApmBinLog& log, const MarkerOptions& options, PJ::Timestamp time_shift_ns);

}  // namespace pj_app::apbin
