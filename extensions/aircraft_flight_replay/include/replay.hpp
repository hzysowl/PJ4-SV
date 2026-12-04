#pragma once
#include <pj_base/builtin/scene_entities.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace flight {
using Json=nlohmann::json;
using Vec=PJ::sdk::Vector3;
using Quat=PJ::sdk::Quaternion;
using Time=std::int64_t;
struct Sample { Time t; double value; };
using Series=std::vector<Sample>;
using Reader=std::function<Series(const std::string&)>;
struct Entry { Time t; std::vector<std::uint8_t> bytes; };
struct Layer { std::string name,type; std::vector<Entry> entries; };
struct Build { std::vector<Layer> layers; std::vector<std::string> warnings; std::size_t positions=0,attitudes=0; };
struct BuildOptions {
  bool show_parts = true;
  bool show_rpm = true;
  bool show_voltage = true;
  bool show_temperature = true;
  bool show_command = true;
  bool show_feedback = true;
  bool show_state = true;
  std::string aircraft_type = "auto";
  std::string surface_source = "feedback";
  std::string status_plane = "camera";
  double model_scale = 1.0;
};
struct AutoMapResult {
  Json profile;
  std::string source_format;
  std::vector<std::string> matches;
  std::vector<std::string> manual;
};
void require(bool ok, const std::string& message);
Vec coordinates(const std::string& frame, const std::array<double,4>& value, const Json& profile);
Quat orientation(const std::string& frame, const std::array<double,4>& value);
Quat slerp(Quat a, Quat b, double fraction);
Quat multiply(Quat a, Quat b);
Vec rotate(Quat q, Vec v);
Json loadJson(const std::filesystem::path& path);
Build prepare(const Json& config,const std::filesystem::path& base,const Reader& read,
              const BuildOptions& options = {});
AutoMapResult autoMap(const Json& seed,const std::vector<std::string>& fields,
                      const std::string& aircraft_type);
}
