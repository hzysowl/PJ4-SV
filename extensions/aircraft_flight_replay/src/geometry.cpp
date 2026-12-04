#include "replay.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <numbers>
#include <stdexcept>

namespace flight {
void require(bool ok,const std::string& msg) { if(!ok) throw std::runtime_error(msg); }
Json loadJson(const std::filesystem::path& path) {
  std::ifstream file(path);
  require(file.good(),"Cannot open JSON file: "+path.filename().string());
  return Json::parse(file);
}
namespace {
constexpr double rad=std::numbers::pi/180.;
Quat unit(Quat q) {
  const double n=std::hypot(std::hypot(q.x,q.y),std::hypot(q.z,q.w));
  require(std::isfinite(n) && n>1e-9,"Invalid quaternion");
  return {q.x/n,q.y/n,q.z/n,q.w/n};
}
Quat mul(Quat a,Quat b) {
  return {a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y,a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x,
          a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w,a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z};
}
Vec ecef(double lat,double lon,double h) {
  constexpr double a=6378137.,f=1./298.257223563,e2=f*(2.-f);
  double s=std::sin(lat),c=std::cos(lat),n=a/std::sqrt(1.-e2*s*s);
  return {(n+h)*c*std::cos(lon),(n+h)*c*std::sin(lon),(n*(1-e2)+h)*s};
}
}
Quat multiply(Quat a,Quat b) { return mul(a,b); }
Vec coordinates(const std::string& f,const std::array<double,4>& v,const Json& cfg) {
  if(f=="enu") return {v[0],v[1],v[2]};
  if(f=="ned") return {v[1],v[0],-v[2]};
  require(f=="geo_msl" || f=="geo_ellipsoid","Unknown position frame: "+f);
  const auto& o=cfg.at("origin");
  const bool ell=f=="geo_ellipsoid";
  require(o.at("datum")==(ell?"ellipsoid":"msl"),"Position and reference height datums differ");
  double lat0=o.at("lat_deg"),lon0=o.at("lon_deg"),h0=o.at("height_m");
  require(std::abs(v[0])<=90 && std::abs(v[1])<=180 && std::abs(lat0)<=90 && std::abs(lon0)<=180,
          "Invalid latitude/longitude (expected decoded degrees)");
  double lat=lat0*rad,lon=lon0*rad;
  auto a=ecef(v[0]*rad,v[1]*rad,ell?v[2]:0), b=ecef(lat,lon,ell?h0:0);
  double x=a.x-b.x,y=a.y-b.y,z=a.z-b.z,h=std::cos(lon)*x+std::sin(lon)*y;
  return {-std::sin(lon)*x+std::cos(lon)*y,-std::sin(lat)*h+std::cos(lat)*z,
          ell?std::cos(lat)*h+std::sin(lat)*z:v[2]-h0};
}
Quat orientation(const std::string& f,const std::array<double,4>& v) {
  if(f=="flu_enu_xyzw") return unit({v[0],v[1],v[2],v[3]});
  Quat a;
  if(f=="frd_ned_wxyz") a={v[1],v[2],v[3],v[0]};
  else {
    require(f=="frd_ned_rpy_deg" || f=="frd_ned_rpy_rad","Unsupported attitude: "+f);
    double k=f=="frd_ned_rpy_deg"?rad*.5:.5;
    double r=v[0]*k,p=v[1]*k,y=v[2]*k;
    a=mul(mul({0,0,std::sin(y),std::cos(y)},{0,std::sin(p),0,std::cos(p)}),{std::sin(r),0,0,std::cos(r)});
  }
  constexpr double s=std::numbers::sqrt2/2;
  return unit(mul(mul({s,s,0,0},unit(a)),{1,0,0,0}));
}
Quat slerp(Quat a,Quat b,double u) {
  a=unit(a);b=unit(b);
  double d=a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w;
  if(d<0){d=-d;b={-b.x,-b.y,-b.z,-b.w};}
  double x=1.-u,y=u;
  if(d<.9995) {double angle=std::acos(std::clamp(d,-1.,1.));x=std::sin(x*angle)/std::sin(angle);y=std::sin(y*angle)/std::sin(angle);}
  return unit({x*a.x+y*b.x,x*a.y+y*b.y,x*a.z+y*b.z,x*a.w+y*b.w});
}
Vec rotate(Quat q,Vec v) {
  q=unit(q);auto a=mul(mul(q,{v.x,v.y,v.z,0}),{-q.x,-q.y,-q.z,q.w});return {a.x,a.y,a.z};
}
}
