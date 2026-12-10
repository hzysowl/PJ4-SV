# PJ4-SV 升降舵与螺旋桨回放样例

本包沿用整机 STL 样例的通用固定翼外形。三个 STL 已按同一个整机原点导出，以米为单位，+X 向前，+Y 向左，+Z 向上。螺旋桨是新加的示意网格。

## 导入 PJ4

1. 将 ZIP 解压到 `D:\PJ4Models`，合并已有的 `my_aircraft` 文件夹。检查 `D:\PJ4Models\my_aircraft\meshes\body_static.stl` 存在。若放在其他位置，修改 JSON 中三个 file:/// 路径。
2. 在 PJ4 打开 `actuation_demo/articulated_flight.csv`，选择 `time_s` 为时间列，单位选秒。
3. 打开 Aircraft Flight Replay，选这个新数据集，并选择同目录的 `articulated_flight.json`。机型选固定翼或自动识别，开启部件外形，模型大小设为 1.00。
4. 生成回放，显示 `flight_replay_articulated` 下的 `aircraft_*` 和 `actual_track`，固定坐标选 `flight_enu`。隐藏场景中上一轮的旧模型。

## 验收

- 5.0 s 切到反馈舵角后重新生成，反馈角为 4°。切到指令舵角后重新生成，指令角为 0°。升降舵应绕尾部铰链转动。
- 从 2.5 s 起至 8.0 s 前，样例转速为 30 RPM，10 Hz 下约 18°/帧。从 8.0 s 起转速回到 0 RPM。可拖动时间游标逐帧观察。
- 在样例 5.0 s，机身处于 ENU (2.5, 10, 10) m，机头向北。样例的舵角和转速为合成数据。
- 若配置找不到字段，按 PJ4 显示的实际 CSV 字段路径核对 `articulated_flight/` 前缀。

## 只有整机 STL 版本时

作动依赖插件代码读取 `fixed_wing_mesh_parts`。如果已经完成上一轮的分件代码修改，可直接使用文件。如果只做过整机 STL 修改，关闭 PJ4，在本地 PJ4-SV 工程根目录执行以下 PowerShell 命令。补丁基于此前的整机 STL 修改。只有检查通过再应用，工程有其他修改导致补丁不匹配时保留现场。

```powershell
$patch = 'D:\PJ4Models\my_aircraft\actuation_demo\replay_articulated.patch'
git apply --check $patch
if ($LASTEXITCODE -eq 0) {
    git apply $patch
    if ($LASTEXITCODE -eq 0) {
        .\build.bat --no-tests --no-demos --skip-conan-install --target aircraft_flight_replay
        if ($LASTEXITCODE -eq 0) { .\run.bat }
    }
}
```

| 网格 | 内容 | 铰轴 |
|---|---|---|
| body_static.stl | 原机身和电机壳 | 刚性固定 |
| elevator.stl | 原机身包中的中立升降舵 | [-0.482, 0, 0.032] m，方向 +Y |
| propeller.stl | 新增的双叶桨和桨毂 | [0.672, 0, 0] m，方向 +X |

机体与分件共用 FLU 坐标。日志模型用于显示和回放。
