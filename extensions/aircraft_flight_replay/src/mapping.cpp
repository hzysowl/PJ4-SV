#include "replay.hpp"

#include <algorithm>
#include <cctype>

namespace flight {
namespace {
bool endsWith(std::string_view value, std::string_view suffix) {
  return value.size() >= suffix.size() && value.substr(value.size() - suffix.size()) == suffix;
}

std::string findAny(const std::vector<std::string>& fields,
                    std::initializer_list<std::string_view> candidates) {
  for(const auto candidate:candidates) {
    if(std::find(fields.begin(),fields.end(),candidate)!=fields.end())
      return std::string(candidate);
  }
  for(const auto& field:fields) {
    for(const auto candidate:candidates) {
      if(endsWith(field,candidate) || endsWith(field,"/"+std::string(candidate)))
        return field;
    }
  }
  return {};
}

std::string findPrefixed(const std::vector<std::string>& fields,std::string_view prefix,
                         std::initializer_list<std::string_view> suffixes={}) {
  for(const auto& field:fields) {
    if(!endsWith(field,prefix) && field.find(prefix)==std::string::npos) continue;
    if(suffixes.size()==0) return field;
    for(const auto suffix:suffixes)
      if(endsWith(field,suffix)) return field;
  }
  return {};
}

bool has(const std::vector<std::string>& fields,std::string_view field) {
  return std::find(fields.begin(),fields.end(),field)!=fields.end();
}

void addMatch(AutoMapResult& result,std::string role,const std::string& field) {
  if(!field.empty()) result.matches.push_back(role+" -> "+field);
}

Json objectOrEmpty(const Json& seed,const char* key) {
  if(seed.is_object() && seed.contains(key) && seed.at(key).is_object()) return seed.at(key);
  return Json::object();
}

std::string detectSource(const std::vector<std::string>& fields) {
  if(std::any_of(fields.begin(),fields.end(),[](const auto& f){return f.rfind("APM/",0)==0;}))
    return "ardupilot_bin";
  if(std::any_of(fields.begin(),fields.end(),[](const auto& f){return f.rfind("SLG/",0)==0;}))
    return "slg";
  if(std::any_of(fields.begin(),fields.end(),[](const auto& f){return f.rfind("ULG/",0)==0;}))
    return "px4_ulog";
  if(std::any_of(fields.begin(),fields.end(),[](const auto& f){return f.rfind("vehicle_",0)==0;}) ||
     std::any_of(fields.begin(),fields.end(),[](const auto& f){return f.rfind("battery_status/",0)==0;}))
    return "px4_ulog";
  return "unknown";
}

std::string detectAircraftType(const std::vector<std::string>& fields,std::string requested) {
  if(requested=="fixed_wing" || requested=="multirotor" || requested=="vtol") return requested;
  if(has(fields,"APM/QTUN/Trn") || findPrefixed(fields,"QTUN/",{"Trn"}).size())
    return "vtol";
  int outputs=0;
  for(const auto& field:fields)
    if(field.find("actuator_outputs/")!=std::string::npos || field.find("RCOU/C")!=std::string::npos)
      ++outputs;
  if(outputs>=4) return "multirotor";
  return "fixed_wing";
}

void setState(Json& profile,const std::string& label,const std::string& field,
              const std::string& unit) {
  if(field.empty()) return;
  if(!profile.contains("state") || !profile["state"].is_array()) profile["state"]=Json::array();
  profile["state"].push_back({{"label",label},{"field",field},{"unit",unit}});
}

Json motorList(const std::vector<std::string>& fields,AutoMapResult& result) {
  Json motors=Json::array();
  const std::array<std::string,4> apm_channels={"APM/RCOU/C1","APM/RCOU/C2","APM/RCOU/C3","APM/RCOU/C4"};
  for(size_t i=0;i<apm_channels.size();++i) {
    if(has(fields,apm_channels[i])) {
      motors.push_back({{"id","motor_"+std::to_string(i+1)},{"rpm",apm_channels[i]},
                         {"max_rpm",10000.0},{"direction",i%2?-1.0:1.0}});
      addMatch(result,"motor_"+std::to_string(i+1),apm_channels[i]);
    }
  }
  if(!motors.empty()) return motors;

  for(size_t i=0;i<4;++i) {
    auto field=findPrefixed(fields,"actuator_outputs/",
      {std::string("output[")+std::to_string(i)+"]",std::string("output")+std::to_string(i)});
    if(field.empty()) continue;
    motors.push_back({{"id","motor_"+std::to_string(i+1)},{"rpm",field},
                       {"max_rpm",10000.0},{"direction",i%2?-1.0:1.0}});
    addMatch(result,"motor_"+std::to_string(i+1),field);
  }
  return motors;
}

Json surfaceList(const std::vector<std::string>& fields,AutoMapResult& result) {
  Json surfaces=Json::array();
  auto addSurface=[&](const std::string& id,const std::string& command,
                      const std::string& feedback,double scale,double limit) {
    if(command.empty() && feedback.empty()) return;
    Json item={{"id",id},{"command",command},{"feedback",feedback},
               {"scale",scale},{"limit_deg",limit},{"role","elevator"}};
    if(id=="aileron_left") item["role"]="aileron_left";
    else if(id=="aileron_right") item["role"]="aileron_right";
    else if(id=="rudder") item["role"]="rudder";
    surfaces.push_back(std::move(item));
    if(!command.empty()) addMatch(result,id+" command",command);
    if(!feedback.empty()) addMatch(result,id+" feedback",feedback);
  };

  const auto pitch_command=findAny(fields,{"vehicle_attitude_setpoint/pitch_body",
    "vehicle_attitude_setpoint/pitch"});
  const auto pitch_feedback=findAny(fields,{"vehicle_attitude/pitch"});
  if(!pitch_command.empty() || !pitch_feedback.empty()) {
    const double scale=findPrefixed(fields,"vehicle_attitude_setpoint/",{"pitch_body"}).empty()?1.0:57.295779513;
    addSurface("elevator",pitch_command,pitch_feedback,scale,30.0);
  }
  const auto apm_elevator=findAny(fields,{"APM/RCIN/C2","APM/RCOU/C2"});
  if(!apm_elevator.empty()) addSurface("elevator",apm_elevator,apm_elevator,12.0,30.0);

  auto left=findAny(fields,{"APM/RCIN/C1","APM/RCOU/C1"});
  auto right=findAny(fields,{"APM/RCIN/C4","APM/RCOU/C4"});
  if(!left.empty() && !right.empty()) {
    addSurface("aileron_left",left,left,12.0,25.0);
    addSurface("aileron_right",right,right,12.0,25.0);
  }
  auto rudder=findAny(fields,{"APM/RCIN/C4","APM/RCOU/C4"});
  if(!rudder.empty()) addSurface("rudder",rudder,rudder,12.0,30.0);
  return surfaces;
}
} // namespace

AutoMapResult autoMap(const Json& seed,const std::vector<std::string>& fields,
                      const std::string& aircraft_type) {
  AutoMapResult result;
  result.profile=seed.is_object()?seed:Json::object();
  auto& p=result.profile;
  result.source_format=detectSource(fields);
  const auto type=detectAircraftType(fields,aircraft_type);

  p["source_format"]=result.source_format;
  p["aircraft_type"]=type;
  p["auto_map"]=true;
  if(!p.contains("namespace")) p["namespace"]="flight_replay_auto";
  if(!p.contains("display_hz")) p["display_hz"]=10.0;
  if(!p.contains("max_gap_s")) p["max_gap_s"]=0.6;
  if(!p.contains("wingspan_m")) p["wingspan_m"]=type=="multirotor"?1.2:2.0;

  auto geo_lat=findAny(fields,{"APM/POS/Lat","Lat","latitude","lat_deg"});
  auto geo_lon=findAny(fields,{"APM/POS/Lng","APM/POS/Lon","Lng","Lon","longitude","lon_deg"});
  auto geo_alt=findAny(fields,{"APM/POS/Alt","Alt","altitude","height_m"});
  if(!geo_lat.empty() && !geo_lon.empty() && !geo_alt.empty()) {
    p["position"]={{"frame","geo_msl"},{"fields",{geo_lat,geo_lon,geo_alt}}};
    addMatch(result,"position latitude",geo_lat);
    addMatch(result,"position longitude",geo_lon);
    addMatch(result,"position altitude",geo_alt);
    result.manual.push_back("确认 POS/Alt 的垂直基准；自动识别按 MSL 生成，插件会使用首帧坐标补写 origin。");
  } else {
    auto x=findAny(fields,{"vehicle_local_position/x","x","east_m"});
    auto y=findAny(fields,{"vehicle_local_position/y","y","north_m"});
    auto z=findAny(fields,{"vehicle_local_position/z","z","up_m"});
    if(!x.empty() && !y.empty() && !z.empty()) {
      Json position={{"frame",type=="multirotor"?"ned":"ned"},{"fields",{x,y,z}}};
      auto xy_valid=findAny(fields,{"vehicle_local_position/xy_valid"});
      auto z_valid=findAny(fields,{"vehicle_local_position/z_valid"});
      if(!xy_valid.empty()) position["valid_fields"].push_back(xy_valid);
      if(!z_valid.empty()) position["valid_fields"].push_back(z_valid);
      p["position"]=std::move(position);
      addMatch(result,"local position",x+", "+y+", "+z);
      result.manual.push_back("本地 NED 轨迹必须人工确认 origin 经纬度/高度和重置计数；自动映射保留原 origin。");
    }
  }

  auto roll=findAny(fields,{"APM/ATT/Roll","vehicle_attitude/roll"});
  auto pitch=findAny(fields,{"APM/ATT/Pitch","vehicle_attitude/pitch"});
  auto yaw=findAny(fields,{"APM/ATT/Yaw","vehicle_attitude/yaw"});
  if(!roll.empty() && !pitch.empty() && !yaw.empty()) {
    const bool degrees=roll.rfind("APM/",0)==0;
    p["attitude"]={{"frame",degrees?"frd_ned_rpy_deg":"frd_ned_rpy_rad"},{"fields",{roll,pitch,yaw}}};
    addMatch(result,"attitude",roll+", "+pitch+", "+yaw);
  } else {
    const auto q0=findAny(fields,{"vehicle_attitude/q.00","vehicle_attitude/q[0]"});
    const auto q1=findAny(fields,{"vehicle_attitude/q.01","vehicle_attitude/q[1]"});
    const auto q2=findAny(fields,{"vehicle_attitude/q.02","vehicle_attitude/q[2]"});
    const auto q3=findAny(fields,{"vehicle_attitude/q.03","vehicle_attitude/q[3]"});
    if(!q0.empty() && !q1.empty() && !q2.empty() && !q3.empty()) {
      p["attitude"]={{"frame","frd_ned_wxyz"},{"fields",{q0,q1,q2,q3}}};
      addMatch(result,"attitude quaternion",q0+", "+q1+", "+q2+", "+q3);
      result.manual.push_back("确认 PX4 四元数顺序；这里按 q[0]=w, q[1..3]=x,y,z 识别。");
    } else {
      result.manual.push_back("未找到完整三轴姿态，三维机体将保持水平或无法显示姿态。");
    }
  }

  auto target_lat=findAny(fields,{"APM/NTUN/TLat","position_setpoint_triplet/current/lat"});
  auto target_lon=findAny(fields,{"APM/NTUN/TLng","position_setpoint_triplet/current/lon"});
  auto target_alt=findAny(fields,{"APM/NTUN/TAW","position_setpoint_triplet/current/alt"});
  if(!target_lat.empty() && !target_lon.empty() && !target_alt.empty()) {
    p["target"]={{"kind","active_waypoint"},{"frame","geo_msl"},
                 {"fields",{target_lat,target_lon,target_alt}},{"max_age_s",0.7}};
    addMatch(result,"current target",target_lat+", "+target_lon+", "+target_alt);
  }

  p["state"]=Json::array();
  auto voltage=findAny(fields,{"APM/BAT/#0/Volt","battery_status/voltage_filtered_v",
                               "battery_status/voltage_v"});
  auto current=findAny(fields,{"APM/BAT/#0/Curr","battery_status/current_filtered_a",
                               "battery_status/current_a"});
  auto temperature=findAny(fields,{"APM/BAT/#0/Temp","vehicle_air_data/baro_temp_celcius",
                                   "battery_status/temperature"});
  setState(p,"BAT V",voltage,"V");addMatch(result,"battery voltage",voltage);
  setState(p,"BAT I",current,"A");addMatch(result,"battery current",current);
  setState(p,"TEMP",temperature,"C");addMatch(result,"temperature",temperature);

  Json parts=objectOrEmpty(p,"parts");
  parts["model"]="embedded_aircraft_parts";
  if(!parts.contains("field_prefix")) parts["field_prefix"]="";
  auto& sources=parts["source_fields"];
  if(!sources.is_object()) sources=Json::object();
  sources["voltage"]=voltage;
  sources["current"]=current;
  sources["temp"]=temperature;
  if(!pitch.empty()) sources["feedback"]=pitch;
  const auto pitch_command=findAny(fields,{"vehicle_attitude_setpoint/pitch_body",
    "vehicle_attitude_setpoint/pitch"});
  if(!pitch_command.empty()) sources["command"]=pitch_command;
  p["parts"]=std::move(parts);

  Json actuators={{"motors",motorList(fields,result)},{"surfaces",surfaceList(fields,result)}};
  auto tilt=findAny(fields,{"APM/QTUN/Trn","vehicle_attitude_setpoint/q_d.02"});
  if(!tilt.empty()) {
    actuators["tilt"]={{"field",tilt},{"scale",1.0},{"max_angle_deg",90.0}};
    addMatch(result,"VTOL tilt",tilt);
  }
  p["actuators"]=std::move(actuators);

  if(result.source_format=="unknown")
    result.manual.push_back("无法识别日志来源；请检查字段前缀或手工填写 position/attitude。");
  if(type=="multirotor")
    result.manual.push_back("四旋翼电机编号和旋转方向需按机架配置核对。");
  if(result.matches.empty())
    result.manual.push_back("没有可自动绑定的数据；请在字段列表中选择正确字段并编辑 JSON。");
  return result;
}
} // namespace flight
