// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <memory>
#include <pj_base/sdk/data_source_patterns.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "apm_bin_log.h"
#include "apm_markers.h"

namespace pj_app::apbin {

class ApmBinDialog;

/// PJ4 file-source adapter for ArduPilot DataFlash BIN logs.
///
/// Decoding happens in loadConfig(), before the embedded configuration dialog,
/// so the same decoded state can drive the parameter/status tables and the
/// subsequent datastore import. importData() never reparses an unchanged file.
class ApmBinSource final : public PJ::FileSourceBase {
 public:
  ApmBinSource();
  ~ApmBinSource() override;

  ApmBinSource(const ApmBinSource&) = delete;
  ApmBinSource& operator=(const ApmBinSource&) = delete;

  uint64_t extraCapabilities() const override {
    return PJ::kCapabilityDirectIngest | PJ::kCapabilityHasDialog;
  }

  PJ_borrowed_dialog_t getDialog() override;
  std::string saveConfig() const override;
  PJ::Status loadConfig(std::string_view config_json) override;
  PJ::Status importData() override;

  [[nodiscard]] const ApmBinLog& log() const {
    return *log_;
  }

  [[nodiscard]] const MarkerOptions& markerOptions() const {
    return marker_options_;
  }

  void setMarkerOptions(MarkerOptions options) {
    marker_options_ = std::move(options);
  }

  /// Alignment applied to published scalar and marker timestamps.
  [[nodiscard]] double alignmentShiftSeconds() const;
  [[nodiscard]] PJ::Timestamp alignmentShiftNanoseconds() const;

 private:
  PJ::Status publish();
  PJ::Status publishParameters();
  PJ::Status publishMessages();
  PJ::Status publishEvents();
  PJ::Status publishMarkerOverlay();
  [[nodiscard]] PJ::Timestamp outputTimestamp(double source_seconds) const;

  std::unique_ptr<ApmBinLog> log_;
  std::unique_ptr<ApmBinDialog> dialog_;
  MarkerOptions marker_options_;
};

}  // namespace pj_app::apbin
