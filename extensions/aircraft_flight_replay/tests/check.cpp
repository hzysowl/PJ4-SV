#include "replay.hpp"
#include <pj_base/builtin/poses_in_frame_codec.hpp>
#include <pj_base/builtin/scene_entities_codec.hpp>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using flight::Build;
using flight::Json;
using flight::Layer;
using flight::Reader;
using flight::Series;
using flight::Time;

struct Csv {
  std::vector<std::string> names;
  std::map<std::string,Series> columns;
};

std::vector<std::string> split(const std::string& line) {
  std::vector<std::string> out;
  std::stringstream input(line);
  std::string value;
  while(std::getline(input,value,',')) out.push_back(value);
  if(!line.empty() && line.back()==',') out.emplace_back();
  return out;
}

Csv loadCsv(const std::filesystem::path& path) {
  std::ifstream input(path,std::ios::binary);
  if(!input) throw std::runtime_error("Cannot open "+path.string());
  std::string line;
  if(!std::getline(input,line)) throw std::runtime_error("Empty CSV");
  Csv csv;
  csv.names=split(line);
  if(csv.names.empty() || csv.names.front()!="time_s") throw std::runtime_error("CSV has no time_s column");
  while(std::getline(input,line)) {
    if(line.empty()) continue;
    auto values=split(line);
    if(values.size()!=csv.names.size()) throw std::runtime_error("CSV row width mismatch");
    if(values[0].empty()) continue;
    const Time t=static_cast<Time>(std::llround(std::stod(values[0])*1e9));
    for(size_t i=1;i<values.size();++i) {
      if(values[i].empty()) continue;
      csv.columns[csv.names[i]].push_back({t,std::stod(values[i])});
    }
  }
  return csv;
}

Reader csvReader(const Csv& csv) {
  return [&csv](const std::string& key) {
    std::string field=key;
    const std::string prefix="combined_flight/";
    if(field.rfind(prefix,0)==0) field.erase(0,prefix.size());
    auto found=csv.columns.find(field);
    if(found==csv.columns.end()) throw std::runtime_error("Missing CSV field: "+key);
    return found->second;
  };
}

Reader mapReader(std::map<std::string,Series> values) {
  return [values=std::move(values)](const std::string& key) {
    auto found=values.find(key);
    if(found==values.end()) throw std::runtime_error("Missing field: "+key);
    return found->second;
  };
}

const Layer& layerStartingWith(const Build& build,const std::string& prefix) {
  for(const auto& layer:build.layers)
    if(layer.name.rfind(prefix,0)==0) return layer;
  throw std::runtime_error("Missing layer starting with "+prefix);
}

const flight::Entry& entryAt(const Layer& layer,double seconds) {
  const Time target=static_cast<Time>(std::llround(seconds*1e9));
  for(const auto& entry:layer.entries)
    if(entry.t==target) return entry;
  throw std::runtime_error("Missing replay sample at "+std::to_string(seconds)+" s");
}

std::vector<std::string> textsAt(const Build& build,const std::string& prefix,double seconds) {
  const auto& entry=entryAt(layerStartingWith(build,prefix),seconds);
  auto decoded=PJ::deserializeSceneEntities(entry.bytes.data(),entry.bytes.size());
  if(!decoded) throw std::runtime_error("Cannot decode SceneEntities");
  std::vector<std::string> texts;
  for(const auto& entity:decoded.value().entities) {
    for(const auto& text:entity.texts) texts.push_back(text.text);
    for(const auto& item:entity.metadata)
      if(item.key=="replay_text") texts.push_back(item.value);
  }
  return texts;
}

bool contains(const std::vector<std::string>& texts,const std::string& expected) {
  for(const auto& text:texts)
    if(text.find(expected)!=std::string::npos) return true;
  return false;
}

void expectText(const std::vector<std::string>& texts,const std::string& expected) {
  std::string actual;
  for(const auto& text:texts) actual+="["+text+"]";
  flight::require(contains(texts,expected),"Missing replay text: "+expected+"; actual="+actual);
}

flight::Vec poseAt(const Build& build,double seconds) {
  const auto& entry=entryAt(layerStartingWith(build,"poses"),seconds);
  auto decoded=PJ::deserializePosesInFrame(entry.bytes.data(),entry.bytes.size());
  if(!decoded) throw std::runtime_error("Cannot decode PosesInFrame");
  flight::require(decoded.value().poses.size()==1,"Expected one aircraft pose");
  return decoded.value().poses.front().position;
}

bool hasLayer(const Build& build,const std::string& prefix) {
  for(const auto& layer:build.layers)
    if(layer.name.rfind(prefix,0)==0) return true;
  return false;
}

bool hasWarning(const Build& build,const std::string& text) {
  for(const auto& warning:build.warnings)
    if(warning.find(text)!=std::string::npos) return true;
  return false;
}

Json compactFixtureProfile(const Json& source) {
  Json cfg=source;
  cfg.erase("origin");
  cfg.erase("target");
  cfg.erase("mission");
  cfg.erase("map");
  cfg.erase("terrain");
  return cfg;
}

void checkCombinedFixture(const std::filesystem::path& examples) {
  const auto csv=loadCsv(examples/"combined_flight.csv");
  const auto profile=flight::loadJson(examples/"combined_flight_profile.json");
  const auto build=flight::prepare(profile,examples,csvReader(csv));

  const auto at2=textsAt(build,"labels",2.0);
  expectText(at2,"ELEV CMD  12.0 deg");
  expectText(at2,"ELEV FB  10.0 deg");

  const auto at4=textsAt(build,"labels",4.0);
  expectText(at4,"RPM -- [MISSING]");
  expectText(at4,"ESC  37.2 C");
  expectText(at4,"BAT V  23.90 V");
  expectText(at4,"BAT I  7.80 A");

  const auto position=poseAt(build,5.0);
  flight::require(std::abs(position.x-2.5)<1e-9 && std::abs(position.y-10.)<1e-9 &&
                  std::abs(position.z-10.)<1e-9,"Unexpected 5 s aircraft position");

  const auto at63=textsAt(build,"labels",6.3);
  expectText(at63,"RPM -- [MISSING]");
  expectText(at63,"ESC -- [MISSING]");
  expectText(at63,"BAT V -- [MISSING]");

  const auto& target=layerStartingWith(build,"target");
  const auto& targetEntry=entryAt(target,10.0);
  auto decoded=PJ::deserializeSceneEntities(targetEntry.bytes.data(),targetEntry.bytes.size());
  flight::require(bool(decoded),"Cannot decode target at 10 s");
  bool found_wp3=false;
  for(const auto& entity:decoded.value().entities)
    for(const auto& sphere:entity.spheres)
      found_wp3=found_wp3 || (std::abs(sphere.pose.position.x-20.)<1e-9 &&
                              std::abs(sphere.pose.position.y-20.)<1e-9 &&
                              std::abs(sphere.pose.position.z-15.)<1e-9);
  flight::require(found_wp3,"Expected active target WP3 at 10 s");
  flight::require(build.mapping_details.find("combined_flight/elevator_command_deg")!=std::string::npos &&
                  build.mapping_details.find("combined_flight/elevator_feedback_deg")!=std::string::npos,
                  "Combined mapping details do not distinguish command and feedback");
}

void checkPositionOnly(const std::filesystem::path& examples,const Csv& csv) {
  Json cfg=compactFixtureProfile(flight::loadJson(examples/"combined_flight_profile.json"));
  cfg.erase("attitude");
  cfg.erase("parts");
  flight::BuildOptions options;
  options.show_parts=false;
  options.show_state=false;
  const auto build=flight::prepare(cfg,examples,csvReader(csv),options);
  flight::require(build.positions>0 && build.attitudes==0,"Position-only input produced an attitude");
  flight::require(!hasLayer(build,"poses") && !hasLayer(build,"frames"),
                  "Position-only input published pose or body TF");
  expectText(textsAt(build,"labels",2.0),"ATTITUDE UNKNOWN");
}

void checkLegacyFeedbackIsUnverified(const std::filesystem::path& examples,const Csv& csv) {
  Json cfg=flight::loadJson(examples/"combined_flight_profile.json");
  cfg["parts"]["source_fields"]={{"command","combined_flight/elevator_command_deg"},
                                {"feedback","combined_flight/elevator_feedback_deg"}};
  const auto build=flight::prepare(cfg,examples,csvReader(csv));
  flight::require(build.mapping_details.find("field=feedback / source_field=combined_flight/elevator_feedback_deg")!=std::string::npos &&
                  build.mapping_details.find("value_kind=unverified")!=std::string::npos,
                  "Legacy feedback field was not marked unverified in mapping details");
  expectText(textsAt(build,"labels",2.0),"ELEV FB -- [UNVERIFIED]");
}

void checkAttitudeOnlyWithoutSurfaceFeedback(const std::filesystem::path& examples,const Csv& csv) {
  Json cfg;
  cfg["namespace"]="attitude_only";
  cfg["mode"]="attitude_only";
  cfg["display_hz"]=10;
  cfg["max_gap_s"]=0.6;
  cfg["wingspan_m"]=2;
  cfg["attitude"]=flight::loadJson(examples/"combined_flight_profile.json").at("attitude");
  const auto build=flight::prepare(cfg,examples,csvReader(csv));
  flight::require(build.attitudes>0 && build.positions==0,"Attitude-only build has wrong sample counts");
  flight::require(hasLayer(build,"labels"),"labels layer must stay stable");
  flight::require(!contains(textsAt(build,"labels",2.0),"ELEV FB"),
                  "Attitude-only build invented surface feedback labels");
}

void checkNedConversion() {
  Json cfg;
  cfg["namespace"]="ned_test";
  cfg["display_hz"]=10;
  cfg["max_gap_s"]=0.5;
  cfg["wingspan_m"]=2;
  cfg["position"]={{"frame","ned"},{"fields",{"x","y","z"}}};
  std::map<std::string,Series> fields{
    {"x",{{1000000000,10.}}},{"y",{{1000000000,20.}}},{"z",{{1000000000,-30.}}}
  };
  flight::BuildOptions options;
  options.show_parts=false;
  const auto build=flight::prepare(cfg,{},mapReader(std::move(fields)),options);
  expectText(textsAt(build,"status",1.0),"U 30.0 m");
}

void checkMixedCoordinatesWithoutOrigin(const std::filesystem::path& examples,const Csv& csv) {
  Json cfg=compactFixtureProfile(flight::loadJson(examples/"combined_flight_profile.json"));
  cfg["target"]={{"kind","active_waypoint"},{"frame","geo_msl"},
                 {"fields",{"target_lat","target_lon","target_alt"}}};
  cfg["mission"]={{"frame","geo_msl"},{"points",{{{"id","WP1"},{"xyz",{36.,114.,50.}}}}}};
  cfg["map"]={{"frame","geo_msl"},{"lines",{{{"name","geo"},{"points",{{36.,114.,50.},{36.1,114.1,50.}}}}}}};
  cfg["terrain"]={{"file","demo_grid.json"}};
  const auto build=flight::prepare(cfg,examples,csvReader(csv));
  flight::require(hasLayer(build,"aircraft") && hasLayer(build,"actual_track"),
                  "Mix-coordinate input lost local aircraft or track");
  flight::require(!hasLayer(build,"target") && !hasLayer(build,"mission") &&
                  !hasLayer(build,"local_map") && !hasLayer(build,"terrain"),
                  "Unregistered geographic layers were published without an origin");
  flight::require(hasWarning(build,"current target omitted") && hasWarning(build,"mission plan omitted") &&
                  hasWarning(build,"local map omitted") && hasWarning(build,"terrain omitted"),
                  "Unregistered geographic layer warnings are incomplete");
}

void checkExternalModelKeepsDisplayScaleOutOfReplayData(const std::filesystem::path& examples,const Csv& csv) {
  const auto cfg=flight::loadJson(examples/"combined_flight_profile.json");
  flight::BuildOptions one;
  one.model_scale=1.0;
  flight::BuildOptions four;
  four.model_scale=4.0;
  const auto build_one=flight::prepare(cfg,examples,csvReader(csv),one);
  const auto build_four=flight::prepare(cfg,examples,csvReader(csv),four);
  const auto& aircraft=layerStartingWith(build_one,"aircraft");
  const auto decoded=PJ::deserializeSceneEntities(aircraft.entries.front().bytes.data(),
                                                   aircraft.entries.front().bytes.size());
  flight::require(bool(decoded),"Cannot decode external-model aircraft layer");
  for(const auto& entity:decoded.value().entities) {
    flight::require(entity.models.empty() && entity.cubes.empty() && entity.cylinders.empty() &&
                    entity.spheres.empty(),
                    "Packaged URDF must be the only aircraft body; replay data still draws geometry");
  }
  const auto& at_one=entryAt(layerStartingWith(build_one,"aircraft"),0.0);
  const auto& at_four=entryAt(layerStartingWith(build_four,"aircraft"),0.0);
  flight::require(at_one.bytes==at_four.bytes,
                  "Display scale changed replay data and would force a new result namespace");
}

void checkMappedGlbIsPartOfAircraftLayer(const std::filesystem::path& examples,const Csv& csv) {
  Json cfg=flight::loadJson(examples/"combined_flight_profile.json");
  cfg["external_model_url"]="file:///D:/models/HD05.glb";
  cfg["external_model_scale"]=8.0;
  flight::BuildOptions one;
  one.model_scale=1.0;
  flight::BuildOptions four;
  four.model_scale=4.0;
  const auto build_one=flight::prepare(cfg,examples,csvReader(csv),one);
  const auto build_four=flight::prepare(cfg,examples,csvReader(csv),four);
  const auto& aircraft=layerStartingWith(build_one,"aircraft");
  const auto decoded=PJ::deserializeSceneEntities(aircraft.entries.front().bytes.data(),
                                                   aircraft.entries.front().bytes.size());
  flight::require(bool(decoded),"Cannot decode mapped-GLB aircraft layer");
  bool found=false;
  for(const auto& entity:decoded.value().entities) {
    for(const auto& model:entity.models) {
      found=found || (model.url=="file:///D:/models/HD05.glb" && std::abs(model.scale.x-8.0)<1e-9);
    }
  }
  flight::require(found,"Mapped production GLB was not emitted with its base scale");
  const auto& at_one=entryAt(layerStartingWith(build_one,"aircraft"),0.0);
  const auto& at_four=entryAt(layerStartingWith(build_four,"aircraft"),0.0);
  flight::require(at_one.bytes==at_four.bytes,
                  "User model scale changed mapped-GLB replay data");
}

template<typename Fn>
void run(const char* name,Fn fn) {
  fn();
  std::cout<<"PASS "<<name<<"\n";
}
}

int main(int argc,char** argv) {
  try {
    const std::filesystem::path examples=argc>1?argv[1]:"examples";
    const auto csv=loadCsv(examples/"combined_flight.csv");
    run("combined CSV values and command/feedback separation",[&]{checkCombinedFixture(examples);});
    run("position only keeps track and marks attitude unknown",[&]{checkPositionOnly(examples,csv);});
    run("legacy feedback is unverified",[&]{checkLegacyFeedbackIsUnverified(examples,csv);});
    run("attitude only does not invent surface feedback",[&]{checkAttitudeOnlyWithoutSurfaceFeedback(examples,csv);});
    run("NED converts to ENU as (y,x,-z)",[] {checkNedConversion();});
    run("mixed coordinates without origin omit geographic layers",[&]{checkMixedCoordinatesWithoutOrigin(examples,csv);});
    run("external model keeps display scale out of replay data",
        [&]{checkExternalModelKeepsDisplayScaleOutOfReplayData(examples,csv);});
    run("mapped production GLB stays in the aircraft data layer",
        [&]{checkMappedGlbIsPartOfAircraftLayer(examples,csv);});
    return EXIT_SUCCESS;
  } catch(const std::exception& error) {
    std::cerr<<"FAIL "<<error.what()<<"\n";
    return EXIT_FAILURE;
  }
}
