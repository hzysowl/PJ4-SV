// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#include "apm_bin_log.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QTemporaryDir>
#include <algorithm>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "apm_markers.h"
#include "apm_parameter_metadata.h"
#include "logformat.h"
#include "pj_base/builtin/plot_markers_codec.hpp"

namespace {

using Bytes = std::vector<uint8_t>;

template <typename T>
void append(Bytes& bytes, T value) {
  const auto* begin = reinterpret_cast<const uint8_t*>(&value);
  bytes.insert(bytes.end(), begin, begin + sizeof(T));
}

void appendFmt(
    Bytes& bytes, uint8_t id, uint8_t record_length, const char* name, const char* format, const char* labels) {
  bytes.push_back(HEAD_BYTE1);
  bytes.push_back(HEAD_BYTE2);
  bytes.push_back(LOG_FORMAT_MSG);
  log_Format message{};
  message.type = id;
  message.length = record_length;
  const auto copy_text = [](char* destination, size_t capacity, const char* source) {
    const size_t source_length = std::strlen(source);
    const size_t length = std::min(source_length, capacity);
    std::copy_n(source, length, destination);
    if (length < capacity) {
      destination[length] = '\0';
    }
  };
  copy_text(message.name, sizeof(message.name), name);
  copy_text(message.format, sizeof(message.format), format);
  copy_text(message.labels, sizeof(message.labels), labels);
  const auto* begin = reinterpret_cast<const uint8_t*>(&message);
  bytes.insert(bytes.end(), begin + LOG_PACKET_HEADER_LEN, begin + sizeof(message));
}

void appendHeader(Bytes& bytes, uint8_t id) {
  bytes.push_back(HEAD_BYTE1);
  bytes.push_back(HEAD_BYTE2);
  bytes.push_back(id);
}

void writeFixture(const QString& path) {
  Bytes bytes;
  appendFmt(bytes, 1, 24, "GPS", "QfffB", "TimeUS,GWk,GMS,NSats,Status");
  appendFmt(bytes, 2, 19, "ATT", "Qff", "TimeUS,Roll,Pitch");
  appendFmt(bytes, 3, 75, "MSG", "QZ", "TimeUS,Message");
  appendFmt(bytes, 4, 35, "PARM", "QNff", "TimeUS,Name,Value,Default");
  appendFmt(bytes, 5, 12, "EV", "QB", "TimeUS,Id");
  appendFmt(bytes, 6, 44, "FMTU", "QBNN", "TimeUS,Fmt,Units,Mult");
  appendFmt(bytes, 7, 12, "MULT", "Bd", "Id,Mult");
  appendFmt(bytes, 8, 68, "UNIT", "BZ", "Id,Label");
  appendFmt(bytes, 9, 16, "BAR", "QBf", "TimeUS,I,Alt");
  appendFmt(bytes, 10, 12, "MODE", "QB", "TimeUS,ModeNum");

  appendHeader(bytes, 6);
  append<uint64_t>(bytes, 0);
  append<uint8_t>(bytes, 2);
  const char unit_ids[16] = {'-', '-', 'V'};
  const char multiplier_ids[16] = {'-', '-', 'F'};
  for (char character : unit_ids) {
    append<char>(bytes, character);
  }
  for (char character : multiplier_ids) {
    append<char>(bytes, character);
  }

  appendHeader(bytes, 6);
  append<uint64_t>(bytes, 0);
  append<uint8_t>(bytes, 9);
  const char instance_unit_ids[16] = {'s', '#', '-'};
  const char no_multipliers[16] = {'-', '-', '-'};
  for (char character : instance_unit_ids) {
    append<char>(bytes, character);
  }
  for (char character : no_multipliers) {
    append<char>(bytes, character);
  }

  appendHeader(bytes, 7);
  append<uint8_t>(bytes, static_cast<uint8_t>('F'));
  append<double>(bytes, 2.0);

  appendHeader(bytes, 8);
  append<uint8_t>(bytes, static_cast<uint8_t>('V'));
  char unit_label[64] = {};
  const std::string unit_text = "m/s";
  std::copy(unit_text.begin(), unit_text.end(), unit_label);
  for (char character : unit_label) {
    append<char>(bytes, character);
  }

  appendHeader(bytes, 1);
  append<uint64_t>(bytes, 1'000'000);
  append<float>(bytes, 2300.0F);
  append<float>(bytes, 1000.0F);
  append<float>(bytes, 12.0F);
  append<uint8_t>(bytes, 3);

  appendHeader(bytes, 2);
  append<uint64_t>(bytes, 1'100'000);
  append<float>(bytes, 1.5F);
  append<float>(bytes, -2.5F);

  const auto append_message = [&bytes](uint64_t timestamp_us, const std::string& text) {
    appendHeader(bytes, 3);
    append<uint64_t>(bytes, timestamp_us);
    char message[64] = {};
    std::copy(text.begin(), text.end(), message);
    for (char character : message) {
      append<char>(bytes, character);
    }
  };
  append_message(1'200'000, "EKF3 IMU0 initialised");

  appendHeader(bytes, 4);
  append<uint64_t>(bytes, 1'300'000);
  char parameter_name[16] = {};
  const std::string parameter = "RCMAP_ROLL";
  std::copy(parameter.begin(), parameter.end(), parameter_name);
  for (char character : parameter_name) {
    append<char>(bytes, character);
  }
  append<float>(bytes, 2.0F);
  append<float>(bytes, 1.0F);

  appendHeader(bytes, 5);
  append<uint64_t>(bytes, 1'400'000);
  append<uint8_t>(bytes, 10);

  appendHeader(bytes, 9);
  append<uint64_t>(bytes, 1'500'000);
  append<uint8_t>(bytes, 2);
  append<float>(bytes, 123.5F);

  append_message(1'600'000, "PreArm: Battery 1 low voltage");
  append_message(1'700'000, "ERROR: EKF primary changed");

  appendHeader(bytes, 10);
  append<uint64_t>(bytes, 900'000);
  append<uint8_t>(bytes, 0);
  appendHeader(bytes, 10);
  append<uint64_t>(bytes, 1'350'000);
  append<uint8_t>(bytes, 1);

  QFile file(path);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  ASSERT_EQ(
      file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size())),
      static_cast<qint64>(bytes.size()));
}

}  // namespace

TEST(ApmBinLogTest, DecodesMessagesParametersStatusTextAndEvents) {
  QTemporaryDir temporary_dir;
  ASSERT_TRUE(temporary_dir.isValid());
  const QString path = temporary_dir.filePath(QStringLiteral("fixture.BIN"));
  writeFixture(path);

  pj_app::apbin::ApmBinLog log;
  EXPECT_EQ(log.parse(path), std::string{});
  EXPECT_TRUE(log.valid());
  std::string decoded_messages;
  for (const auto& [name, instances] : log.messages()) {
    decoded_messages += name + "(" + std::to_string(instances.size()) + ") ";
  }
  ASSERT_EQ(log.messages().count("ATT"), 1U) << decoded_messages;
  EXPECT_FALSE(log.messages().contains("FMTU")) << decoded_messages;
  EXPECT_FALSE(log.messages().contains("UNIT")) << decoded_messages;
  EXPECT_FALSE(log.messages().contains("MULT")) << decoded_messages;
  ASSERT_TRUE(log.messages().contains("BAR"));
  EXPECT_TRUE(log.messages().at("BAR").contains(2));
  EXPECT_TRUE(log.messageHasInstance("BAR"));
  EXPECT_EQ(log.messageInstanceIndex("BAR"), 1);
  const auto& att = log.messages().at("ATT").at(0);
  ASSERT_EQ(att.size(), 3U);
  EXPECT_DOUBLE_EQ(att[1].second.front(), 1.5);
  EXPECT_DOUBLE_EQ(att[2].second.front(), -5.0);
  const auto& gps_data = log.messages().at("GPS").at(0);
  const auto gps_time = std::ranges::find_if(gps_data, [](const auto& field) { return field.first == "TimeUS"; });
  ASSERT_NE(gps_time, gps_data.end());
  EXPECT_NEAR(att[0].second.front() - gps_time->second.front(), 0.1, 1e-6);
  EXPECT_EQ(log.fieldUnit("ATT", "Pitch"), "m/s");
  EXPECT_EQ(getAPMParameterMetadata().at("RCMAP_ROLL").human_name, "Roll channel");
  EXPECT_FALSE(log.messageDescription("ACC").empty());
  ASSERT_EQ(log.messages().count("GPS"), 1U);
  EXPECT_EQ(log.parameters().size(), 1U) << "messages=" << decoded_messages << " read=" << log.info().messages_read
                                         << " skipped=" << log.info().messages_skipped
                                         << " bytes_skipped=" << log.info().bytes_skipped;
  if (log.parameters().empty()) {
    return;
  }
  EXPECT_EQ(log.parameters().front().name, "RCMAP_ROLL");
  EXPECT_DOUBLE_EQ(log.parameters().front().value, 2.0);
  ASSERT_EQ(log.statusRecords().size(), 3U);
  EXPECT_EQ(log.statusRecords().front().text, "EKF3 IMU0 initialised");
  EXPECT_FALSE(log.allTextEvents().empty());
  EXPECT_TRUE(std::ranges::any_of(
      log.allTextEvents(), [](const pj_app::apbin::TextPoint& point) { return point.text == "EV: ARMED (10)"; }));
  EXPECT_GT(log.info().time_offset_s, 1.0e9);

  const std::optional<double> flight_start = log.flightStartTimeSeconds();
  ASSERT_TRUE(flight_start.has_value());
  EXPECT_GT(*flight_start, 1.0e9);
  pj_app::apbin::MarkerOptions options;
  options.vehicle_profile = pj_app::apbin::VehicleProfile::kCopter;
  const PJ::Timestamp shift_ns = -static_cast<PJ::Timestamp>(std::llround(*flight_start * 1'000'000'000.0));
  const pj_app::apbin::MarkerBuildResult markers = pj_app::apbin::buildApmPlotMarkers(log, options, shift_ns);
  EXPECT_EQ(markers.counts.mode_regions, 2U);
  EXPECT_EQ(markers.counts.events, 1U);
  EXPECT_EQ(markers.counts.warnings, 1U);
  EXPECT_EQ(markers.counts.errors, 1U);
  EXPECT_EQ(markers.counts.info_messages, 0U);
  ASSERT_EQ(markers.markers.markers.size(), 5U);
  EXPECT_EQ(markers.markers.markers.front().kind, PJ::sdk::MarkerKind::kRegion);
  EXPECT_EQ(markers.markers.markers[2].kind, PJ::sdk::MarkerKind::kEvent);
  EXPECT_EQ(markers.markers.markers[2].t_start, 0);
  ASSERT_EQ(markers.counts.events + markers.counts.warnings + markers.counts.errors, 3U);
  std::set<std::string> event_keys;
  for (const auto& marker : markers.markers.markers) {
    if (marker.kind != PJ::sdk::MarkerKind::kEvent) {
      continue;
    }
    const auto key = std::ranges::find_if(
        marker.metadata, [](const auto& property) { return property.key == "event_key"; });
    ASSERT_NE(key, marker.metadata.end());
    EXPECT_FALSE(key->value.empty());
    EXPECT_TRUE(event_keys.insert(key->value).second) << key->value;
  }
  EXPECT_EQ(event_keys.size(), 3U);

  const std::vector<uint8_t> payload = PJ::serializePlotMarkers(markers.markers);
  const auto decoded = PJ::deserializePlotMarkers(payload.data(), payload.size());
  ASSERT_TRUE(decoded.has_value());
  EXPECT_EQ(decoded->markers.size(), markers.markers.markers.size());
  EXPECT_EQ(decoded->markers[2].metadata, markers.markers.markers[2].metadata);
  const pj_app::apbin::MarkerBuildResult rebuilt = pj_app::apbin::buildApmPlotMarkers(log, options, shift_ns);
  ASSERT_EQ(rebuilt.markers.markers.size(), markers.markers.markers.size());
  for (std::size_t i = 0; i < markers.markers.markers.size(); ++i) {
    EXPECT_EQ(rebuilt.markers.markers[i].metadata, markers.markers.markers[i].metadata);
  }

  options.show_warnings = false;
  const pj_app::apbin::MarkerBuildResult without_warnings =
      pj_app::apbin::buildApmPlotMarkers(log, options, shift_ns);
  EXPECT_EQ(without_warnings.counts.warnings, 0U);
  EXPECT_FALSE(std::ranges::any_of(without_warnings.markers.markers, [](const auto& marker) {
    return std::ranges::any_of(marker.metadata, [](const auto& property) {
      return property.key == "text_kind" && property.value == "warning";
    });
  }));
  options.show_warnings = true;

  options.show_mode_regions = false;
  options.show_info_messages = true;
  const pj_app::apbin::MarkerBuildResult filtered = pj_app::apbin::buildApmPlotMarkers(log, options, shift_ns);
  EXPECT_EQ(filtered.counts.mode_regions, 0U);
  EXPECT_EQ(filtered.counts.info_messages, 1U);
  EXPECT_EQ(filtered.markers.markers.size(), 4U);
}

TEST(ApmBinLogTest, RealVt14TimeBasesRemainWithinTheLogSpan) {
  const QString path = qEnvironmentVariable("PJ_TEST_VT14_BIN");
  if (path.isEmpty()) {
    GTEST_SKIP() << "PJ_TEST_VT14_BIN is not configured";
  }
  pj_app::apbin::ApmBinLog log;
  ASSERT_EQ(log.parse(path), std::string{});
  ASSERT_TRUE(log.valid());
  const auto* att = &log.messages().at("ATT");
  ASSERT_FALSE(att->empty());
  const auto& att_values = att->begin()->second;
  const auto roll = std::ranges::find_if(
      att_values, [](const auto& field) { return field.first == "Roll"; });
  ASSERT_NE(roll, att_values.end());
  ASSERT_FALSE(roll->second.empty());

  const double gps_absolute_file_start =
      log.info().file_first_time_s + log.info().gps_time_offset_s;
  const double armed_delay_s =
      log.info().flight_start_s - gps_absolute_file_start;
  EXPECT_GT(log.info().file_first_time_s, 1000.0);
  EXPECT_GT(log.info().gps_time_offset_s, 1.0e9);
  EXPECT_NEAR(armed_delay_s, 0.00004, 0.001);
}

TEST(ApmBinLogTest, ReportsFilesWithoutFormatRecords) {
  QTemporaryDir temporary_dir;
  ASSERT_TRUE(temporary_dir.isValid());
  const QString path = temporary_dir.filePath(QStringLiteral("empty.BIN"));
  QFile file(path);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  ASSERT_EQ(file.write("not a dataflash log", 19), 19);
  file.close();

  pj_app::apbin::ApmBinLog log;
  EXPECT_FALSE(log.parse(path).empty());
  EXPECT_FALSE(log.valid());
}
