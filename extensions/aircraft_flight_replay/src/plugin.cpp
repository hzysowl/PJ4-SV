#include "replay.hpp"
#include "replay_ui.hpp"
#include "replay_manifest.hpp"
#include <pj_base/sdk/toolbox_plugin_base.hpp>
#include <pj_plugins/sdk/dialog_plugin_typed.hpp>
#include <pj_plugins/sdk/widget_data.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>

namespace {
using flight::Json;
template<typename R> void check(const R& result){if(!result)throw std::runtime_error(std::string(result.error()));}
// The embedded URDF assets travel to the host as JSON, so binary meshes are base64.
std::string base64(const std::vector<std::uint8_t>& bytes) {
  static constexpr char kAlphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;out.reserve((bytes.size()+2)/3*4);
  for(size_t i=0;i<bytes.size();i+=3) {
    const std::uint32_t v=(std::uint32_t(bytes[i])<<16)|
      (i+1<bytes.size()?std::uint32_t(bytes[i+1])<<8:0)|(i+2<bytes.size()?std::uint32_t(bytes[i+2]):0);
    out.push_back(kAlphabet[(v>>18)&63]);out.push_back(kAlphabet[(v>>12)&63]);
    out.push_back(i+1<bytes.size()?kAlphabet[(v>>6)&63]:'=');
    out.push_back(i+2<bytes.size()?kAlphabet[v&63]:'=');
  }
  return out;
}

struct ModelAsset {
  std::string file;
  std::string revision;
  double scale = 1.0;
};

std::optional<ModelAsset> namedModelAsset(const std::string& file,double scale) {
  if(file.empty())return std::nullopt;
  const std::filesystem::path relative=std::filesystem::path("extensions")/"aircraft_flight_replay"/
    "resources"/"models"/"iris"/file;
  std::filesystem::path path=std::filesystem::absolute(relative);
  if(!std::filesystem::exists(path)) {
    path=std::filesystem::path("D:/ApplicationProject/SVehicleDataploter/plotjuggler_app/3dview/js/"
      "cesium/models/iris")/file;
  }
  flight::require(std::filesystem::exists(path),"Aircraft model file is missing: "+path.string());
  return ModelAsset{path.lexically_normal().generic_string(),
    file+":"+std::to_string(std::filesystem::file_size(path)),scale};
}

std::optional<ModelAsset> datasetModelAsset(const std::string& dataset_name) {
  std::string upper=dataset_name;
  std::transform(upper.begin(),upper.end(),upper.begin(),[](unsigned char c){
    return static_cast<char>(std::toupper(c));
  });
  std::string file;
  double scale=1.0;
  // GLB source geometry is authored in millimetres and its root node applies
  // 0.001 m. These factors normalize each production airframe to roughly 2 m
  // before the user-facing model-scale multiplier is applied.
  if(upper.find("DW05")!=std::string::npos){file="dw05.glb";scale=1.0;}
  else if(upper.find("HD05")!=std::string::npos){file="HD05.glb";scale=8.0;}
  else if(upper.find("HD14")!=std::string::npos){file="HD14.glb";scale=6.0;}
  else if(upper.find("MV1")!=std::string::npos){file="MV1.glb";scale=4.3;}
  return namedModelAsset(file,scale);
}

std::string fileUrl(const std::string& path) {
  if(path.rfind("file://",0)==0)return path;
  return "file:///"+path;
}

class Dialog : public PJ::DialogPluginTyped {
public:
  std::function<void()> refresh,list,generate;
  std::vector<std::pair<PJ::DatasetId,std::string>> datasets;
  std::string path,status,fields,mapping_details;
  flight::BuildOptions options;
  flight::Json last_profile=flight::Json::object();
  std::vector<std::string> preview_topics;
  std::string preview_dataset;
  int selected=-1;
  int recenter_token_=0;
  bool details=false;
  bool route_fit_pending_=false;
  std::size_t last_attitudes_=0;
  std::string last_model_kind="generic";
  std::string last_model_asset_url;
  std::string last_model_asset_revision;
  double last_model_asset_scale=1.0;
  void invoke(const std::function<void()>& fn) {try{if(fn)fn();}catch(const std::exception& e){status="处理失败 / "+std::string(e.what());}}
  std::string manifest() const override{return kReplayManifest;}
  std::string ui_content() const override{return kReplayUi;}
  std::string widget_data() override {
    std::vector<std::string> names;
    for(auto& [id,name]:datasets)names.push_back(name+" ["+std::to_string(id)+"]");
    PJ::WidgetData w;
    w.setItems("dataset",names).setCurrentIndex("dataset",selected).setText("profile",path)
      .setItems("aircraftType",{"自动识别","固定翼","多旋翼","垂起"})
      .setCurrentIndex("aircraftType",options.aircraft_type=="fixed_wing"?1:options.aircraft_type=="multirotor"?2:
        options.aircraft_type=="vtol"?3:0)
      .setItems("surfaceSource",{"反馈舵角","指令舵角"})
      .setCurrentIndex("surfaceSource",options.surface_source=="command"?1:0)
      .setItems("statusPlane",{"相机正投影","地面","两者"})
      .setCurrentIndex("statusPlane",options.status_plane=="ground"?1:options.status_plane=="both"?2:0)
      .setItems("cameraMode",{"全航线","跟随机体"})
      .setCurrentIndex("cameraMode",options.camera==flight::BuildOptions::CameraMode::route?0:1)
      .setValue("modelScale",options.model_scale)
      .setChecked("showParts",options.show_parts).setChecked("showRpm",options.show_rpm)
      .setChecked("showVoltage",options.show_voltage).setChecked("showTemperature",options.show_temperature)
      .setChecked("showCommand",options.show_command).setChecked("showFeedback",options.show_feedback)
      .setChecked("showState",options.show_state).setPlainText("fields",fields)
      .setPlainText("mappingDetails",mapping_details).setText("status",status)
      .setEnabled("generate",selected>=0)
      .setCurrentIndex("stageSelector",details?1:0)
      .setVisible("stageSelector",true)
      .setVisible("detailsPanel",details).setVisible("fitRoute",true)
      .setFilePicker("browse","选择配置","JSON (*.json)","选择字段和场地配置")
      .setSaveFilePicker("saveProfile","保存当前映射","JSON (*.json)","保存自动映射配置","json");
    Json view=Json::object();
    if(preview_topics.empty()) {
      w.clearSceneView("scenePreview");
    } else {
      std::vector<PJ::SceneTopic> topics;
      for(const auto& topic:preview_topics)topics.push_back({topic,preview_dataset});
      w.setSceneView("scenePreview",PJ::SceneView{"3d",std::move(topics)});
      // Keep the persistent scene frame dirty when display-only settings
      // change, so its view state is re-applied without touching replay data.
      w.setFieldValid("scenePreview",true,
        "Aircraft model scale "+std::to_string(options.model_scale));
      view["visibility"]=Json::object();
      view["visibility"]["parts"]=options.show_parts;
      view["visibility"]["labels"]=options.show_rpm||options.show_voltage||options.show_temperature||
        options.show_command||options.show_feedback;
      view["visibility"]["status"]=options.show_state;
      view["model_scale"]=options.model_scale;
      double model_span=last_profile.value("wingspan_m",2.0);
      model_span*=last_profile.value("fixed_wing_mesh_scale",1.0);
      view["model_span"]=model_span*options.model_scale;
      view["camera"]=options.camera==flight::BuildOptions::CameraMode::route?"route":"follow";
      view["recenter_token"]=recenter_token_;
      view["model_kind"]=last_model_kind;
      view["has_attitude"]=last_attitudes_>0;
      view["aircraft_replay"]=true;
      view["fit_route_token"]=route_fit_pending_?++recenter_token_:0;
      route_fit_pending_=false;
      // A fixed-wing replay shows the packaged URDF: the host rebuilds the robot
      // layer from these bytes, scaled by the model scale. A profile that names
      // its own mesh already draws that mesh through the
      // replay layer; shipping the packaged URDF as well would overlap two
      // aircraft bodies, so the profile wins.
      const bool profile_mesh=last_profile.contains("fixed_wing_mesh_url") &&
        last_profile["fixed_wing_mesh_url"].is_string() &&
        !last_profile["fixed_wing_mesh_url"].get<std::string>().empty();
      if(last_model_asset_url.empty() && last_model_kind=="fixed_wing" && !profile_mesh && last_attitudes_>0) {
        Json meshes=Json::object();
        for(const auto& asset:flight::nativeAssets()) {
          if(asset.name=="aircraft.urdf")
            view["urdf"]=std::string(asset.bytes.begin(),asset.bytes.end());
          else
            meshes[asset.name]=base64(asset.bytes);
        }
        view["meshes"]=std::move(meshes);
        view["asset_revision"]="native-1";
      }
      else if(last_model_asset_url.empty() && last_model_kind=="fixed_wing") {
        view["asset_revision"]="profile-mesh";
      }
    }
    Json out=Json::parse(w.toJson());
    if(!view.empty() && out.contains("scenePreview")) out["scenePreview"]["view_state"]=std::move(view);
    return out.dump();
  }
  bool onTextChanged(std::string_view n,std::string_view v) override {
    if(n!="profile"||path==v)return false;
    path=v;return true;
  }
  bool onFileSelected(std::string_view n,std::string_view v) override {
    if(v.empty())return false;
    if(n=="browse") {path=v;return true;}
    if(n!="saveProfile")return false;
    invoke([this,value=std::string(v)] {
      flight::require(!last_profile.empty(),"请先生成一次回放映射，再保存 JSON。");
      std::ofstream out(std::filesystem::u8path(value),std::ios::binary|std::ios::trunc);
      flight::require(out.good(),"无法写入配置文件："+value);
      out<<last_profile.dump(2)<<"\n";
      flight::require(out.good(),"写入配置文件失败："+value);
      path=value;
      status="已保存自动映射配置："+value;
    });
    return true;
  }
  bool onIndexChanged(std::string_view n,int i) override {
    if(n=="dataset") {
      if(i==selected||i<0||size_t(i)>=datasets.size())return false;
      selected=i;invoke(list);return true;
    }
    if(n=="stageSelector") {
      if(i==0||i==1)details=i==1;
      return true;
    }
    if(n=="aircraftType") {
      static constexpr std::array<std::string_view,4> values={"auto","fixed_wing","multirotor","vtol"};
      if(i<0||size_t(i)>=values.size()||options.aircraft_type==values[i])return false;
      options.aircraft_type=values[i];return true;
    }
    if(n=="surfaceSource") {
      const std::string value=i==1?"command":"feedback";
      if((i!=0&&i!=1)||options.surface_source==value)return false;
      options.surface_source=value;return true;
    }
    if(n=="statusPlane") {
      static constexpr std::array<std::string_view,3> values={"camera","ground","both"};
      if(i<0||size_t(i)>=values.size()||options.status_plane==values[i])return false;
      options.status_plane=values[i];return true;
    }
    if(n=="cameraMode") {
      if(i!=0&&i!=1)return false;
      const auto value=i==0?flight::BuildOptions::CameraMode::route:flight::BuildOptions::CameraMode::follow;
      if(options.camera==value)return false;
      options.camera=value;++recenter_token_;invoke(list);return true;
    }
    return false;
  }
  bool onValueChanged(std::string_view n,double value) override {
    if(n!="modelScale"||options.model_scale==value)return false;
    options.model_scale=value;
    // The scene frame is a persistent widget: a value-only widget-data replay
    // is not guaranteed to revisit its embedded-view binding. Regenerating the
    // same digest is prefix-reused, but does publish the new view state.
    if(!preview_topics.empty())invoke(generate);
    return true;
  }
  bool onToggled(std::string_view n,bool checked) override {
    if(n=="showParts")options.show_parts=checked;
    else if(n=="showRpm")options.show_rpm=checked;
    else if(n=="showVoltage")options.show_voltage=checked;
    else if(n=="showTemperature")options.show_temperature=checked;
    else if(n=="showCommand")options.show_command=checked;
    else if(n=="showFeedback")options.show_feedback=checked;
    else if(n=="showState")options.show_state=checked;
    else return false;
    invoke(list);
    return true;
  }
  bool onClicked(std::string_view n) override{
    if(n=="refresh")invoke(refresh);
    else if(n=="generate")invoke(generate);
    else if(n=="recenter") {++recenter_token_;status="三维视图已重新以飞机为中心。";}
    else if(n=="fitRoute") {++recenter_token_;route_fit_pending_=true;status="已适配三维视图中的全部可见航线与地面。";}
    else if(n=="clearProfile") {path.clear();status="已切换为自动映射；生成时将从当前日志字段识别数据源和机型。";}
    else return false;
    return true;
  }
};

using Fields=std::map<std::string,PJ::sdk::FieldHandle>;
Fields fieldsFor(const PJ::sdk::CatalogSnapshot& cat,PJ::DatasetId id) {
  Fields fields;auto all=cat.fields();
  for(auto& topic:cat.topics()) if(topic.source.id==id) {
    for(uint32_t i=topic.first_field;i<topic.first_field+topic.field_count;++i){
      auto& f=all[i];auto key=std::string(PJ::sdk::toStringView(topic.name))+"/"+std::string(PJ::sdk::toStringView(f.name));
      flight::require(fields.emplace(key,f.handle).second,"Ambiguous field path: "+key);
    }
  }
  return fields;
}
flight::Series column(const PJ::sdk::ToolboxHostView& host,PJ::sdk::FieldHandle field,const std::string& key) {
  PJ::sdk::ArrowSchemaHolder schema;PJ::sdk::ArrowArrayHolder array;
  check(host.readSeriesArrow(field,schema.out(),array.out()));
  auto raw=array.get();auto desc=schema.get();
  flight::require(raw && desc && raw->n_children==2 && desc->n_children==2,"Invalid Arrow series: "+key);
  auto* time=raw->children[0];auto* val=raw->children[1];
  flight::require(time && val && time->length==val->length && desc->children[1] && desc->children[1]->format,"Invalid columns: "+key);
  flight::Series out;
  if(!time->length)return out;
  flight::require(time->buffers && val->buffers && time->n_buffers>=2 && val->n_buffers>=2 &&
                  time->buffers[1] && val->buffers[1],"Missing Arrow buffers: "+key);
  const auto ts=static_cast<const int64_t*>(time->buffers[1])+time->offset;
  const auto* valid=static_cast<const uint8_t*>(val->buffers[0]);
  const void* data=val->buffers[1];std::string_view format=desc->children[1]->format;
  out.reserve(time->length);
  auto copy=[&](auto sample){
    for(int64_t i=0;i<time->length;++i){
      auto j=i+val->offset;bool known=!valid||((valid[j/8]>>(j%8))&1);
      out.push_back({ts[i],known?double(sample(j)):std::numeric_limits<double>::quiet_NaN()});
    }
  };
  auto numeric=[&]<typename T>(){auto ptr=static_cast<const T*>(data);copy([ptr](auto j){return ptr[j];});};
  if(format=="g")numeric.template operator()<double>();else if(format=="f")numeric.template operator()<float>();
  else if(format=="c")numeric.template operator()<int8_t>();else if(format=="C")numeric.template operator()<uint8_t>();
  else if(format=="s")numeric.template operator()<int16_t>();else if(format=="S")numeric.template operator()<uint16_t>();
  else if(format=="i")numeric.template operator()<int32_t>();else if(format=="I")numeric.template operator()<uint32_t>();
  else if(format=="l")numeric.template operator()<int64_t>();else if(format=="L")numeric.template operator()<uint64_t>();
  else if(format=="b"){auto bits=static_cast<const uint8_t*>(data);copy([bits](auto j){return (bits[j/8]>>(j%8))&1;});}
  else throw std::runtime_error("Expected numeric or bool field: "+key);
  return out;
}
std::string fingerprint(const flight::Build& b) {
  uint64_t h=14695981039346656037ULL;
  auto byte=[&](uint8_t x){h=(h^x)*1099511628211ULL;};
  auto integer=[&](uint64_t v){for(int i=0;i<8;++i){byte(static_cast<uint8_t>(v));v>>=8;}};
  for(auto& l:b.layers){
    integer(l.name.size());for(char c:l.name)byte(c);
    integer(l.type.size());for(char c:l.type)byte(c);
    integer(l.entries.size());for(auto& e:l.entries){integer(e.t);integer(e.bytes.size());for(auto c:e.bytes)byte(c);}
  }
  return std::to_string(h);
}
class Toolbox : public PJ::ToolboxPluginBase {
  Dialog d_;
  PJ::DatasetId id() const {
    flight::require(d_.selected>=0 && size_t(d_.selected)<d_.datasets.size(),"Choose a loaded flight dataset.");
    return d_.datasets[d_.selected].first;
  }
  void list() {
    d_.fields.clear();if(d_.selected<0)return;
    auto catalog=toolboxHost().catalogSnapshot();check(catalog);
    for(auto& [key,f]:fieldsFor(*catalog,id())) d_.fields+=key+"\n";
  }
  void refresh() {
    std::optional<PJ::DatasetId> previous;
    if(d_.selected>=0)previous=id();
    auto catalog=toolboxHost().catalogSnapshot();check(catalog);d_.datasets.clear();d_.selected=-1;
    for(auto& ds:catalog->dataSources()){
      if(previous && ds.handle.id==*previous)d_.selected=int(d_.datasets.size());
      d_.datasets.emplace_back(ds.handle.id,std::string(PJ::sdk::toStringView(ds.name)));
    }
    if(d_.selected<0&&!d_.datasets.empty())d_.selected=0;
    d_.status=d_.selected<0?"请先用 PJ4 导入日志。":"选择与本架次匹配的配置。";list();
  }
  size_t publish(PJ::DatasetId dataset,const std::string& name,const flight::Build& b) {
    auto reader=objectReadHost();flight::require(reader!=nullptr,"Host has no object read service");
    const auto digest=fingerprint(b);std::vector<size_t> prefix;
    for(const auto& layer:b.layers) {
      size_t n=0;auto h=reader->lookupTopicOnDataset(dataset,name+"/"+layer.name);
      if(h){
        auto meta=Json::parse(reader->topicMetadata(*h),nullptr,false);
        flight::require(meta.is_object() && meta.value("flight_replay_id",std::string{})==digest,
                        "Existing result differs. Use a new namespace or reload this dataset.");
        n=reader->entryCount(*h);flight::require(n<=layer.entries.size(),"Unexpected existing entries");
        if(n){
          const auto& e=layer.entries[n-1];PJ::Timestamp stamp{};
          auto got=reader->readLatestAt(*h,e.t,&stamp);check(got);auto bytes=got->view();
          flight::require(stamp==e.t && bytes.size()==e.bytes.size() &&
            std::equal(e.bytes.begin(),e.bytes.end(),bytes.data()),"Existing layer prefix does not match");
        }
      }
      prefix.push_back(n);
    }
    size_t added=0;
    for(size_t i=0;i<b.layers.size();++i) {
      const auto& l=b.layers[i];if(prefix[i]==l.entries.size())continue;
      auto path=name+"/"+l.name;auto h=reader->lookupTopicOnDataset(dataset,path);
      if(!h){
        Json meta={{"builtin_object_type",l.type},{"flight_replay_id",digest}};
        if(l.type=="kSceneEntities")meta["pj_snapshot"]="true";
        auto created=toolboxHost().registerObjectTopicOnDataset(dataset,path,meta.dump());check(created);h=*created;
      }
      for(size_t j=prefix[i];j<l.entries.size();++j){
        const auto& e=l.entries[j];check(toolboxHost().pushOwnedObject(*h,e.t,{e.bytes.data(),e.bytes.size()}));++added;
      }
    }
    return added;
  }
  void generate() {
    const auto dataset=id();auto cat=toolboxHost().catalogSnapshot();check(cat);auto fields=fieldsFor(*cat,dataset);
    flight::require(!fields.empty(),"No numeric catalog for this dataset. Refresh.");
    std::vector<std::string> field_names;
    field_names.reserve(fields.size());
    for(const auto& [key,handle]:fields) {(void)handle;field_names.push_back(key);}
    std::filesystem::path profile_path;
    Json cfg;
    std::string map_summary;
    if(d_.path.empty()) {
      auto mapped=flight::autoMap(Json{{"namespace","flight_replay_auto"},{"aircraft_type","auto"}},
                                  field_names,d_.options.aircraft_type);
      cfg=std::move(mapped.profile);
      map_summary="自动映射："+mapped.source_format+"，匹配 "+std::to_string(mapped.matches.size())+
                  " 项，需人工核验 "+std::to_string(mapped.manual.size())+" 项。";
    } else {
      profile_path=std::filesystem::u8path(d_.path);
      cfg=flight::loadJson(profile_path);
      map_summary="载入配置："+cfg.value("source_format",std::string("unknown"))+"。";
    }
    d_.last_profile=cfg;
    auto name=cfg.value("namespace",std::string("flight_replay"));
    flight::require(!name.empty() && name.size()<=80 && name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")==std::string::npos,"Invalid topic namespace");
    d_.last_model_asset_url.clear();
    d_.last_model_asset_revision.clear();
    d_.last_model_asset_scale=1.0;
    std::optional<ModelAsset> model_asset;
    if(d_.path.empty()) {
      model_asset=datasetModelAsset(d_.datasets[d_.selected].second);
    } else if(cfg.contains("model_asset") && cfg["model_asset"].is_string()) {
      model_asset=namedModelAsset(cfg["model_asset"].get<std::string>(),
                                  cfg.value("model_asset_scale",1.0));
    } else if(cfg.contains("model_asset_url") && cfg["model_asset_url"].is_string()) {
      std::string model_path=cfg["model_asset_url"].get<std::string>();
      if(model_path.rfind("file:///",0)==0)model_path=model_path.substr(8);
      model_asset=ModelAsset{std::filesystem::absolute(std::filesystem::u8path(model_path)).generic_string(),
        std::filesystem::path(model_path).filename().string()+":"+
          std::to_string(std::filesystem::file_size(std::filesystem::u8path(model_path))),
        cfg.value("model_asset_scale",1.0)};
    }
    auto build_options=d_.options;
    if(model_asset) {
      d_.last_model_asset_url=model_asset->file;
      d_.last_model_asset_revision=model_asset->revision;
      d_.last_model_asset_scale=model_asset->scale;
      cfg["external_model_url"]=fileUrl(model_asset->file);
      cfg["external_model_scale"]=model_asset->scale;
      map_summary+=" 模型："+std::filesystem::path(model_asset->file).filename().string()+"。";
    }
    auto b=flight::prepare(cfg,profile_path.empty()?std::filesystem::path{}:profile_path.parent_path(),[&](const std::string& key){
      auto f=fields.find(key);flight::require(f!=fields.end(),"Field missing from the selected dataset: "+key);
      return column(toolboxHost(),f->second,key);
    },build_options);
    d_.mapping_details=b.mapping_details;
    d_.last_attitudes_=b.attitudes;
    d_.last_model_kind=b.aircraft_kind;
    ++d_.recenter_token_;
    d_.preview_topics.clear();
    d_.preview_dataset=d_.datasets[d_.selected].second;
    for(const auto& layer:b.layers)d_.preview_topics.push_back(name+"/"+layer.name);
    size_t added=0;
    try{added=publish(dataset,name,b);}catch(...){if(runtimeHostBound()) runtimeHost().notifyDataChanged();throw;}
    // Also notify when a prefix-identical regeneration added nothing: model
    // scale and visibility are view-state changes that still need a rebind.
    if(runtimeHostBound()) runtimeHost().notifyDataChanged();
    d_.status=map_summary+" 位置帧 "+std::to_string(b.positions)+"，含姿态帧 "+std::to_string(b.attitudes)+
      "，图层 "+std::to_string(b.layers.size())+"，新增对象 "+std::to_string(added)+
      "。三维预览已绑定到 "+name+"，固定坐标系为 flight_enu，模型大小倍率 "+
      std::to_string(d_.options.model_scale)+"。";
    if(!b.warnings.empty()) {
      std::string missing;
      for(size_t i=0;i<b.warnings.size() && i<6;++i) missing+=(i?", ":"")+b.warnings[i];
      d_.status+=" 未映射字段：" + missing;
      if(b.warnings.size()>6) d_.status+=" 等 "+std::to_string(b.warnings.size())+" 项";
    }
  }
public:
  Toolbox(){d_.refresh=[this]{refresh();};d_.list=[this]{list();};d_.generate=[this]{generate();};}
  uint64_t capabilities() const override{return PJ::kToolboxCapabilityHasDialog|PJ::kToolboxCapabilityNonModalDialog;}
  PJ_borrowed_dialog_t getDialog() override{d_.invoke(d_.refresh);return PJ::borrowDialog(d_);}
  std::string saveConfig() const override {
    return Json{{"profile",d_.path},{"options",{
      {"show_parts",d_.options.show_parts},{"show_rpm",d_.options.show_rpm},
      {"show_voltage",d_.options.show_voltage},{"show_temperature",d_.options.show_temperature},
      {"show_command",d_.options.show_command},{"show_feedback",d_.options.show_feedback},
      {"show_state",d_.options.show_state},{"aircraft_type",d_.options.aircraft_type},
      {"surface_source",d_.options.surface_source},{"status_plane",d_.options.status_plane},
      {"model_scale",d_.options.model_scale},{"camera",d_.options.camera==flight::BuildOptions::CameraMode::route?"route":"follow"}}}}.dump();
  }
  PJ::Status loadConfig(std::string_view s) override{
    if(s.empty())return PJ::okStatus();
    auto j=Json::parse(s,nullptr,false);
    if(!j.is_object()||(j.contains("profile")&&!j["profile"].is_string()))return PJ::unexpected("Invalid replay configuration");
    d_.path=j.value("profile",std::string{});
    if(j.contains("options")) {
      const auto& o=j.at("options");
      if(!o.is_object())return PJ::unexpected("Invalid replay display options");
      d_.options.show_parts=o.value("show_parts",d_.options.show_parts);
      d_.options.show_rpm=o.value("show_rpm",d_.options.show_rpm);
      d_.options.show_voltage=o.value("show_voltage",d_.options.show_voltage);
      d_.options.show_temperature=o.value("show_temperature",d_.options.show_temperature);
      d_.options.show_command=o.value("show_command",d_.options.show_command);
      d_.options.show_feedback=o.value("show_feedback",d_.options.show_feedback);
      d_.options.show_state=o.value("show_state",d_.options.show_state);
      d_.options.aircraft_type=o.value("aircraft_type",d_.options.aircraft_type);
      d_.options.surface_source=o.value("surface_source",d_.options.surface_source);
      d_.options.status_plane=o.value("status_plane",d_.options.status_plane);
      d_.options.model_scale=o.value("model_scale",d_.options.model_scale);
      const auto camera=o.value("camera",std::string(d_.options.camera==flight::BuildOptions::CameraMode::route?"route":"follow"));
      if(camera!="route" && camera!="follow")return PJ::unexpected("Invalid replay camera");
      d_.options.camera=camera=="route"?flight::BuildOptions::CameraMode::route:flight::BuildOptions::CameraMode::follow;
      ++d_.recenter_token_;
    }
    return PJ::okStatus();
  }
};
}
PJ_TOOLBOX_PLUGIN(Toolbox,kReplayManifest)
PJ_DIALOG_PLUGIN(Dialog,kReplayManifest)
