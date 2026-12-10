#include "replay.hpp"
#include "aircraft_base_link_stl.hpp"
#include "aircraft_battery_stl.hpp"
#include "aircraft_elevator_stl.hpp"
#include "aircraft_motor_stl.hpp"
#include "aircraft_parts_json.hpp"
#include "aircraft_urdf.hpp"
#include <pj_base/builtin/frame_transforms_codec.hpp>
#include <pj_base/builtin/grid_map_codec.hpp>
#include <pj_base/builtin/poses_in_frame_codec.hpp>
#include <pj_base/builtin/scene_entities_codec.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <limits>
#include <numbers>
#include <optional>
#include <sstream>
#include <vector>

namespace flight {
std::vector<FlightAsset> nativeAssets() {
  const auto asset=[](const char* name,const auto& bytes) {
    return FlightAsset{name,std::vector<std::uint8_t>(bytes,bytes+std::size(bytes))};
  };
  return {
    asset("aircraft.urdf",kAircraftUrdf),
    asset("meshes/base_link.stl",kAircraftBaseLinkStl),
    asset("meshes/motor_1.stl",kAircraftMotorStl),
    asset("meshes/battery_1.stl",kAircraftBatteryStl),
    asset("meshes/elevator.stl",kAircraftElevatorStl),
  };
}
namespace {
using namespace PJ::sdk;
const std::string world="flight_enu";
const ColorRGBA blue{39,144,225,255},amber{239,138,35,255},violet{166,84,190,255},green{43,147,111,255},
  unknown{102,115,122,255};
using Values=std::array<double,4>;
struct Row { Time t; Values v{}; bool valid=true; };
using Rows=std::vector<Row>;
Time ticks(double sec) {
  require(std::isfinite(sec) && sec>=.000001 && sec<=86400.,"Invalid time interval (s)");
  return static_cast<Time>(std::llround(sec*1e9));
}
long double elapsed(Time a,Time b){return static_cast<long double>(b)-a;}
Series sorted(Series raw,const std::string& field) {
  require(!raw.empty(),"Empty field: "+field);
  size_t n=0;
  for(auto x:raw) {
    require(!n || x.t>=raw[n-1].t,"Non-monotonic field: "+field);
    if(n && raw[n-1].t==x.t) raw[n-1]=x; else raw[n++]=x;
  }
  raw.resize(n);return raw;
}
Rows readTuples(const Json& group,size_t dims,const Reader& read) {
  auto names=group.at("fields").get<std::vector<std::string>>();
  require(names.size()==dims,"Wrong number of components for "+group.at("frame").get<std::string>());
  auto scale=group.value("scale",std::vector<double>(dims,1));
  require(scale.size()==dims,"Wrong number of scale factors");
  for(double v:scale) require(std::isfinite(v) && v!=0,"Invalid scale");
  auto masks=group.value("valid_fields",std::vector<std::string>{});
  auto fixed=group.value("constant_fields",std::vector<std::string>{});
  names.insert(names.end(),masks.begin(),masks.end());names.insert(names.end(),fixed.begin(),fixed.end());
  std::vector<Series> cols;
  for(const auto& name:names) cols.push_back(sorted(read(name),name));
  std::vector<size_t> cursor(cols.size());std::vector<std::optional<double>> origin(fixed.size());
  Rows rows;rows.reserve(cols[0].size());
  for(const auto& anchor:cols[0]) {
    Row row{anchor.t};
    for(size_t i=0;i<cols.size();++i) {
      auto& col=cols[i];auto& j=cursor[i];
      while(j<col.size() && col[j].t<anchor.t) ++j;
      if(j==col.size() || col[j].t!=anchor.t || !std::isfinite(col[j].value)) {row.valid=false;continue;}
      double v=col[j].value;
      if(i<dims){row.v[i]=v*scale[i];if(!std::isfinite(row.v[i])) row.valid=false;}
      else if(i<dims+masks.size()) {if(v==0) row.valid=false;}
      else if(row.valid) {
        auto& initial=origin[i-dims-masks.size()];
        // A changed reset/reference counter means the local frame was re-based.
        // Keep the reset sample as a visible gap and reopen the trajectory on
        // the next sample instead of interpolating across mismatched frames.
        if(initial && *initial!=v) row.valid=false;
        initial=v;
      }
    }
    rows.push_back(row);
  }
  return rows;
}
Rows positions(const Json& group,const Json& cfg,const Reader& read) {
  auto f=group.at("frame").get<std::string>();auto rows=readTuples(group,3,read);
  for(auto& r:rows) if(r.valid) {
    if(f.rfind("geo_",0)==0 && (std::abs(r.v[0])>90 || std::abs(r.v[1])>180)) {r.valid=false;continue;}
    auto p=coordinates(f,r.v,cfg);r.v={p.x,p.y,p.z,0};
  }
  return rows;
}
Rows attitudes(const Json& group,const Reader& read) {
  auto f=group.at("frame").get<std::string>();bool euler=f=="frd_ned_rpy_deg" || f=="frd_ned_rpy_rad";
  require(euler || f=="frd_ned_wxyz" || f=="flu_enu_xyzw","Unsupported attitude convention: "+f);
  auto rows=readTuples(group,euler?3:4,read);
  for(auto& r:rows) if(r.valid) {
    try {auto q=orientation(f,r.v);r.v={q.x,q.y,q.z,q.w};}
    catch(const std::runtime_error&) {r.valid=false;}
  }
  return rows;
}
Quat asQuat(const Row& r){return {r.v[0],r.v[1],r.v[2],r.v[3]};}
Vec xyz(const Row& r){return {r.v[0],r.v[1],r.v[2]};}
std::optional<Quat> at(const Rows& att,Time t,Time gap) {
  auto b=std::lower_bound(att.begin(),att.end(),t,[](const Row& r,Time x){return r.t<x;});
  if(b==att.end()) return {};
  if(b->t==t) return b->valid?std::optional(asQuat(*b)):std::nullopt;
  if(b==att.begin()) return {};
  auto a=b-1;auto dt=elapsed(a->t,b->t);
  if(!a->valid || !b->valid || dt>gap) return {};
  return slerp(asQuat(*a),asQuat(*b),double(elapsed(a->t,t)/dt));
}
bool numericOrigin(const Json& cfg) {
  if(!cfg.contains("origin") || !cfg["origin"].is_object()) return false;
  const auto& origin=cfg["origin"];
  for(const auto* key:{"lat_deg","lon_deg","height_m"}) {
    if(!origin.contains(key) || !origin[key].is_number()) return false;
    if(!std::isfinite(origin[key].get<double>())) return false;
  }
  return std::abs(origin["lat_deg"].get<double>())<=90. &&
         std::abs(origin["lon_deg"].get<double>())<=180.;
}

std::optional<std::array<double,3>> firstSynchronizedReference(
    const std::vector<std::string>& fields,const Reader& read) {
  std::array<Series,3> columns;
  for(size_t i=0;i<fields.size();++i) columns[i]=sorted(read(fields[i]),fields[i]);
  for(const auto& anchor:columns[0]) {
    std::array<double,3> value{};
    value[0]=anchor.value;
    bool same_time=std::isfinite(value[0]);
    for(size_t i=1;i<columns.size() && same_time;++i) {
      const auto it=std::lower_bound(columns[i].begin(),columns[i].end(),anchor.t,
        [](const Sample& sample,Time t){return sample.t<t;});
      same_time=it!=columns[i].end() && it->t==anchor.t && std::isfinite(it->value);
      if(same_time) value[i]=it->value;
    }
    if(same_time) return value;
  }
  return {};
}

bool resolveOrigin(Json& cfg,const Reader& read,Build& result) {
  if(numericOrigin(cfg)) return true;
  if(!cfg.contains("origin") || !cfg["origin"].is_object()) return false;
  const auto& origin=cfg["origin"];
  if(!origin.contains("source_fields") || !origin["source_fields"].is_array() ||
     origin["source_fields"].size()!=3) return false;
  try {
    const auto fields=origin["source_fields"].get<std::vector<std::string>>();
    const auto value=firstSynchronizedReference(fields,read);
    if(!value) {
      result.warnings.push_back("reference origin fields have no synchronized finite sample; "
                                "geographic layers are omitted");
      return false;
    }
    cfg["origin"]["lat_deg"]=(*value)[0];
    cfg["origin"]["lon_deg"]=(*value)[1];
    cfg["origin"]["height_m"]=(*value)[2];
    cfg["origin"]["resolved_from_log"]=true;
    return true;
  } catch(const std::exception& e) {
    result.warnings.push_back("reference origin cannot be read: "+std::string(e.what())+
                              "; geographic layers are omitted");
    return false;
  }
}
SceneEntity entity(const char* id,Time t){SceneEntity e;e.id=id;e.frame_id=world;e.timestamp_ns=t;return e;}
Entry pack(Time t,SceneEntity e){SceneEntities s;s.entities.push_back(std::move(e));return {t,PJ::serializeSceneEntities(s)};}
Entry clearAt(Time t) {
  SceneEntities s;s.deletions.push_back({SceneEntityDeletion::Type::kAll,t,{}});return {t,PJ::serializeSceneEntities(s)};
}
SpherePrimitive marker(Vec v,double d,ColorRGBA color) {
  SpherePrimitive s;s.pose.position=v;s.size={d,d,d};s.color=color;return s;
}
// The stock Scene3D renderer currently counts TextPrimitive values as skipped.
// Build a small vector font from line-list segments so replay labels remain
// visible in the native SceneEntities path used by the shipped application.
using GlyphSegment=std::array<double,4>;
std::vector<GlyphSegment> glyph(char ch) {
  switch(ch) {
    case 'A': return {{0,0,2,6},{2,6,4,0},{1,2,3,2}};
    case 'B': return {{0,0,0,6},{0,6,3,6},{3,6,4,5},{4,5,4,3.5},{3,3,0,3},
                      {3,3,4,2.5},{4,2.5,4,1},{4,1,3,0},{3,0,0,0}};
    case 'C': return {{4,6,1,6},{1,6,0,5},{0,5,0,1},{0,1,1,0},{1,0,4,0},{4,0,4,1}};
    case 'D': return {{0,0,0,6},{0,6,2.5,6},{2.5,6,4,4.5},{4,4.5,4,1.5},
                      {4,1.5,2.5,0},{2.5,0,0,0}};
    case 'E': return {{4,0,0,0},{0,0,0,6},{0,6,4,6},{0,3,3,3}};
    case 'F': return {{0,0,0,6},{0,6,4,6},{0,3,3,3}};
    case 'G': return {{4,5,3,6},{3,6,1,6},{1,6,0,5},{0,5,0,1},{0,1,1,0},
                      {1,0,3,0},{3,0,4,1},{4,1,4,3},{4,3,2,3}};
    case 'H': return {{0,0,0,6},{4,0,4,6},{0,3,4,3}};
    case 'I': return {{0,6,4,6},{2,6,2,0},{0,0,4,0}};
    case 'J': return {{4,6,4,1},{4,1,3,0},{3,0,1,0},{1,0,0,1}};
    case 'K': return {{0,0,0,6},{4,6,0,3},{0,3,4,0}};
    case 'L': return {{0,6,0,0},{0,0,4,0}};
    case 'M': return {{0,0,0,6},{0,6,2,3},{2,3,4,6},{4,6,4,0}};
    case 'N': return {{0,0,0,6},{0,6,4,0},{4,0,4,6}};
    case 'O': return {{1,0,0,1},{0,1,0,5},{0,5,1,6},{1,6,3,6},
                      {3,6,4,5},{4,5,4,1},{4,1,3,0},{3,0,1,0}};
    case 'P': return {{0,0,0,6},{0,6,3,6},{3,6,4,5},{4,5,4,3},
                      {4,3,3,2},{3,2,0,2}};
    case 'Q': return {{1,0,0,1},{0,1,0,5},{0,5,1,6},{1,6,3,6},
                      {3,6,4,5},{4,5,4,1},{4,1,3,0},{3,0,1,0},{2,2,4,0}};
    case 'R': return {{0,0,0,6},{0,6,3,6},{3,6,4,5},{4,5,4,3},
                      {4,3,3,2},{3,2,0,2},{2,2,4,0}};
    case 'S': return {{4,5,3,6},{3,6,1,6},{1,6,0,5},{0,5,0,4},{0,4,1,3},
                      {1,3,3,3},{3,3,4,2},{4,2,4,1},{4,1,3,0},{3,0,1,0},{1,0,0,1}};
    case 'T': return {{0,6,4,6},{2,6,2,0}};
    case 'U': return {{0,6,0,1},{0,1,1,0},{1,0,3,0},{3,0,4,1},{4,1,4,6}};
    case 'V': return {{0,6,2,0},{2,0,4,6}};
    case 'W': return {{0,6,1,0},{1,0,2,4},{2,4,3,0},{3,0,4,6}};
    case 'X': return {{0,0,4,6},{0,6,4,0}};
    case 'Y': return {{0,6,2,3},{4,6,2,3},{2,3,2,0}};
    case 'Z': return {{0,6,4,6},{4,6,0,0},{0,0,4,0}};
    case '0': return {{1,0,0,1},{0,1,0,5},{0,5,1,6},{1,6,3,6},
                      {3,6,4,5},{4,5,4,1},{4,1,3,0},{3,0,1,0}};
    case '1': return {{1,5,2,6},{2,6,2,0},{1,0,3,0}};
    case '2': return {{0,5,1,6},{1,6,3,6},{3,6,4,5},{4,5,4,4},
                      {4,4,0,0},{0,0,4,0}};
    case '3': return {{0,6,4,6},{4,6,4,0},{4,0,0,0},{1,3,4,3}};
    case '4': return {{3,0,3,6},{3,6,0,2},{0,2,4,2}};
    case '5': return {{4,6,0,6},{0,6,0,3},{0,3,3,3},{3,3,4,2},
                      {4,2,4,1},{4,1,3,0},{3,0,1,0},{1,0,0,1}};
    case '6': return {{4,5,3,6},{3,6,1,6},{1,6,0,5},{0,5,0,1},
                      {0,1,1,0},{1,0,3,0},{3,0,4,1},{4,1,4,2},
                      {4,2,3,3},{3,3,0,3}};
    case '7': return {{0,6,4,6},{4,6,1,0}};
    case '8': return {{1,0,0,1},{0,1,0,2},{0,2,1,3},{1,3,3,3},
                      {3,3,4,2},{4,2,4,1},{4,1,3,0},{3,0,1,0},
                      {1,0,0,1},{0,1,0,5},{0,5,1,6},{1,6,3,6},
                      {3,6,4,5},{4,5,4,2}};
    case '9': return {{0,5,1,6},{1,6,3,6},{3,6,4,5},{4,5,4,1},
                      {4,1,3,0},{3,0,1,0},{1,0,0,1},{0,1,0,2},
                      {0,2,1,3},{1,3,4,3}};
    case '.': return {{0,0,1,0},{.5,0,.5,.5}};
    case ':': return {{.5,1,.5,1.5},{.5,4,.5,4.5}};
    case '-': return {{1,3,3,3}};
    case '+': return {{1,3,3,3},{2,2,2,4}};
    case '/': return {{0,0,4,6}};
    case '_': return {{0,0,4,0}};
    case '[': return {{3,0,1,0},{1,0,1,6},{1,6,3,6}};
    case ']': return {{1,0,3,0},{3,0,3,6},{3,6,1,6}};
    case '?': return {{0,5,1,6},{1,6,2,6},{2,6,3,5},{3,5,3,4},
                      {3,4,2,3},{2,3,2,2},{2,1,2,1.5}};
    case ' ': return {};
    default: return glyph('?');
  }
}
constexpr double kLabelAzimuth=.72, kLabelElevation=.30;
constexpr double kLabelHeight=.085;
enum class LabelPlane { camera, ground };
Vec screenRight() {
  return {-std::sin(kLabelAzimuth),std::cos(kLabelAzimuth),0.};
}
Vec screenUp() {
  return {-std::sin(kLabelElevation)*std::cos(kLabelAzimuth),
          -std::sin(kLabelElevation)*std::sin(kLabelAzimuth),std::cos(kLabelElevation)};
}
Vec screenOffset(Vec v,double x,double y) {
  const auto right=screenRight(),up=screenUp();
  return {v.x+right.x*x+up.x*y,v.y+right.y*x+up.y*y,v.z+right.z*x+up.z*y};
}
std::vector<std::string> labelLines(const std::string& s) {
  std::vector<std::string> lines;
  std::istringstream input(s);std::string line;
  while(std::getline(input,line))lines.push_back(line);
  if(lines.empty())lines.push_back({});
  return lines;
}
double labelWidth(const std::string& s,double height) {
  std::size_t columns=0;
  for(const auto& line:labelLines(s))columns=std::max(columns,line.size());
  return columns?((columns*6-1)*(height/6.)):0.;
}
LinePrimitive label(Vec v,std::string s,ColorRGBA color,double height=kLabelHeight,
                    LabelPlane plane=LabelPlane::camera) {
  LinePrimitive text;
  text.type=LineType::kLineList;
  text.thickness=3;
  text.scale_invariant=true;
  text.color=color;
  if(s.empty()) return text;
  std::transform(s.begin(),s.end(),s.begin(),[](unsigned char c){return static_cast<char>(std::toupper(c));});
  const double cell=height/6., advance=6*cell, line_step=height*1.35;
  const auto lines=labelLines(s);
  // Scene3D has no billboard text path here. Put the vector font in the plane facing the
  // acceptance camera so its baseline reads left-to-right and its glyphs remain upright.
  const auto right=plane==LabelPlane::ground?Vec{1,0,0}:screenRight();
  const auto up=plane==LabelPlane::ground?Vec{0,1,0}:screenUp();
  const Vec center=screenOffset(v,height*.35,height*.35);
  for(size_t line_index=0;line_index<lines.size();++line_index) {
    const auto& line=lines[line_index];
    const double width=(line.size()*6-1)*cell;
    const double baseline=(double(lines.size()-1)*.5-double(line_index))*line_step;
    for(size_t n=0;n<line.size();++n) {
      for(const auto& segment:glyph(line[n])) {
        const double ox=n*advance-width*.5;
        const auto point=[&](double gx,double gy) {
          const double x=ox+gx, y=(gy-3.)*cell+baseline;
          return Vec{center.x+right.x*x+up.x*y,center.y+right.y*x+up.y*y,center.z+right.z*x+up.z*y};
        };
        const auto a=point(segment[0]*cell,segment[1]),b=point(segment[2]*cell,segment[3]);
        text.points.push_back({a.x,a.y,a.z});
        text.points.push_back({b.x,b.y,b.z});
      }
    }
  }
  return text;
}
LinePrimitive line(ColorRGBA color){LinePrimitive l;l.thickness=2;l.color=color;l.scale_invariant=true;return l;}
void endLine(SceneEntity& e,LinePrimitive& l,ColorRGBA c){if(l.points.size()>1)e.lines.push_back(std::move(l));l=line(c);}
void addPoint(LinePrimitive& line,Vec v){line.points.push_back({v.x,v.y,v.z});}
LinePrimitive leader(Vec from,Vec to,ColorRGBA color) {
  auto l=line(color);l.thickness=2;
  addPoint(l,from);addPoint(l,to);
  return l;
}
TrianglePrimitive aircraft(Pose p,double span) {
  TrianglePrimitive mesh;mesh.pose=p;mesh.color={220,86,51,255};
  // The local nose points along +X; +Y is the left wing; the fin points up.
  mesh.points={{.62,0,0},{-.30,.10,0},{-.30,-.10,0},{.02,0,.12},{-.19,.50,0},{.15,.02,0},
               {-.19,-.50,0},{-.47,0,0},{-.46,0,.20},{-.35,.20,0},{-.35,-.20,0}};
  for(auto& v:mesh.points){v.x*=span;v.y*=span;v.z*=span;}
  mesh.indices={0,1,3,0,3,2,1,2,3,2,1,0,4,5,1,6,2,5,7,8,1,7,9,1,7,2,10};
  const auto faces=mesh.indices;
  for(size_t i=0;i<faces.size();i+=3) mesh.indices.insert(mesh.indices.end(),{faces[i],faces[i+2],faces[i+1]});
  return mesh;
}
Vec sitePoint(const Json& a,const std::string& frame,const Json& cfg){
  require(a.is_array() && a.size()==3,"Site point requires 3 coordinates");
  return coordinates(frame,{a[0].get<double>(),a[1].get<double>(),a[2].get<double>(),0},cfg);
}
Layer ground(const Json& cfg,const std::filesystem::path& base,Time t) {
  auto file=cfg.at("terrain").at("file").get<std::string>();
  auto g=loadJson(base/std::filesystem::u8path(file));auto& z=g.at("z");
  require(g.at("frame")==world && g.at("vertical")=="local_up_m","Grid must declare flight_enu and local_up_m");
  if(g.contains("origin")) {
    const auto& o=cfg.at("origin");const auto& d=g.at("origin");
    for(const auto key:{"lat_deg","lon_deg","height_m"}) {
      double tol=std::string_view(key)=="height_m"?.01:1e-8;
      require(std::abs(o.at(key).get<double>()-d.at(key).get<double>())<tol,"DEM and log reference origins differ");
    }
    require(o.at("datum")==d.at("datum") && o.at("vertical_datum")==d.at("vertical_datum"),"DEM and log datums differ");
  }
  require(z.is_array()&&!z.empty() && z.size()<=1024 && z[0].is_array() &&
          !z[0].empty() && z[0].size()<=1024,"Invalid terrain grid (maximum 1024 x 1024)");
  GridMap m;m.timestamp_ns=t;m.frame_id=world;m.origin.position={g.at("x0"),g.at("y0"),0};m.cell_size={g.at("dx"),g.at("dy")};
  require(m.cell_size.x>0 && m.cell_size.y>0,"Grid spacing must be positive metres");
  m.row_count=uint32_t(z.size());m.column_count=uint32_t(z[0].size());m.cell_stride=4;m.row_stride=4*m.column_count;
  PointField channel;channel.name="elevation";channel.datatype=PointField::Datatype::kFloat32;channel.count=1;
  m.fields.push_back(channel);std::vector<float> cells;
  for(auto& row:z){require(row.is_array()&&row.size()==m.column_count,"Ragged terrain grid");
    for(auto& v:row)cells.push_back(v.is_null()?std::numeric_limits<float>::quiet_NaN():v.get<float>());}
  m.data={reinterpret_cast<const uint8_t*>(cells.data()),cells.size()*sizeof(float)};
  return {"terrain","kGridMap",{{t,PJ::serializeGridMap(m)}}};
}
struct State { std::string label,unit,field; Time age; Series values; };
struct Metric {
  std::string id,name,short_name,field,unit;
  std::string role,source,value_kind="measured",raw_field,estimated_from;
  int instance=1;
  Vec anchor;
  Time age;
  Series values;
};
struct Part {
  std::string id,name;
  Vec install,color;
  const char* mesh=nullptr;
  std::size_t mesh_size=0;
  bool hinge=false;
  std::vector<Metric> metrics;
};
struct Reading { double value=0.; bool held=false; };

enum class AircraftKind { fixed_wing, multirotor, vtol };
struct MotorSpec {
  std::string id,field,control="auto";
  double max_rpm=10000.;
  double direction=1.;
  double input_min=0.;
  double input_max=1.;
  Series values;
  double angle=0.;
};
struct SurfaceSpec {
  std::string id,role;
  double limit_deg=30.;
  double scale=1.;
  double input_center=0.;
  struct Binding {
    std::string role,field,unit="deg",value_kind="missing",source,raw_field,estimated_from;
    int instance=1;
    Series values;
    bool usable(bool feedback_mode) const {
      if(field.empty() || values.empty() || value_kind=="missing" || value_kind=="unverified")
        return false;
      return feedback_mode ? value_kind=="measured" :
        (value_kind=="command" || value_kind=="estimated" ||
         value_kind=="rc_input" || value_kind=="pwm_output");
    }
  };
  Binding command,feedback,pwm_output;
  std::vector<const Binding*> bindings() const {
    std::vector<const Binding*> out;
    if(!command.field.empty()) out.push_back(&command);
    if(!pwm_output.field.empty()) out.push_back(&pwm_output);
    if(!feedback.field.empty()) out.push_back(&feedback);
    return out;
  }
};
struct TiltSpec {
  std::string field;
  double scale=1.;
  double input_center=0.;
  double max_angle_deg=90.;
  Series values;
};
struct AircraftRig {
  AircraftKind kind=AircraftKind::fixed_wing;
  std::vector<MotorSpec> motors;
  std::vector<SurfaceSpec> surfaces;
  std::optional<TiltSpec> tilt;
};

std::string joinFields(const Json& group,const char* key="fields") {
  std::string out;
  for(const auto& field:group.value(key,std::vector<std::string>{})) {
    if(!out.empty()) out+=", ";
    out+=field;
  }
  return out.empty()?"<missing>":out;
}
void appendMappingDetails(Build& result,const Json& cfg,const Rows& pos,const Rows& att,
                          const Rows& target,const std::vector<State>& states,
                          const std::vector<Part>& parts,const AircraftRig& rig) {
  std::ostringstream out;
  out<<"FLIGHT ENU = (+East, +North, +Up); source NED is converted as (y, x, -z).\n";
  if(cfg.contains("origin") && cfg["origin"].is_object()) {
    const auto& origin=cfg["origin"];
    out<<"ORIGIN / ";
    if(origin.contains("source_fields"))
      out<<"source_fields=["<<joinFields(origin,"source_fields")<<"]; ";
    else
      out<<"numeric="<<origin.value("lat_deg",0.)<<", "<<origin.value("lon_deg",0.)<<", "
         <<origin.value("height_m",0.)<<" m; ";
    out<<"datum="<<origin.value("datum",std::string("unknown"))<<" / "
       <<origin.value("vertical_datum",std::string("unknown"))<<"\n";
  } else {
    out<<"ORIGIN / missing (local geometry remains available; geographic layers require a verified origin)\n";
  }
  if(cfg.contains("position")) {
    const auto& group=cfg["position"];
    out<<"POSITION / frame="<<group.value("frame",std::string("unknown"))
       <<" / field="<<joinFields(group)<<" / samples="<<pos.size()<<"\n";
  }
  if(cfg.contains("attitude")) {
    const auto& group=cfg["attitude"];
    out<<"ATTITUDE / frame="<<group.value("frame",std::string("unknown"))
       <<" / field="<<joinFields(group)<<" / samples="<<att.size()<<"\n";
  } else {
    out<<"ATTITUDE / missing / validity=unknown\n";
  }
  if(cfg.contains("target")) {
    const auto& group=cfg["target"];
    out<<"TARGET / frame="<<group.value("frame",std::string("unknown"))
       <<" / field="<<joinFields(group)<<" / samples="<<target.size()<<"\n";
  }
  for(const auto& state:states) {
    out<<"STATE / label="<<state.label<<" / unit="<<(state.unit.empty()?"<none>":state.unit)
       <<" / samples="<<state.values.size()<<" / source_field="<<state.field<<"\n";
  }
  for(const auto& part:parts) {
    for(const auto& metric:part.metrics) {
      const bool has_values=!metric.values.empty();
      out<<"PART / part="<<part.id<<" / field="<<metric.id
         <<" / source_field="<<(metric.field.empty()?"<missing>":metric.field)
         <<" / unit="<<(metric.unit.empty()?"<none>":metric.unit)
         <<" / source="<<(metric.source.empty()?"mapping":metric.source)
         <<" / instance="<<metric.instance
         <<" / value_kind="<<metric.value_kind
         <<" / validity="<<(has_values?std::to_string(metric.values.size())+" samples":"missing")
         <<"\n";
    }
  }
  for(const auto& surface:rig.surfaces) {
    for(const auto* binding:surface.bindings()) {
      if(binding->field.empty()) continue;
      const bool has_values=!binding->values.empty();
      out<<"PART / part="<<surface.id<<" / field="<<binding->role
         <<" / source_field="<<binding->field
         <<" / unit="<<(binding->unit.empty()?"<none>":binding->unit)
         <<" / source="<<(binding->source.empty()?"mapping":binding->source)
         <<" / instance="<<binding->instance
         <<" / value_kind="<<binding->value_kind
         <<" / validity="<<(has_values?std::to_string(binding->values.size())+" samples":"missing")
         <<"\n";
    }
  }
  result.mapping_details=out.str();
}

Quat axisAngle(Vec axis,double angle) {
  double n=std::hypot(axis.x,axis.y,axis.z);
  require(std::isfinite(n)&&n>1e-12,"Invalid joint axis");
  double s=std::sin(angle*.5)/n;
  return {axis.x*s,axis.y*s,axis.z*s,std::cos(angle*.5)};
}
Vec point3(const Json& v,const std::string& what) {
  require(v.is_array()&&v.size()==3,what+" requires 3 coordinates");
  return {v[0].get<double>(),v[1].get<double>(),v[2].get<double>()};
}
ColorRGBA partColor(Vec c) {
  auto channel=[](double v){return static_cast<uint8_t>(std::llround(std::clamp(v,0.,1.)*255.));};
  return {channel(c.x),channel(c.y),channel(c.z),255};
}
std::pair<const char*,std::size_t> mesh(const std::string& id) {
  if(id=="base_link")return {kAircraftBaseLinkStl,sizeof(kAircraftBaseLinkStl)-1};
  if(id=="motor_1")return {kAircraftMotorStl,sizeof(kAircraftMotorStl)-1};
  if(id=="battery_1")return {kAircraftBatteryStl,sizeof(kAircraftBatteryStl)-1};
  if(id=="elevator")return {kAircraftElevatorStl,sizeof(kAircraftElevatorStl)-1};
  require(false,"No embedded mesh for part: "+id);
  return {};
}
bool shown(const std::string& id,const BuildOptions& o) {
  if(id=="rpm")return o.show_rpm;
  if(id=="voltage"||id=="current")return o.show_voltage;
  if(id=="temp")return o.show_temperature;
  if(id=="command")return o.show_command;
  if(id=="feedback")return o.show_feedback;
  return false;
}
std::optional<Reading> readingAt(const Metric& m,Time t) {
  if(m.values.empty())return {};
  auto b=std::upper_bound(m.values.begin(),m.values.end(),t,[](Time x,const Sample& s){return x<s.t;});
  while(b!=m.values.begin()) {
    --b;
    if(std::isfinite(b->value) && elapsed(b->t,t)<=m.age)
      return Reading{b->value,b->t!=t};
    if(b->t<t && elapsed(b->t,t)>m.age)break;
  }
  return {};
}
[[maybe_unused]] std::string metricText(const Metric& m,const std::optional<Reading>& r) {
  if(!r)return m.name+"  -- [缺测]";
  std::ostringstream out;out<<std::fixed<<std::setprecision(m.id=="rpm"?0:(m.id=="voltage"||m.id=="current"?2:1));
  out<<m.name<<"  "<<r->value;
  if(!m.unit.empty())out<<" "<<m.unit;
  if(r->held)out<<" [保持]";
  return out.str();
}
std::string metricTextAscii(const Metric& m,const std::optional<Reading>& r) {
  if(!r)return m.short_name+" -- [MISSING]";
  if(m.value_kind=="unverified")return m.short_name+" -- [UNVERIFIED]";
  std::ostringstream out;out<<std::fixed<<std::setprecision(m.id=="rpm"?0:(m.id=="voltage"||m.id=="current"?2:1));
  out<<m.short_name<<"  "<<r->value;
  if(!m.unit.empty())out<<" "<<m.unit;
  if(r->held)out<<" [HOLD]";
  return out.str();
}

std::optional<Reading> readingAt(const Series& values,Time t,Time age) {
  if(values.empty())return {};
  auto b=std::upper_bound(values.begin(),values.end(),t,[](Time x,const Sample& s){return x<s.t;});
  while(b!=values.begin()) {
    --b;
    if(std::isfinite(b->value) && elapsed(b->t,t)<=age)
      return Reading{b->value,b->t!=t};
    if(b->t<t && elapsed(b->t,t)>age)break;
  }
  return {};
}

Series readMotion(const Reader& read,const std::string& field,double scale,
                  Build& result,const std::string& role) {
  if(field.empty())return {};
  try {
    auto values=sorted(read(field),field);
    if(scale!=1.) for(auto& sample:values)sample.value*=scale;
    return values;
  } catch(const std::exception& e) {
    result.warnings.push_back(role+" ("+field+"): "+e.what());
    return {};
  }
}

void applyValidityFields(Series& values,const Json& binding,const Reader& read,
                         const std::string& role,Build& result) {
  const auto masks=binding.value("validity_fields",std::vector<std::string>{});
  for(const auto& field:masks) {
    try {
      const auto valid=sorted(read(field),field);
      size_t j=0;
      for(auto& sample:values) {
        while(j<valid.size() && valid[j].t<sample.t) ++j;
        if(j==valid.size() || valid[j].t!=sample.t || !std::isfinite(valid[j].value) || valid[j].value==0.)
          sample.value=std::numeric_limits<double>::quiet_NaN();
      }
    } catch(const std::exception& e) {
      result.warnings.push_back(role+" validity ("+field+"): "+e.what());
    }
  }
}

SurfaceSpec::Binding readSurfaceBinding(const Json& item,const std::string& key,
                                        const std::string& role,const Reader& read,
                                        Build& result) {
  SurfaceSpec::Binding out;
  out.role=role;
  if(!item.contains(key)) return out;
  const auto& value=item.at(key);
  if(value.is_string()) {
    out.field=value.get<std::string>();
    out.source="legacy mapping";
    out.unit=role=="feedback"?"deg":"raw";
    out.value_kind=role=="feedback"?"unverified":"command";
    if(item.contains(key+"_value_kind") && item[key+"_value_kind"].is_string())
      out.value_kind=item[key+"_value_kind"].get<std::string>();
    if(item.contains(key+"_unit") && item[key+"_unit"].is_string())
      out.unit=item[key+"_unit"].get<std::string>();
  } else if(value.is_object()) {
    out.field=value.value("field",std::string{});
    out.unit=value.value("unit",std::string(role=="feedback"?"deg":"raw"));
    out.value_kind=value.value("value_kind",
      std::string(role=="feedback"?"unverified":"command"));
    out.source=value.value("source",std::string("mapping"));
    out.raw_field=value.value("raw_field",std::string{});
    if(value.contains("estimated_from") && value["estimated_from"].is_string())
      out.estimated_from=value["estimated_from"].get<std::string>();
    out.instance=value.value("instance",1);
    if(out.field.empty()) return out;
    out.values=readMotion(read,out.field,1.,result,role);
    applyValidityFields(out.values,value,read,role,result);
    if(!out.values.empty()) return out;
  }
  if(!out.field.empty() && out.value_kind=="unverified") {
    result.warnings.push_back(role+" binding is unverified and will not be drawn as measured: "+
                              out.field);
  } else if(!out.field.empty()) {
    out.values=readMotion(read,out.field,1.,result,role);
    Json b={{"validity_fields",Json::array()}};
    if(item.contains(key) && item.at(key).is_object()) b=item.at(key);
    applyValidityFields(out.values,b,read,role,result);
  }
  return out;
}

AircraftRig loadRig(const Json& cfg,const std::vector<Part>& parts,const Reader& read,
                    const BuildOptions& options,Build& result) {
  AircraftRig rig;
  std::string requested=options.aircraft_type;
  if(requested.empty() || requested=="auto") requested=cfg.value("aircraft_type",std::string("auto"));
  const Json actuators=cfg.value("actuators",Json::object());
  if(!actuators.is_object())require(false,"actuators must be an object");

  size_t motor_index=0;
  for(const auto& item:actuators.value("motors",Json::array())) {
    MotorSpec motor;
    motor.id=item.value("id","motor_"+std::to_string(++motor_index));
    motor.field=item.value("rpm",item.value("field",std::string{}));
    motor.control=item.value("control",std::string("auto"));
    motor.max_rpm=item.value("max_rpm",10000.);
    motor.direction=item.value("direction",motor_index%2?1.:-1.);
    motor.input_min=item.value("input_min",1000.);
    motor.input_max=item.value("input_max",2000.);
    require(motor.max_rpm>0,"Motor max_rpm must be positive");
    require(motor.input_max>motor.input_min,"Motor input_max must exceed input_min");
    motor.values=readMotion(read,motor.field,item.value("scale",1.),result,motor.id);
    if(!motor.field.empty() && motor.values.empty())
      result.warnings.push_back(motor.id+" has no usable RPM/output samples");
    rig.motors.push_back(std::move(motor));
    ++motor_index;
  }
  for(const auto& item:actuators.value("surfaces",Json::array())) {
    SurfaceSpec surface;
    surface.id=item.value("id",std::string("surface"));
    surface.role=item.value("role",surface.id);
    surface.limit_deg=item.value("limit_deg",30.);
    surface.scale=item.value("scale",1.);
    surface.input_center=item.value("input_center",0.);
    surface.command=readSurfaceBinding(item,"command","command",read,result);
    surface.feedback=readSurfaceBinding(item,"feedback","feedback",read,result);
    surface.pwm_output=readSurfaceBinding(item,"pwm_output","pwm_output",read,result);
    for(const auto& raw:item.value("bindings",Json::array())) {
      require(raw.is_object(),"surface binding must be an object");
      const auto role=raw.value("role",std::string{});
      Json wrapper={{role,raw}};
      auto parsed=readSurfaceBinding(wrapper,role,role,read,result);
      if(role=="command") surface.command=std::move(parsed);
      else if(role=="feedback") surface.feedback=std::move(parsed);
      else if(role=="pwm_output") surface.pwm_output=std::move(parsed);
    }
    for(auto* binding:surface.bindings()) {
      const auto& kind=binding->value_kind;
      require(kind=="measured" || kind=="command" || kind=="estimated" ||
              kind=="rc_input" || kind=="pwm_output" || kind=="missing" ||
              kind=="unverified","Unknown binding value_kind: "+kind);
      if(binding->role=="feedback" && kind!="measured")
        result.warnings.push_back(surface.id+" feedback is not measured ("+kind+
                                  ") and will be shown as missing");
      if(binding->role=="command" && kind=="measured")
        result.warnings.push_back(surface.id+" command is marked measured; use a feedback binding");
    }
    rig.surfaces.push_back(std::move(surface));
  }
  if(actuators.contains("tilt")) {
    const auto& item=actuators.at("tilt");require(item.is_object(),"actuators.tilt must be an object");
    TiltSpec tilt;
    tilt.field=item.value("field",std::string{});
    tilt.scale=item.value("scale",1.);
    tilt.input_center=item.value("input_center",0.);
    tilt.max_angle_deg=item.value("max_angle_deg",90.);
    tilt.values=readMotion(read,tilt.field,1.,result,"VTOL tilt");
    rig.tilt=std::move(tilt);
  }

  // Legacy profiles only describe metric labels. Reuse those bindings as a
  // safe actuator fallback, while explicit actuators always take precedence.
  if(rig.motors.empty()) {
    for(const auto& part:parts)for(const auto& metric:part.metrics)if(metric.id=="rpm") {
      rig.motors.push_back({"motor_1",metric.field,"auto",10000.,1.,0.,1.,metric.values,0.});
      break;
    }
  }
  if(rig.surfaces.empty()) {
    SurfaceSpec elevator;elevator.id="elevator";elevator.role="elevator";
    for(const auto& part:parts)for(const auto& metric:part.metrics) {
      if(metric.id=="command") {
        elevator.command.field=metric.field;elevator.command.unit=metric.unit;
        elevator.command.value_kind=metric.value_kind;elevator.command.source=metric.source;
        elevator.command.raw_field=metric.raw_field;elevator.command.values=metric.values;
      }
      if(metric.id=="feedback") {
        elevator.feedback.field=metric.field;elevator.feedback.unit=metric.unit;
        elevator.feedback.value_kind=metric.value_kind;elevator.feedback.source=metric.source;
        elevator.feedback.raw_field=metric.raw_field;elevator.feedback.values=metric.values;
      }
    }
    if(!elevator.command.field.empty() || !elevator.feedback.field.empty())rig.surfaces.push_back(std::move(elevator));
  }

  if(requested=="fixed_wing")rig.kind=AircraftKind::fixed_wing;
  else if(requested=="multirotor")rig.kind=AircraftKind::multirotor;
  else if(requested=="vtol")rig.kind=AircraftKind::vtol;
  else if(rig.tilt)rig.kind=AircraftKind::vtol;
  else if(rig.motors.size()>=4) {
    const bool multi_output=std::any_of(rig.motors.begin(),rig.motors.end(),[](const auto& motor) {
      return motor.field.find("actuator_outputs/")!=std::string::npos ||
             motor.field.find("RCOU/")!=std::string::npos;
    });
    rig.kind=multi_output?AircraftKind::multirotor:AircraftKind::fixed_wing;
  }
  return rig;
}

Vec addVec(Vec a,Vec b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
Vec crossVec(Vec a,Vec b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
double dotVec(Vec a,Vec b){return a.x*b.x+a.y*b.y+a.z*b.z;}
Vec scaleVec(Vec v,double s){return {v.x*s,v.y*s,v.z*s};}
Pose localPose(Pose parent,Vec position,Quat rotation) {
  const auto offset=rotate(parent.orientation,position);
  return {{parent.position.x+offset.x,parent.position.y+offset.y,parent.position.z+offset.z},
          multiply(parent.orientation,rotation)};
}
Quat fromZTo(Vec direction) {
  const double n=std::hypot(direction.x,std::hypot(direction.y,direction.z));
  if(n<1e-9)return {0,0,0,1};
  direction=scaleVec(direction,1./n);
  const double d=std::clamp(direction.z,-1.,1.);
  if(d>.999999)return {0,0,0,1};
  if(d<-.999999)return axisAngle({1,0,0},std::numbers::pi);
  return axisAngle(crossVec({0,0,1},direction),std::acos(d));
}
void addCube(SceneEntity& e,Pose body,Vec position,Vec size,ColorRGBA color,Quat rotation={0,0,0,1},double scale=1.) {
  CubePrimitive cube;cube.pose=localPose(body,scaleVec(position,scale),rotation);
  cube.size=scaleVec(size,scale);cube.color=color;e.cubes.push_back(std::move(cube));
}
void addCylinder(SceneEntity& e,Pose body,Vec position,Vec size,ColorRGBA color,
                 Quat rotation={0,0,0,1},double scale=1.) {
  CylinderPrimitive cylinder;cylinder.pose=localPose(body,scaleVec(position,scale),rotation);
  cylinder.size=scaleVec(size,scale);cylinder.color=color;e.cylinders.push_back(std::move(cylinder));
}

std::optional<double> surfaceAngle(const AircraftRig& rig,const BuildOptions& options,Time t,
                                   std::initializer_list<std::string_view> roles) {
  const bool feedback_mode=options.surface_source=="feedback";
  for(const auto& surface:rig.surfaces) {
    if(std::find(roles.begin(),roles.end(),std::string_view(surface.role))==roles.end())continue;
    const auto* binding=&surface.feedback;
    if(!feedback_mode) {
      binding=&surface.command;
      if(!binding->usable(false)) binding=&surface.pwm_output;
    }
    if(!binding->usable(feedback_mode)) continue;
    auto reading=readingAt(binding->values,t,ticks(.35));
    if(reading)return std::clamp((reading->value-surface.input_center)*surface.scale,
                                 -surface.limit_deg,surface.limit_deg);
  }
  return {};
}

std::optional<double> tiltAngle(const AircraftRig& rig,Time t) {
  if(!rig.tilt)return {};
  auto reading=readingAt(rig.tilt->values,t,ticks(.5));
  if(!reading)return {};
  return std::clamp((reading->value-rig.tilt->input_center)*rig.tilt->scale,
                    -rig.tilt->max_angle_deg,rig.tilt->max_angle_deg);
}

double motorFraction(const MotorSpec& motor,Time t) {
  auto reading=readingAt(motor.values,t,ticks(.4));
  if(!reading || !std::isfinite(reading->value))return 0.;
  const double value=reading->value;
  if(motor.control=="normalized")return std::clamp(value,0.,1.);
  if(motor.control=="pwm")
    return std::clamp((value-motor.input_min)/(motor.input_max-motor.input_min),0.,1.);
  if(motor.control=="rpm")return std::clamp(std::abs(value)/motor.max_rpm,0.,1.);
  if(std::abs(value)<=1.5)return std::clamp(value,0.,1.);
  if(std::abs(value)<=2500.)
    return std::clamp((value-motor.input_min)/(motor.input_max-motor.input_min),0.,1.);
  return std::clamp(std::abs(value)/motor.max_rpm,0.,1.);
}

    //add muliti rotor blades
     struct ArticulatedMesh {
  std::string url, kind, actuator;
  Vec pivot_m, axis;
};

std::vector<ArticulatedMesh> loadArticulatedMeshes(const Json& cfg) {
  const auto items = cfg.value("fixed_wing_mesh_parts", Json::array());
  require(items.is_array(), "fixed_wing_mesh_parts must be an array");
  std::vector<ArticulatedMesh> parts;

  for (const auto& item : items) {
    ArticulatedMesh part{
      item.at("url").get<std::string>(),
      item.at("kind").get<std::string>(),
      item.at("actuator").get<std::string>(),
      point3(item.at("pivot_m"), "pivot_m"),
      point3(item.at("axis"), "axis")
    };
    require(!part.url.empty() && !part.actuator.empty(),
            "Mesh URL and actuator are required");
    require(part.kind == "surface" || part.kind == "motor",
            "Unknown mesh part kind");
    require(std::isfinite(part.pivot_m.x) && std::isfinite(part.pivot_m.y) &&
            std::isfinite(part.pivot_m.z), "Invalid joint pivot");
    (void)axisAngle(part.axis, 0.0);
    parts.push_back(std::move(part));
  }
  return parts;
}

void addArticulatedMesh(SceneEntity& e, Pose body, const ArticulatedMesh& part,
                        double angle_rad, double mesh_scale, double model_scale) {
  const auto rotation = axisAngle(part.axis, angle_rad);
  const auto pivot = scaleVec(part.pivot_m, model_scale);
  const auto offset = addVec(pivot, scaleVec(rotate(rotation, pivot), -1.0));

  ModelPrimitive mesh;
  mesh.pose = localPose(body, offset, rotation);
  mesh.url = part.url;
  mesh.media_type = "model/stl";
  mesh.scale = {mesh_scale, mesh_scale, mesh_scale};
  mesh.override_color = true;
  mesh.color = {170, 198, 214, 255};
  e.models.push_back(std::move(mesh));
}

void addRotor(SceneEntity& e,Pose body,Vec position,Quat tilt,double spin,double span,bool powered) {
  const Quat rotor_orientation=multiply(body.orientation,multiply(tilt,axisAngle({0,0,1},spin)));
  const Vec offset=rotate(body.orientation,rotate(tilt,position));
  const Vec center{body.position.x+offset.x,body.position.y+offset.y,body.position.z+offset.z};
  CylinderPrimitive hub;hub.pose={center,rotor_orientation};hub.size={.09*span,.09*span,.045*span};
  hub.color=powered?violet:unknown;e.cylinders.push_back(std::move(hub));
  CubePrimitive blade;blade.pose={center,rotor_orientation};blade.size={.58*span,.055*span,.012*span};
  blade.color=powered?amber:unknown;e.cubes.push_back(blade);
  blade.pose.orientation=multiply(rotor_orientation,axisAngle({1,0,0},std::numbers::pi*.5));
  blade.size={.055*span,.58*span,.012*span};e.cubes.push_back(std::move(blade));
}

void addFixedWing(SceneEntity& e,Pose body,double span,const AircraftRig& rig,
                  const BuildOptions& options,Time t,bool nose_prop) {
  const ColorRGBA shell{225,232,238,255},wing{45,132,190,255},tail{55,96,145,255};
  addCube(e,body,{0,0,0},{1.42,0.16,0.18},shell,{0,0,0,1},span);
  addCube(e,body,{0.05,0,0.055},{1.22,1.0,0.035},wing,{0,0,0,1},span);
  addCube(e,body,{-0.48,0,0.02},{0.30,0.48,0.03},tail,{0,0,0,1},span);
  addCube(e,body,{-0.48,0,0.13},{0.30,0.035,0.24},tail,{0,0,0,1},span);
  addCube(e,body,{0.26,0,-0.105},{0.38,0.20,0.09},amber,{0,0,0,1},span);
  SpherePrimitive canopy;canopy.pose=localPose(body,scaleVec({0.22,0,0.14},span),{0,0,0,1});
  canopy.size=scaleVec({0.34,0.17,0.15},span);canopy.color={54,151,207,255};e.spheres.push_back(canopy);

  const double elevator=surfaceAngle(rig,options,t,{"elevator"}).value_or(0.);
  const double aileron_left=surfaceAngle(rig,options,t,{"aileron_left","aileron"}).value_or(0.);
  const double aileron_right=surfaceAngle(rig,options,t,{"aileron_right","aileron"}).value_or(0.);
  const double rudder=surfaceAngle(rig,options,t,{"rudder"}).value_or(0.);
  constexpr double deg=std::numbers::pi/180.;
  addCube(e,body,{-0.60,0.18,0.02},{0.09,0.22,0.025},violet,
          axisAngle({0,1,0},elevator*deg),span);
  addCube(e,body, {-0.60,-0.18,0.02},{0.09,0.22,0.025},violet,
          axisAngle({0,1,0},elevator*deg),span);
  addCube(e,body,{-0.07,0.29,0.055},{0.12,0.26,0.025},violet,
          axisAngle({0,1,0},aileron_left*deg),span);
  addCube(e,body,{-0.07,-0.29,0.055},{0.12,0.26,0.025},violet,
          axisAngle({0,1,0},-aileron_right*deg),span);
  addCube(e,body,{-0.63,0,0.13},{0.08,0.035,0.19},violet,
          axisAngle({0,0,1},rudder*deg),span);

  if(nose_prop) {
    const double fraction=rig.motors.empty()?0.:motorFraction(rig.motors.front(),t);
    const double spin=rig.motors.empty()?0.:rig.motors.front().angle;
    addCylinder(e,body,{0.74,0,0},{0.13,0.13,0.22},unknown,
                axisAngle({0,1,0},std::numbers::pi*.5),span);
    CubePrimitive blade;blade.pose=localPose(body,scaleVec({0.82,0,0},span),
      multiply(axisAngle({1,0,0},spin),{0,0,0,1}));
    blade.size=scaleVec({.035,.72,.018},span);blade.color=fraction>.02?amber:unknown;e.cubes.push_back(blade);
  }
}

void addMultirotor(SceneEntity& e,Pose body,double span,const AircraftRig& rig,
                   const BuildOptions& options,Time t) {
  (void)options;
  const ColorRGBA shell{58,67,78,255},arm{42,49,58,255};
  addCube(e,body,{0,0,0},{0.48,0.38,0.12},shell,{0,0,0,1},span);
  addCube(e,body,{0,0,-0.055},{0.30,0.22,0.09},amber,{0,0,0,1},span);
  const std::array<Vec,4> motors={{{.34,.34,.06},{.34,-.34,.06},{-.34,.34,.06},{-.34,-.34,.06}}};
  for(size_t i=0;i<motors.size();++i) {
    const auto& p=motors[i];
    const double length=std::hypot(p.x,p.y);
    addCylinder(e,body,scaleVec(p,.5),{0.055,0.055,length},arm,fromZTo(p),span);
    addCylinder(e,body,p,{0.16,0.16,0.13},shell,{0,0,0,1},span);
    const double spin=rig.motors.empty()?0.:rig.motors[std::min(i,rig.motors.size()-1)].angle;
    const bool powered=!rig.motors.empty() && motorFraction(rig.motors[std::min(i,rig.motors.size()-1)],t)>.02;
    addRotor(e,body,p,{0,0,0,1},spin,span*.7,powered);
    addCube(e,body,{p.x*.62,p.y*.62,.105},{.12,.12,.025},
            i==0?blue:(i==1?violet:(i==2?green:amber)),{0,0,0,1},span);
  }
}

void addVtol(SceneEntity& e,Pose body,double span,const AircraftRig& rig,
             const BuildOptions& options,Time t) {
  addFixedWing(e,body,span,rig,options,t,false);
  const double tilt_deg=tiltAngle(rig,t).value_or(0.);
  const Quat tilt=axisAngle({0,1,0},tilt_deg*std::numbers::pi/180.);
  const std::array<Vec,4> rotors={{{.06,.33,.10},{.06,-.33,.10},{-.18,.33,.10},{-0.18,-.33,.10}}};
  for(size_t i=0;i<rotors.size();++i) {
    const auto& p=rotors[i];
    addCube(e,body,{p.x,p.y,.07},{.24,.13,.12},{62,76,88,255},{0,0,0,1},span);
    addCylinder(e,body,{p.x,p.y,.07},{.12,.12,.20},{38,44,52,255},tilt,span);
    const double spin=rig.motors.empty()?0.:rig.motors[std::min(i,rig.motors.size()-1)].angle;
    const bool powered=!rig.motors.empty() && motorFraction(rig.motors[std::min(i,rig.motors.size()-1)],t)>.02;
    addRotor(e,body,p,tilt,spin,span*.66,powered);
  }
}

void drawAircraft(SceneEntity& e,Pose body,double span,const AircraftRig& rig,
                  const BuildOptions& options,Time t) {
  if(rig.kind==AircraftKind::fixed_wing)addFixedWing(e,body,span,rig,options,t,true);
  else if(rig.kind==AircraftKind::multirotor)addMultirotor(e,body,span,rig,options,t);
  else addVtol(e,body,span,rig,options,t);
}

std::vector<Part> loadParts(const Json& cfg,const BuildOptions& options,const Reader& read,Build& result) {
  if(!cfg.contains("parts"))return {};
  const auto& mapping=cfg.at("parts");
  require(mapping.is_object(),"parts must be an object");
  require(mapping.value("model",std::string{})=="embedded_aircraft_parts","Unsupported embedded parts model");
  auto assets=Json::parse(kAircraftPartsJson);
  require(assets.at("frame")==world,"Aircraft parts must use flight_enu");
  auto prefix=mapping.value("field_prefix",std::string{});
  const auto overrides=mapping.value("source_fields",Json::object());
  require(overrides.is_object(),"parts.source_fields must be an object");
  const auto scales=mapping.value("source_scales",Json::object());
  require(scales.is_object(),"parts.source_scales must be an object");
  const auto labels=mapping.value("source_labels",Json::object());
  require(labels.is_object(),"parts.source_labels must be an object");
  std::vector<Part> parts;
  for(const auto& p:assets.at("parts")) {
    Part part;
    part.id=p.at("part_id");part.name=p.at("name");part.color=point3(p.at("color"),"Part color");
    auto installed=mesh(part.id);part.mesh=installed.first;part.mesh_size=installed.second;
    if(part.id=="motor_1")part.install={.585,0,0};
    else if(part.id=="battery_1")part.install={.06,0,-.088};
    else if(part.id=="elevator"){part.install={-.482,0,.032};part.hinge=true;}
    for(const auto& a:p.value("metrics",Json::array())) {
      Metric m;
      m.id=a.at("id");m.name=a.at("name");m.short_name=a.value("short",m.name);m.unit=a.value("unit",std::string{});m.anchor=point3(a.at("anchor_m"),"Metric anchor");
      m.age=ticks(a.value("max_age_s",.25));
      if(labels.contains(m.id)) {
        const auto& label=labels.at(m.id);
        require(label.is_object(),"parts.source_labels."+m.id+" must be an object");
        m.name=label.value("name",m.name);m.short_name=label.value("short",m.short_name);
        m.unit=label.value("unit",m.unit);
      }
      m.source=a.value("source",std::string{});
      m.role=a.value("role",std::string("feedback"));
      m.value_kind=m.role=="command"?"command":"measured";
      m.field=prefix+a.value("source",std::string{});
      if(overrides.contains(m.id)) {
        const auto& source_mapping=overrides.at(m.id);
        if(source_mapping.is_string()) {
          m.field=source_mapping.get<std::string>();
          m.value_kind="unverified";
        } else if(source_mapping.is_object()) {
          m.field=source_mapping.value("field",std::string{});
          m.source=source_mapping.value("source",m.source);
          m.unit=source_mapping.value("unit",m.unit);
          m.instance=source_mapping.value("instance",1);
          m.value_kind=source_mapping.value("value_kind","unverified");
          m.raw_field=source_mapping.value("raw_field",std::string{});
          if(source_mapping.contains("estimated_from") && source_mapping["estimated_from"].is_string())
            m.estimated_from=source_mapping["estimated_from"].get<std::string>();
        } else {
          require(false,"parts.source_fields."+m.id+" must be a string or object");
        }
      }
      if(m.field.empty()) m.value_kind="missing";
      if(!m.field.empty()) {
        try {
          m.values=sorted(read(m.field),m.field);
          if(scales.contains(m.id)) {
            double scale=scales.at(m.id).get<double>();
            require(std::isfinite(scale) && scale!=0,"Invalid scale for metric "+m.id);
            for(auto& sample:m.values) sample.value*=scale;
          }
          if(overrides.contains(m.id) && overrides.at(m.id).is_object())
            applyValidityFields(m.values,overrides.at(m.id),read,m.name,result);
        }catch(const std::exception& e) {
          result.warnings.push_back(m.name+" ("+m.field+"): "+e.what());
        }
      }
      part.metrics.push_back(std::move(m));
    }
    parts.push_back(std::move(part));
  }
  return parts;
}

Build attitudeStand(const Json& cfg,const Reader& read) {
  require(cfg.value("mode",std::string{})=="attitude_only","Map position fields or explicitly set mode=attitude_only");
  for(const auto* key:{"target","mission","terrain","map","position","state"})
    require(!cfg.contains(key),"Attitude stand accepts only attitude data; remove "+std::string(key));
  auto raw=attitudes(cfg.at("attitude"),read);
  double hz=cfg.value("display_hz",10.),span=cfg.value("wingspan_m",2.);
  require(hz>=1 && hz<=100 && span>0 && span<=200,"Check display rate or model size");
  Time gap=ticks(cfg.value("max_gap_s",1.)),step=ticks(1./hz);
  std::optional<Time> last,drawn;
  Layer model{"aircraft","kSceneEntities",{}},labels{"labels","kSceneEntities",{}},
    state{"status","kSceneEntities",{}};
  Build out;
  auto clear=[&](Time when){model.entries.push_back(clearAt(when));
    labels.entries.push_back(clearAt(when));state.entries.push_back(clearAt(when));
    last.reset();drawn.reset();};
  for(size_t i=0;i<raw.size();++i) {
    const auto& r=raw[i];
    if(last && elapsed(*last,r.t)>gap) clear(*last+gap);
    if(!r.valid) {if(last)clear(r.t);continue;}
    last=r.t;
    bool final=i+1==raw.size() || !raw[i+1].valid || elapsed(r.t,raw[i+1].t)>gap;
    if(drawn && !final && elapsed(*drawn,r.t)<step)continue;
    require(model.entries.size()<150000,"Attitude replay exceeds 150000 frames");
    drawn=r.t;auto e=entity("attitude-stand",r.t);e.lifetime_ns=std::max(gap,step);
    e.triangles.push_back(aircraft({{0,0,0},asQuat(r)},span));
    e.lines.push_back(label({0,0,span},"Attitude only",blue));
    model.entries.push_back(pack(r.t,std::move(e)));++out.attitudes;
    labels.entries.push_back(pack(r.t,entity("metric-labels",r.t)));
    state.entries.push_back(pack(r.t,entity("flight-status",r.t)));
  }
  require(out.attitudes>0,"No valid attitude samples");
  out.layers.push_back(std::move(model));
  out.layers.push_back(std::move(labels));
  out.layers.push_back(std::move(state));
  return out;
}

}
Build prepare(const Json& input,const std::filesystem::path& base,const Reader& read,const BuildOptions& options) {
  Json cfg=input;
  if(!cfg.contains("position") || cfg.value("mode",std::string{})=="attitude_only") return attitudeStand(cfg,read);
  Build result;
  const auto position_frame=cfg.at("position").value("frame",std::string{});
  const bool origin_ready=resolveOrigin(cfg,read,result);
  const bool geographic_position=position_frame=="geo_msl" || position_frame=="geo_ellipsoid";
  if(geographic_position && !origin_ready)
    require(false,"Geographic position requires a verified same-flight numeric origin or synchronized reference fields");
  const auto pos=positions(cfg.at("position"),cfg,read);
  auto first=std::find_if(pos.begin(),pos.end(),[](const Row& r){return r.valid;});
  require(first!=pos.end(),"No valid synchronized position samples");
  const Time start=first->t,gap=ticks(cfg.value("max_gap_s",1.));
  const double hz=cfg.value("display_hz",10.),span=cfg.value("wingspan_m",2.);
  require(hz>=1 && hz<=100 && span>0 && span<=200,"Check display_hz (1..100) and wingspan_m");
  require(std::isfinite(options.model_scale) && options.model_scale>=.1 && options.model_scale<=20.,
          "Model scale must be between 0.1 and 20");
  require(options.status_plane=="camera" || options.status_plane=="ground" || options.status_plane=="both",
          "Status plane must be camera, ground or both");
  auto step=ticks(1./hz);
  Rows att,target;
  if(cfg.contains("attitude")) att=attitudes(cfg.at("attitude"),read);
  bool mission_ready=true,map_ready=true,terrain_ready=true;
  const auto needs_origin=[&](const Json& group) {
    const auto frame=group.value("frame",std::string{});
    return frame=="geo_msl" || frame=="geo_ellipsoid";
  };
  if(cfg.contains("target")) {
    if(needs_origin(cfg.at("target")) && !origin_ready) {
      result.warnings.push_back("current target omitted: geographic target and local track have no verified common origin");
    } else {
      try {
        target=positions(cfg.at("target"),cfg,read);
      } catch(const std::exception& e) {
        result.warnings.push_back("current target omitted: "+std::string(e.what()));
      }
    }
  }
  if(cfg.contains("mission")) {
    mission_ready=!needs_origin(cfg.at("mission")) || origin_ready;
    if(!mission_ready)
      result.warnings.push_back("mission plan omitted: its geographic coordinates have no verified common origin");
  }
  if(cfg.contains("map")) {
    map_ready=!needs_origin(cfg.at("map")) || origin_ready;
    if(!map_ready)
      result.warnings.push_back("local map omitted: its geographic coordinates have no verified common origin");
  }
  if(cfg.contains("terrain")) {
    terrain_ready=origin_ready;
    if(!terrain_ready)
      result.warnings.push_back("terrain omitted: the grid cannot be registered without a verified same-flight origin");
  }
  auto parts=loadParts(cfg,options,read,result);
  auto rig=loadRig(cfg,parts,read,options,result);
  const auto fixed_wing_mesh_url =
    cfg.value("fixed_wing_mesh_url", std::string{});
  const auto external_model_url =
    cfg.value("external_model_url", std::string{});
  const double external_model_scale =
    cfg.value("external_model_scale", 1.0);

  const bool use_fixed_wing_mesh =
      rig.kind == AircraftKind::fixed_wing && !fixed_wing_mesh_url.empty();
  const bool use_external_model = !external_model_url.empty();

  // Without a profile mesh the fixed wing is drawn by the packaged URDF the
  // plugin hands to the host. Drawing the procedural body here as well would
  // put two aircraft on top of each other whenever parts are visible.
  const bool use_packaged_urdf =
      rig.kind == AircraftKind::fixed_wing && !use_fixed_wing_mesh && !use_external_model;
  const double data_scale = (use_packaged_urdf || use_external_model) ? 1.0 : options.model_scale;

  const double mesh_scale =
      cfg.value("fixed_wing_mesh_scale", 1.0) * data_scale;

  if (use_fixed_wing_mesh) {
    require(std::isfinite(mesh_scale) && mesh_scale > 0.0,
            "Invalid fixed-wing mesh scale");
  }

  result.aircraft_kind=rig.kind==AircraftKind::fixed_wing?"fixed_wing":
    rig.kind==AircraftKind::multirotor?"multirotor":"vtol";
  std::vector<State> states;
  Time end=pos.back().t;
  if(!att.empty()) end=std::max(end,att.back().t);
  if(!target.empty()) end=std::max(end,target.back().t);
  for(const auto& s:cfg.value("state",Json::array())) {
    std::string name=s.at("field");auto col=sorted(read(name),name);
    if(!col.empty())end=std::max(end,col.back().t);
    states.push_back({s.at("label"),s.value("unit",std::string{}),name,
                      ticks(s.value("max_age_s",1.)),std::move(col)});
  }
  for(const auto& part:parts)
    for(const auto& metric:part.metrics)
      if(!metric.values.empty()) end=std::max(end,metric.values.back().t);
  for(const auto& motor:rig.motors)if(!motor.values.empty())end=std::max(end,motor.values.back().t);
  for(const auto& surface:rig.surfaces) {
    for(const auto* binding:surface.bindings())
      if(!binding->values.empty()) end=std::max(end,binding->values.back().t);
  }
  if(rig.tilt && !rig.tilt->values.empty())end=std::max(end,rig.tilt->values.back().t);
  appendMappingDetails(result,cfg,pos,att,target,states,parts,rig);
  Layer model{"aircraft","kSceneEntities",{}},labels{"labels","kSceneEntities",{}},
    state{"status","kSceneEntities",{}},pose{"poses","kPosesInFrame",{}},frames{"frames","kFrameTransforms",{}};
  auto track=entity("actual-full",start);auto trail=line(blue);
  std::optional<Time> previous,displayed;
  auto clear=[&](Time t) {
    model.entries.push_back(clearAt(t));labels.entries.push_back(clearAt(t));state.entries.push_back(clearAt(t));
    pose.entries.push_back({t,PJ::serializePosesInFrame({t,world,{}})});
    frames.entries.push_back({t,PJ::serializeFrameTransforms({})});
    endLine(track,trail,blue);previous.reset();displayed.reset();
  };
  for(size_t i=0;i<pos.size();++i) {
    auto& r=pos[i];
    if(previous && elapsed(*previous,r.t)>gap) clear(*previous+gap);
    if(!r.valid){if(previous)clear(r.t);continue;}
    previous=r.t;
    bool last=i+1==pos.size() || !pos[i+1].valid || elapsed(r.t,pos[i+1].t)>gap;
    if(displayed && !last && elapsed(*displayed,r.t)<step) continue;
    require(model.entries.size()<150000,"Replay exceeds 150000 frames; lower display_hz or select a shorter acquisition");
    const Time dt=displayed?r.t-*displayed:0;
    displayed=r.t;++result.positions;
    auto v=xyz(r);auto q=at(att,r.t,gap);
    auto e=entity("aircraft",r.t);e.lifetime_ns=std::max(gap,step);
    auto info=entity("metric-labels",r.t);info.lifetime_ns=std::max(gap,step);
    auto status=entity("flight-status",r.t);status.lifetime_ns=std::max(gap,step);
    std::string semantic_text;
    PosesInFrame pf{r.t,world,{}};
    Pose body{v,q.value_or(Quat{0,0,0,1})};
    if(q) {pf.poses.push_back(body);++result.attitudes;}
    for(auto& motor:rig.motors)
      motor.angle=std::fmod(motor.angle+motor.direction*motorFraction(motor,r.t)*motor.max_rpm*
        (2.*std::numbers::pi/60.)*(double(dt)*1e-9),2.*std::numbers::pi);
    const double model_span=span*data_scale;
    //if(options.show_parts)drawAircraft(e,body,model_span,rig,options,r.t);
    if (options.show_parts && !use_packaged_urdf) {
      if (use_external_model && q) {
        PJ::sdk::ModelPrimitive mesh;
        mesh.pose = body;
        mesh.url = external_model_url;
        mesh.media_type = "model/gltf-binary";
        mesh.scale = {external_model_scale, external_model_scale, external_model_scale};
        e.models.push_back(std::move(mesh));
      } else if (!use_fixed_wing_mesh) {
        drawAircraft(e, body, model_span, rig, options, r.t);
      } else if (q && use_fixed_wing_mesh) {
        PJ::sdk::ModelPrimitive mesh;
        mesh.pose = body;
        mesh.url = fixed_wing_mesh_url;
        mesh.media_type = "model/stl";
        mesh.scale = {mesh_scale, mesh_scale, mesh_scale};
        mesh.override_color = true;
        mesh.color = {190, 210, 225, 255};
        e.models.push_back(std::move(mesh));
      }
    }
    if(!q && options.show_parts)e.spheres.push_back(marker(v,model_span*.35,blue));
    if(!q) {
      const Vec anchor=options.status_plane=="ground"
        ? Vec{v.x,v.y,v.z+model_span*.55}
        : screenOffset(v,-.42*model_span,.70*model_span);
      info.lines.push_back(label(anchor,"ATTITUDE UNKNOWN",amber,.075,
        options.status_plane=="ground"?LabelPlane::ground:LabelPlane::camera));
      semantic_text="ATTITUDE UNKNOWN";
    }
    for(const auto& part:parts) {
      std::optional<Vec> callout_anchor;
      std::vector<std::string> callout_lines;
      for(const auto& metric:part.metrics) {
        if(!shown(metric.id,options)) continue;
        const auto installed=rotate(body.orientation,scaleVec(part.install,data_scale));
        const auto anchor=rotate(body.orientation,scaleVec(metric.anchor,data_scale));
        const Vec world_anchor{body.position.x+installed.x+anchor.x,body.position.y+installed.y+anchor.y,
                               body.position.z+installed.z+anchor.z};
        if(!callout_anchor) callout_anchor=world_anchor;
        callout_lines.push_back(metricTextAscii(metric,readingAt(metric,r.t)));
      }
      if(callout_anchor) {
        const double dx=part.id=="elevator"?-.82:(part.id=="battery_1"?.62:.78);
        const double dy=part.id=="battery_1"?-.72:.68;
        std::string text;
        for(const auto& line:callout_lines) {
          if(!text.empty()) text.push_back(static_cast<char>(10));
          text+=line;
        }
        if(!semantic_text.empty()) semantic_text.push_back(static_cast<char>(10));
        semantic_text+=text;
        const Vec target=screenOffset(*callout_anchor,dx,dy);
        const double width=labelWidth(text,kLabelHeight)*.5;
        const Vec edge=screenOffset(target,dx>=0?-width:width,0);
        const auto color=partColor(part.color);
        info.lines.push_back(leader(*callout_anchor,edge,color));
        info.lines.push_back(label(target,std::move(text),color));
      }
    }
    if(!semantic_text.empty())
      info.metadata.push_back({"replay_text",std::move(semantic_text)});
    model.entries.push_back(pack(r.t,std::move(e)));
    labels.entries.push_back(pack(r.t,std::move(info)));
    if(q) {
      pose.entries.push_back({r.t,PJ::serializePosesInFrame(pf)});
      FrameTransforms transforms;
      transforms.transforms.push_back({r.t,world,"aircraft_body",body.position,body.orientation});
      transforms.transforms.push_back({r.t,"aircraft_body","base_link",{0,0,0},{0,0,0,1}});
      const auto elevator_angle=surfaceAngle(rig,options,r.t,{"elevator"});
      if(elevator_angle)
        transforms.transforms.push_back({r.t,"base_link","elevator",{-.482,0,.032},
          axisAngle({0,1,0},*elevator_angle*std::numbers::pi/180.)});
      frames.entries.push_back({r.t,PJ::serializeFrameTransforms(transforms)});
    }
    addPoint(trail,v);
    if(options.show_state) {
      std::ostringstream text;text<<std::fixed<<std::setprecision(1)<<"U "<<v.z<<" m";
      if(!q) text.put(static_cast<char>(10)),text<<"ATTITUDE UNKNOWN";
      for(auto& s:states){
        auto b=std::upper_bound(s.values.begin(),s.values.end(),r.t,[](Time t,const Sample& x){return t<x.t;});
        if(b!=s.values.begin()){--b;if(std::isfinite(b->value) && elapsed(b->t,r.t)<=s.age) {
          text.put(static_cast<char>(10));text<<s.label<<" "<<b->value<<" "<<s.unit;
        }}
      }
      const auto add_status=[&](LabelPlane plane) {
        const Vec anchor=plane==LabelPlane::camera
          ? screenOffset(v,-.55*model_span,-.95*model_span)
          : Vec{v.x-.65*model_span,v.y-.95*model_span,v.z+.06*model_span};
        status.lines.push_back(label(anchor,text.str(),blue,.08,plane));
      };
      if(options.status_plane=="camera" || options.status_plane=="both")add_status(LabelPlane::camera);
      if(options.status_plane=="ground" || options.status_plane=="both")add_status(LabelPlane::ground);
      status.metadata.push_back({"replay_text",text.str()});
    }
    state.entries.push_back(pack(r.t,std::move(status)));
  }
  if(previous && elapsed(*previous,end)>=gap) clear(*previous+gap);else endLine(track,trail,blue);
  result.layers.push_back(std::move(model));
  result.layers.push_back(std::move(labels));
  result.layers.push_back(std::move(state));
  if(result.attitudes) result.layers.push_back(std::move(pose));
  if(!frames.entries.empty())result.layers.push_back(std::move(frames));
  result.layers.push_back({"actual_track","kSceneEntities",{pack(start,std::move(track))}});
  if(!target.empty()) {
    const auto& spec=cfg.at("target");Time age=ticks(spec.value("max_age_s",1.));
    std::string kind=spec.value("kind",std::string("active_waypoint"));
    require(kind=="active_waypoint"||kind=="trajectory","Unknown target kind");
    Layer points{"target","kSceneEntities",{}};auto expected=entity("expected-full",target.front().t);auto path=line(amber);
    std::optional<Time> last;
    auto stop=[&](Time t){points.entries.push_back(clearAt(t));endLine(expected,path,amber);last.reset();};
    for(auto& r:target) {
      if(last && elapsed(*last,r.t)>age) stop(*last+age);
      if(!r.valid){if(last)stop(r.t);continue;}
      require(points.entries.size()<250000,"Too many target changes/samples for the prototype");
      last=r.t;auto v=xyz(r);auto obj=entity("active-target",r.t);obj.lifetime_ns=age;
      obj.spheres.push_back(marker(v,span*.6,amber));points.entries.push_back(pack(r.t,std::move(obj)));
      if(kind=="trajectory") addPoint(path,v);
    }
    if(last && elapsed(*last,end)>=age) stop(*last+age);else endLine(expected,path,amber);
    if(!points.entries.empty()) result.layers.push_back(std::move(points));
    if(!expected.lines.empty()) result.layers.push_back({"target_track","kSceneEntities",{pack(target.front().t,std::move(expected))}});
  }
  if(mission_ready && cfg.contains("mission")){
    const auto& plan=cfg.at("mission");auto e=entity("mission-plan",start);auto path=line(violet);
    for(auto& wp:plan.at("points")){
      auto v=sitePoint(wp.at("xyz"),plan.at("frame"),cfg);addPoint(path,v);
      e.spheres.push_back(marker(v,span*.4,violet));e.lines.push_back(label({v.x,v.y,v.z+.5*span},wp.at("id"),violet));
    }
    endLine(e,path,violet);if(!e.spheres.empty()) result.layers.push_back({"mission","kSceneEntities",{pack(start,std::move(e))}});
  }
  if(map_ready && cfg.contains("map")){
    const auto& map=cfg.at("map");auto e=entity("site-vectors",start);
    for(auto& feature:map.at("lines")) {auto path=line(green);for(auto& p:feature.at("points")) addPoint(path,sitePoint(p,map.at("frame"),cfg));endLine(e,path,green);}
    if(!e.lines.empty()) result.layers.push_back({"local_map","kSceneEntities",{pack(start,std::move(e))}});
  }
  if(terrain_ready && cfg.contains("terrain")) result.layers.push_back(ground(cfg,base,start));
  return result;
}
} // namespace flight
