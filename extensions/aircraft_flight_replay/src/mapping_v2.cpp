#include "replay.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace flight {
namespace {
bool endsWith(std::string_view value,std::string_view suffix) {
  return value.size()>=suffix.size() && value.substr(value.size()-suffix.size())==suffix;
}

std::string findAny(const std::vector<std::string>& fields,
                    std::initializer_list<std::string_view> candidates) {
  for(const auto candidate:candidates)
    if(std::find(fields.begin(),fields.end(),candidate)!=fields.end()) return std::string(candidate);
  for(const auto& field:fields)
    for(const auto candidate:candidates)
      if(endsWith(field,candidate)) return field;
  return {};
}

bool hasLike(const std::vector<std::string>& fields,std::string_view fragment) {
  return std::any_of(fields.begin(),fields.end(),[fragment](const auto& field) {
    return field.find(fragment)!=std::string::npos;
  });
}

void addMatch(AutoMapResult& result,std::string role,const std::string& field) {
  if(!field.empty()) result.matches.push_back(role+" -> "+field);
}

Json objectOrEmpty(const Json& seed,const char* key) {
  if(seed.is_object() && seed.contains(key) && seed.at(key).is_object()) return seed.at(key);
  return Json::object();
}

bool numericOrigin(const Json& seed) {
  if(!seed.contains("origin") || !seed["origin"].is_object()) return false;
  const auto& origin=seed["origin"];
  for(const auto* key:{"lat_deg","lon_deg","height_m"})
    if(!origin.contains(key) || !origin[key].is_number() || !std::isfinite(origin[key].get<double>()))
      return false;
  return true;
}

std::string detectSource(const std::vector<std::string>& fields) {
  if(hasLike(fields,"APM/")) return "ardupilot_bin";
  if(hasLike(fields,"SLG/")) return "slg";
  if(hasLike(fields,"ULG/") || hasLike(fields,"vehicle_attitude") ||
     hasLike(fields,"battery_status/")) return "px4_ulog";
  return "unknown";
}

std::string detectAircraftType(const std::vector<std::string>& fields,
                               std::string requested,const std::string& source) {
  if(requested=="fixed_wing" || requested=="multirotor" || requested=="vtol") return requested;
  if(hasLike(fields,"QTUN/") || hasLike(fields,"QTRN/") ||
     hasLike(fields,"vehicle_status/vtol") || hasLike(fields,"tiltrotor/")) return "vtol";
  if(hasLike(fields,"tecs_status") || hasLike(fields,"npfg_status") ||
     hasLike(fields,"airspeed_validated") || hasLike(fields,"vehicle_aero_angle") ||
     hasLike(fields,"APM/CTUN/")) return "fixed_wing";
  if(hasLike(fields,"APM/MOT/") || hasLike(fields,"APM/ESC/") ||
     hasLike(fields,"actuator_motors/")) return "multirotor";
  int outputs=0;
  for(const auto& field:fields)
    if(field.find("actuator_outputs/")!=std::string::npos ||
       field.find("RCOU/C")!=std::string::npos) ++outputs;
  // Four ArduPilot RCOU channels are normal on a fixed-wing aircraft too.
  // ArduPilot stays fixed-wing unless a stronger multirotor field was found.
  if(source!="ardupilot_bin" && outputs>=4) return "multirotor";
  return "fixed_wing";
}

void setState(Json& profile,const std::string& label,const std::string& field,
              const std::string& unit) {
  if(field.empty()) return;
  if(!profile.contains("state") || !profile["state"].is_array()) profile["state"]=Json::array();
  for(const auto& item:profile["state"])
    if(item.is_object() && item.value("field",std::string{})==field) return;
  profile["state"].push_back({{"label",label},{"field",field},{"unit",unit}});
}

Json motor(const std::string& field,size_t index,const std::string& control) {
  Json item={{"id","motor_"+std::to_string(index+1)},{"rpm",field},{"control",control},
             {"max_rpm",10000.0},{"direction",index%2?-1.0:1.0}};
  if(control=="pwm") {
    item["input_min"]=1000.0;
    item["input_max"]=2000.0;
  } else if(control=="normalized") {
    item["input_min"]=0.0;
    item["input_max"]=1.0;
  }
  return item;
}

Json motorList(const std::vector<std::string>& fields,const std::string& type,
               AutoMapResult& result) {
  Json motors=Json::array();
  const std::array<std::string,4> outputs={
    findAny(fields,{"actuator_motors/control[0]","actuator_motors/control[0].0","actuator_outputs/output[0]"}),
    findAny(fields,{"actuator_motors/control[1]","actuator_motors/control[0].1","actuator_outputs/output[1]"}),
    findAny(fields,{"actuator_motors/control[2]","actuator_motors/control[0].2","actuator_outputs/output[2]"}),
    findAny(fields,{"actuator_motors/control[3]","actuator_motors/control[0].3","actuator_outputs/output[3]"})
  };

  if(type=="fixed_wing") {
    auto rpm=findAny(fields,{"APM/MOT/#0/RPM","APM/ESC/#0/RPM"});
    auto throttle=findAny(fields,{"APM/RCOU/C3","APM/RCIN/C3"});
    if(!rpm.empty()) {
      motors.push_back(motor(rpm,0,"rpm"));
      addMatch(result,"fixed-wing propeller RPM",rpm);
    } else if(!throttle.empty()) {
      motors.push_back(motor(throttle,0,"pwm"));
      addMatch(result,"fixed-wing throttle",throttle);
    } else if(!outputs[0].empty()) {
      motors.push_back(motor(outputs[0],0,"normalized"));
      addMatch(result,"fixed-wing motor output",outputs[0]);
    }
    return motors;
  }

  if(result.source_format=="ardupilot_bin") {
    const std::array<std::string,4> esc={
      findAny(fields,{"APM/ESC/#0/RPM"}),findAny(fields,{"APM/ESC/#1/RPM"}),
      findAny(fields,{"APM/ESC/#2/RPM"}),findAny(fields,{"APM/ESC/#3/RPM"})
    };
    const std::array<std::string,4> pwm={
      findAny(fields,{"APM/RCOU/C1"}),findAny(fields,{"APM/RCOU/C2"}),
      findAny(fields,{"APM/RCOU/C3"}),findAny(fields,{"APM/RCOU/C4"})
    };
    for(size_t i=0;i<4;++i) {
      if(!esc[i].empty()) {
        motors.push_back(motor(esc[i],i,"rpm"));
        addMatch(result,"motor_"+std::to_string(i+1)+" RPM",esc[i]);
      } else if(!pwm[i].empty()) {
        motors.push_back(motor(pwm[i],i,"pwm"));
        addMatch(result,"motor_"+std::to_string(i+1)+" PWM",pwm[i]);
      }
    }
    return motors;
  }

  for(size_t i=0;i<outputs.size();++i) {
    if(outputs[i].empty()) continue;
    motors.push_back(motor(outputs[i],i,"normalized"));
    addMatch(result,"motor_"+std::to_string(i+1),outputs[i]);
  }
  return motors;
}

Json surfaceList(const std::vector<std::string>& fields,const std::string& type,
                 const std::string& source,AutoMapResult& result) {
  Json surfaces=Json::array();
  auto findSurface=[&](const std::string& id)->Json* {
    for(auto& item:surfaces) if(item.value("id",std::string{})==id) return &item;
    return nullptr;
  };
  auto addSurface=[&](const std::string& id,const std::string& command,
                      const std::string& feedback,double scale,double center,double limit) {
    if(command.empty() && feedback.empty()) return;
    auto* item=findSurface(id);
    if(!item) {
      surfaces.push_back({{"id",id},{"role",id},{"command",""},{"feedback",""},
                          {"scale",scale},{"input_center",center},{"limit_deg",limit}});
      item=&surfaces.back();
    }
    if(!command.empty()) (*item)["command"]=command;
    if(!feedback.empty()) (*item)["feedback"]=feedback;
    (*item)["scale"]=scale;
    (*item)["input_center"]=center;
    (*item)["limit_deg"]=limit;
    if(!command.empty()) addMatch(result,id+" command",command);
    if(!feedback.empty()) addMatch(result,id+" feedback",feedback);
  };

  if(source!="ardupilot_bin") {
    constexpr double rad_to_deg=57.29577951308232;
    auto roll_command=findAny(fields,{"vehicle_attitude_setpoint/roll_body","vehicle_attitude_setpoint/roll"});
    auto pitch_command=findAny(fields,{"vehicle_attitude_setpoint/pitch_body","vehicle_attitude_setpoint/pitch"});
    auto yaw_command=findAny(fields,{"vehicle_attitude_setpoint/yaw_body","vehicle_attitude_setpoint/yaw"});
    auto roll_feedback=findAny(fields,{"vehicle_attitude/roll"});
    auto pitch_feedback=findAny(fields,{"vehicle_attitude/pitch"});
    auto yaw_feedback=findAny(fields,{"vehicle_attitude/yaw"});
    addSurface("elevator",pitch_command,pitch_feedback,rad_to_deg,0.,30.);
    addSurface("aileron_left",roll_command,roll_feedback,rad_to_deg,0.,35.);
    addSurface("aileron_right",roll_command,roll_feedback,rad_to_deg,0.,35.);
    addSurface("rudder",yaw_command,yaw_feedback,rad_to_deg,0.,35.);
  } else if(type=="fixed_wing") {
    constexpr double pwm_to_deg=.05;
    auto channel=[&](int n) {
      const auto c=std::to_string(n);
      return std::pair{findAny(fields,{std::string_view{"APM/RCIN/C"+c}}),
                       findAny(fields,{std::string_view{"APM/RCOU/C"+c}})};
    };
    auto [left_command,left_feedback]=channel(1);
    auto [elevator_command,elevator_feedback]=channel(2);
    auto [rudder_command,rudder_feedback]=channel(4);
    addSurface("aileron_left",left_command,left_feedback,pwm_to_deg,1500.,30.);
    addSurface("aileron_right",left_command,left_feedback,pwm_to_deg,1500.,30.);
    addSurface("elevator",elevator_command,elevator_feedback,pwm_to_deg,1500.,30.);
    addSurface("rudder",rudder_command,rudder_feedback,pwm_to_deg,1500.,30.);
  }
  return surfaces;
}
} // namespace

AutoMapResult autoMap(const Json& seed,const std::vector<std::string>& fields,
                      const std::string& aircraft_type) {
  AutoMapResult result;
  result.profile=seed.is_object()?seed:Json::object();
  auto& p=result.profile;
  result.source_format=detectSource(fields);
  const auto type=detectAircraftType(fields,aircraft_type,result.source_format);

  p["source_format"]=result.source_format;
  p["aircraft_type"]=type;
  p["auto_map"]=true;
  p["mapping_version"]=2;
  if(!p.contains("namespace")) p["namespace"]="flight_replay_auto";
  if(!p.contains("display_hz")) p["display_hz"]=10.0;
  if(!p.contains("max_gap_s")) p["max_gap_s"]=0.6;
  if(!p.contains("wingspan_m")) p["wingspan_m"]=type=="multirotor"?1.2:2.0;

  auto geo_lat=findAny(fields,{"APM/POS/Lat","vehicle_global_position/lat","lat_deg"});
  auto geo_lon=findAny(fields,{"APM/POS/Lng","APM/POS/Lon","vehicle_global_position/lon","lon_deg"});
  auto geo_alt=findAny(fields,{"APM/POS/Alt","vehicle_global_position/alt","altitude","height_m"});
  auto local_x=findAny(fields,{"vehicle_local_position/x"});
  auto local_y=findAny(fields,{"vehicle_local_position/y"});
  auto local_z=findAny(fields,{"vehicle_local_position/z"});
  const bool have_geo=!geo_lat.empty()&&!geo_lon.empty()&&!geo_alt.empty();
  const bool have_local=!local_x.empty()&&!local_y.empty()&&!local_z.empty();
  const bool prefer_geo=result.source_format=="ardupilot_bin" || numericOrigin(p) || !have_local;

  if(have_geo && prefer_geo) {
    p["position"]={{"frame","geo_msl"},{"fields",{geo_lat,geo_lon,geo_alt}}};
    if(!p.contains("origin") || !p["origin"].is_object()) {
      p["origin"]={{"lat_deg",nullptr},{"lon_deg",nullptr},{"height_m",nullptr},
                   {"datum","msl"},{"vertical_datum","auto: first valid position sample"}};
    }
    addMatch(result,"position latitude",geo_lat);
    addMatch(result,"position longitude",geo_lon);
    addMatch(result,"position altitude",geo_alt);
    result.manual.push_back(numericOrigin(p)
      ? "已保留原 origin；请确认 POS/Alt 与 origin 的垂直基准一致。"
      : "生成时将用首帧经纬高补写临时 origin；正式分析前请核对高度基准。");
  } else if(have_local) {
    Json position={{"frame","ned"},{"fields",{local_x,local_y,local_z}}};
    auto xy_valid=findAny(fields,{"vehicle_local_position/xy_valid"});
    auto z_valid=findAny(fields,{"vehicle_local_position/z_valid"});
    auto xy_reset=findAny(fields,{"vehicle_local_position/xy_reset_counter"});
    auto z_reset=findAny(fields,{"vehicle_local_position/z_reset_counter"});
    if(!xy_valid.empty()) position["valid_fields"].push_back(xy_valid);
    if(!z_valid.empty()) position["valid_fields"].push_back(z_valid);
    if(!xy_reset.empty()) position["constant_fields"].push_back(xy_reset);
    if(!z_reset.empty()) position["constant_fields"].push_back(z_reset);
    p["position"]=std::move(position);
    addMatch(result,"local position",local_x+", "+local_y+", "+local_z);
    result.manual.push_back("本地 NED 轨迹已按 x=东、y=北、z=下转换；请确认原点与场地高程一致。");
  } else if(have_geo) {
    p["position"]={{"frame","geo_msl"},{"fields",{geo_lat,geo_lon,geo_alt}}};
    if(!p.contains("origin") || !p["origin"].is_object())
      p["origin"]={{"lat_deg",nullptr},{"lon_deg",nullptr},{"height_m",nullptr},
                   {"datum","msl"},{"vertical_datum","auto: first valid position sample"}};
    addMatch(result,"global position",geo_lat+", "+geo_lon+", "+geo_alt);
  } else {
    result.manual.push_back("未找到完整位置字段；请手工填写 position。");
  }

  auto roll=findAny(fields,{"APM/ATT/Roll","vehicle_attitude/roll"});
  auto pitch=findAny(fields,{"APM/ATT/Pitch","vehicle_attitude/pitch"});
  auto yaw=findAny(fields,{"APM/ATT/Yaw","vehicle_attitude/yaw"});
  if(!roll.empty() && !pitch.empty() && !yaw.empty()) {
    const bool degrees=result.source_format=="ardupilot_bin";
    p["attitude"]={{"frame",degrees?"frd_ned_rpy_deg":"frd_ned_rpy_rad"},
                   {"fields",{roll,pitch,yaw}}};
    addMatch(result,"attitude",roll+", "+pitch+", "+yaw);
  } else {
    const auto q0=findAny(fields,{"vehicle_attitude/q.00","vehicle_attitude/q[0]"});
    const auto q1=findAny(fields,{"vehicle_attitude/q.01","vehicle_attitude/q[1]"});
    const auto q2=findAny(fields,{"vehicle_attitude/q.02","vehicle_attitude/q[2]"});
    const auto q3=findAny(fields,{"vehicle_attitude/q.03","vehicle_attitude/q[3]"});
    if(!q0.empty() && !q1.empty() && !q2.empty() && !q3.empty()) {
      p["attitude"]={{"frame","frd_ned_wxyz"},{"fields",{q0,q1,q2,q3}}};
      addMatch(result,"attitude quaternion",q0+", "+q1+", "+q2+", "+q3);
      result.manual.push_back("四元数已按 q[0]=w、q[1..3]=x,y,z 识别；请用转弯段核对方向。");
    } else {
      result.manual.push_back("未找到完整姿态；模型将保持水平。");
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
  auto fillSource=[&](const char* key,const std::string& field) {
    if(!sources.contains(key) || !sources[key].is_string() || sources[key].get<std::string>().empty())
      sources[key]=field;
  };
  fillSource("voltage",voltage);
  fillSource("current",current);
  fillSource("temp",temperature);
  fillSource("feedback",pitch);
  fillSource("command",findAny(fields,{"vehicle_attitude_setpoint/pitch_body",
                                       "vehicle_attitude_setpoint/pitch"}));
  p["parts"]=std::move(parts);

  Json actuators=objectOrEmpty(p,"actuators");
  auto autoMotors=motorList(fields,type,result);
  auto autoSurfaces=surfaceList(fields,type,result.source_format,result);
  if(!actuators.contains("motors") || !actuators["motors"].is_array() || actuators["motors"].empty())
    actuators["motors"]=std::move(autoMotors);
  if(!actuators.contains("surfaces") || !actuators["surfaces"].is_array() || actuators["surfaces"].empty())
    actuators["surfaces"]=std::move(autoSurfaces);
  auto tilt=findAny(fields,{"APM/QTUN/Trn","vehicle_tiltrotor/tilt_angle",
                            "tiltrotor/tilt_angle","vehicle_motor_tilt/tilt_angle"});
  if(!tilt.empty() && !actuators.contains("tilt")) {
    const bool normalized=tilt.find("QTUN/Trn")!=std::string::npos;
    actuators["tilt"]={{"field",tilt},{"scale",normalized?90.0:1.0},
                       {"input_center",0.0},{"max_angle_deg",90.0}};
    addMatch(result,"VTOL tilt",tilt);
  }
  p["actuators"]=std::move(actuators);

  if(result.source_format=="unknown")
    result.manual.push_back("无法识别日志来源；请检查字段前缀或手工填写 position/attitude。");
  if(type=="multirotor")
    result.manual.push_back("请按实际机架核对电机编号和旋转方向。");
  if(type=="vtol")
    result.manual.push_back("请核对倾转方向、前飞姿态和电机编号。");
  if(result.matches.empty())
    result.manual.push_back("没有可自动绑定的数据；请在字段列表中选择正确字段并编辑 JSON。");
  return result;
}
} // namespace flight
