# 飞机三维回放插件 v0.1

目标宿主为 Windows 版 PlotJuggler 4.2.1，对应 plotjuggler_sdk 1.2.0。插件名为 **Aircraft Flight Replay**。一份已加载的日志生成一组三维对象，飞机、目标、轨迹、地形和旁边的曲线共享 PJ4 的时间游标。包内有可编译源码和样例。Windows 定制宿主及三种二进制实飞日志仍需本机验收。

## 先看效果

用桌面浏览器打开 `examples/飞行回放样例.html`，时间停在 5 s。可以播放、拖动进度、旋转、缩放或切到俯视。网页内嵌的是 SDK 从本插件生成的对象重新解码得到的样例，不需要网络。真实插件通过 PJ4 原生 Scene3D 渲染。样例航线、地面和飞机尺寸均为合成数据。

| 样例时刻 | 实际位置 E、N、U（米） | 机头与目标 |
| --- | --- | --- |
| 0 s | 0，0，5 | 机头朝北，当前目标 WP2（0，20，15） |
| 5 s | 2.5，10，10 | 实机在第一段计划航线以东 2.5 m，WP2 仍为目标 |
| 10 s | 0，20，15 | 机头朝东，目标跳到 WP3（20，20，15） |
| 20 s | 20，20，15 | 到达 WP3 |

## 本地工程接入

1. 解压到当前 Windows 分支，例如 `extensions/aircraft_flight_replay/`。把该目录的 `CMakeLists.txt` 通过 `add_subdirectory(extensions/aircraft_flight_replay)` 挂到现有插件构建入口。若原工程已经扫描或统一纳管扩展，沿用其入口，避免重复注册。此包采用 SDK 公开的 toolbox 和 dialog 两个 C ABI 入口，界面用 Qt Designer XML 描述。
2. 在你平时能构建 4.2.1 和其他插件的 Visual Studio 开发终端，沿用原工程的 Conan 配置、SDK、架构和配置类型。先用工程原命令重新配置，再选择 `aircraft_flight_replay` 目标构建。下面示例中的目录和 Release 要与实际宿主一致。

   ```powershell
   $buildDir = Read-Host "现有 PJ4 构建目录"
   cmake --build $buildDir --config Release --target aircraft_flight_replay
   Get-ChildItem $buildDir -Recurse -Filter '*aircraft_flight_replay*.dll'
   Get-ChildItem $buildDir -Recurse -Filter 'aircraft_flight_replay.pjmanifest.json'
   ```

3. DLL 与同目录生成的 `.pjmanifest.json` 放在同一专用测试扩展目录。在 PJ4 偏好设置里将其加入扩展扫描目录并重启；也可用 **实际运行的** `plotjuggler.exe --plugin-dir "测试扩展目录"`。保留原有 CSV、ULog、APBIN 和 SLG 加载器的发现路径。打开 Toolbox 菜单确认出现 Aircraft Flight Replay。
4. 通过原 CSV 加载器导入 **保持原文件名的** `examples/demo_flight.csv`，首行为列名，逗号分隔，选择 `time_s` 为时间，秒为单位。先把 `east_m` 和 `up_m` 拖到曲线图，检查起止为 0–20 s。
5. 打开 Toolbox → Aircraft Flight Replay，刷新，选 `demo_flight` 数据集，选择 `examples/demo.json`，点击“生成三维图层”。在数据树的该架次下找到 `flight_replay`。将 `aircraft` 拖入三维绘图区创建 Scene3D，再把 `actual_track`、`target`、`mission`、`terrain`、`local_map` 拖到同一三维区。将时间游标置于 5 s。需要时，在场景坐标下拉框选择 `flight_enu`，高程图层选 `elevation`。
6. 用底部的宿主时间游标前后拖动，检查上表四个点。把 `state` 拖入可显示相对高度及配置的状态值；`poses` 可用于原生姿态标记和尾迹。布局保存沿用 PJ4。重新打开日志后按相同配置生成派生图层；重复点击同一结果时“新增对象”应为 0。

## 数据和显示各归哪一层

| 层 | 输入/职责 | 本包入口 |
| --- | --- | --- |
| 日志导入 | 四种格式各自由现有加载器解码为可绘制的数值序列，保留实例、单位和时间戳 | 现有格式插件 |
| 字段绑定 | 从**选定数据集**读取目录与 Arrow 数值/布尔列，配置记录实际字段名、比例、坐标系、有效标志 | `src/plugin.cpp`、`profiles/` |
| 位姿和时间 | 同消息分量按相同宿主纳秒时戳配对。位置时间驱动绘制，姿态在覆盖区间用最短弧 SLERP。超时或无效的位置分段，姿态失效时用位置点 | `src/geometry.cpp`、`src/replay.cpp` |
| 输出与游标 | 生成 SDK 的 SceneEntities、PosesInFrame 和 GridMap，挂回原数据集。静态计划和全程实际航迹可单独关闭；当前飞机与目标随游标移动 | `src/replay.cpp`、`src/plugin.cpp` |

`position` 支持 `enu`（东、北、上，米）、`ned`（北、东、下，米）、`geo_msl` 和 `geo_ellipsoid`（纬度度、经度度、高度米）。地理坐标须提供同基准的 `origin`。`geo_ellipsoid` 走 WGS84 大地坐标 → ECEF → ENU。场地尺度的 `geo_msl` 用零椭球高近似求水平坐标，垂直方向使用同一正高基准的高度差。图中的 U 表示高于原点的高度。原点与地形配准正确之后，才可用同一水平点的地面高程计算离地高度。本版没有计算离地高度告警。

`attitude` 支持 `frd_ned_wxyz`、`frd_ned_rpy_deg`、`frd_ned_rpy_rad`、`flu_enu_xyzw`。世界坐标统一 ENU，模型机体轴为前、左、上。由 PX4 或常用航空欧拉角进入时同时转换世界轴与机体轴。用机头朝北、朝东的已知片段检查方向。若只有位置，可删除 `attitude`，用圆点回放。若只有姿态，可选择 `mode: attitude_only` 并仅配置姿态，模型在展示原点转动，不绘制航迹或地形。

`target` 是随时间变化的飞控记录，默认 `kind: active_waypoint`。离散目标变化按阶跃显示；明确记录的是连续位置指令时用 `kind: trajectory`，增加 `target_track` 图层。`mission.points` 用于登记计划航点，按给定顺序编号和连线。不提供某类数据时省略其配置。样例手工登记了三点计划；本版没有自动提取所有固件的完整任务，也没有实现 QGC .plan 或复杂绕航指令解析。直连各计划点只是计划几何。

## 让四种日志进入同一视图

| 格式 | 第一次接入时做什么 | 本次状态 |
| --- | --- | --- |
| CSV | 从样例配置替换 topic、列名、单位和姿态约定。CSV 主题默认随文件名变化。不同表头可保存成不同配置 | 提供 201 行可复核合成样例，已跑 SDK 对象测试 |
| PX4 ULG | 对照字段清单选择 `vehicle_local_position` 的 NED、`vehicle_attitude` 的四元数，检查多实例和数组名、有效标志、估计器复位。如记录了适用的 setpoint，再加目标映射 | 提供 `px4_ulg.example.json`，待实机样本核对 |
| ArduPilot BIN | 从实际 APBIN 目录选 `POS` 或有定位质量记录的 GPS 实例、`ATT` 等。核实经纬度缩放、海拔基准和来源；有些加载器已展开度和米，重复乘比例会得到错误轨迹 | 提供 `ardupilot_bin.example.json`，真实参考原点必须填写 |
| 自定义 SLG | 从本架次字段清单复制**真实路径**。可从现有 `vehicle_gps_position/alt` 对应的原始序列跟踪实例及缩放，名称相似不代表与 ULG 同义。按协议版本/机型保存配置 | `plane_slg.example.json` 已按 `DW05` 架次校验；`company_slg.example.json` 仍是占位模板 |

配置的 `max_gap_s` 控制位置断段、姿态允许插值的最长间隔；应按源采样率设置。`display_hz` 是显示上限，低频 GPS 的实际时间分辨率不变。`target.max_age_s` 是目标刷新有效期，按该飞控消息的发布方式配置。`scale` 为逐分量乘数。`valid_fields` 可录入同消息的有效标志，任一为零或缺失则本帧无效。`constant_fields` 可绑定参考原点或复位计数，变化时中止并提示采用连续片段或核实过的全局位置。仅手持姿态和位置本身不能表达 GNSS 修复状态，真实资料中应选用相应的质量字段，或在加载器产生明确的有效标志。当前有效标志按非零判定；多级枚举须先转换为有效/无效。

### 已验证的 SLG 架次

`profiles/plane_slg.example.json` 对应 `DW05_12S_4KG载重续航测试log_16_2025-6-20-14-36-38.slg`，关键绑定如下：

| 显示内容 | SLG 字段 | 约定 |
| --- | --- | --- |
| 飞机位置 | `SLG/vehicle_local_position/{x,y,z}` | NED 米，插件转换为 `flight_enu` |
| 断轨/复位 | `xy_valid`、`z_valid`、`xy_reset_counter`、`z_reset_counter` | 无效或计数变化时断轨 |
| 飞机姿态 | `SLG/vehicle_attitude/{roll,pitch,yaw}` | NED/FRD 弧度 |
| 当前目标 | `SLG/position_setpoint_triplet/current/{lat,lon,alt,valid}` | 地理 MSL 度/米 |
| 电池 | `voltage_filtered_v`、`current_filtered_a` | V、A |
| 大气温度 | `SLG/vehicle_air_data/baro_temp_celcius` | °C；该架次没有 ESC 温度 |
| 俯仰指令/反馈 | `vehicle_attitude_setpoint/pitch_body`、`vehicle_attitude/pitch` | 源为弧度，配置缩放为度 |
| 转速 | 没有 RPM 字段 | 勾选后明确显示 `[MISSING]`，不以油门/PWM 代替 |

操作流程：在工程根目录运行 `run.bat`，用 SLG 加载器打开该日志，再打开 **Toolbox → Aircraft Flight Replay**，架次选择 `plane_sample.slg [4]`，配置选择本文件旁的 `profiles/plane_slg.example.json`，按需勾选部件外形、转速、电压/电流、温度、指令舵角和反馈舵角，点击“生成三维图层”。在数据树把 `flight_replay_plane_slg/aircraft`、`state`、`actual_track`、`poses`、`target`、`target_track`、`mission`、`terrain` 拖入同一个 3D 视图，场景固定坐标系选择 `flight_enu`。拖动底部时间游标即可让三维标签、目标和二维曲线同步；暂停后仍可倒拖。`plane_slg_ground.json` 只是 `U=0` 的本地地面网格，本机没有该场地实测 DEM，不能据此计算离地高度。

## 接入场地与高程

- 场地轮廓、跑道中线等用 `map.lines`，注明坐标系。无地形数据时可以只开 PJ4 坐标网格。
- 现成局部 DEM 用 `terrain.file` 指向高程 JSON。行从南到北、列从西到东，`x0,y0` 是西南像元的外角，`dx,dy` 以米计，`null` 表示 NoData。样例土丘最高 3 m，西南角有一个 NoData 像元。
- 对 GeoTIFF，可在装有 GDAL Python 绑定、pyproj 和 NumPy 的环境里离线执行下面的例子。替换为**实测场地原点**和 DEM 对应的垂直基准，输入必须是以米计的地面高程。插件本身无需 GDAL。工具按最近像元取样，支持场地原点 20 km 内的局部区域。输出自带 `origin`。将其中的原点和 `vertical_datum` 填入飞机配置，插件会校验一致性。本地 NED 日志还须核实其估计器原点与此场地一致。

```powershell
python tools/dem_to_grid.py field.tif field_grid.json --origin 36 114 100 --corner -500 -500 --size 200 200 --cell 5 --vertical-datum EGM96
```

地图目前有场地矢量线与数值高程。卫星正射影像、在线瓦片和自动高程基准转换属于后续功能。

## 验证现状与发布前最后一步

本包使用固定版本的 SDK 头、工具箱实现和原生对象编解码源，在 Linux 上以 C++20 编译、链接共享库并读取两个 ABI 入口。样例实际经过 C++ 回放内核和 SDK 编码/解码。覆盖了朝北/朝东、NED 高程符号、地理坐标、四元数符号、当前目标、轨迹缺口、有效标志、复位和地形 NoData。另以带地理参考的合成栅格验证了转换器。网页检查覆盖 Canvas 绘制、拖动、切换相机和播放暂停。包内不带 Windows DLL。

在支持的本机配置中，可开启 `FLIGHT_REPLAY_BUILD_TESTS=ON`，构建 `flight_replay_check` 后在构建目录执行 `ctest -C Release -R flight_replay_fixture --output-on-failure`。转换器的独立测试为 `python tests/test_dem.py`。Windows 最终要用**实际宿主 EXE、实际加载的 DLL 和四份样本**验收。每份记录字段映射、时间单位、坐标和高度基准，在地面静止段、转弯段、航点切换处对照原曲线或地面站。加载相同字段名的两架次再验证一次归属。重复生成应增加零条目。更改配置时换用新的 `namespace` 或重新加载数据集。长日志当前同步生成，须在目标电脑实测耗时与内存，再决定后台分批生成。

## 上游入口

- [PlotJuggler 4.2.1 Scene3D 架构](https://github.com/PlotJuggler/PlotJuggler/blob/4.2.1/pj_scene3D/docs/ARCHITECTURE.md)
- [SDK 1.2.0 Toolbox 数据接口](https://github.com/PlotJuggler/plotjuggler_sdk/blob/v1.2.0/pj_base/include/pj_base/sdk/plugin_data_api.hpp)
- [官方 CSV 加载器](https://github.com/PlotJuggler/pj-official-plugins/blob/9361d66302c6adab5b033d3b1e13d11b75d1eb3e/data_load_csv/csv_source.cpp)
- [PX4 局部位置](https://docs.px4.io/main/en/msg_docs/VehicleLocalPosition) · [PX4 姿态](https://docs.px4.io/main/en/msg_docs/VehicleAttitude) · [ArduPilot Plane 日志字段](https://ardupilot.org/plane/docs/logmessages.html)
