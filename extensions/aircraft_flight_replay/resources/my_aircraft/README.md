# PJ4-SV 整机外形替换样例

`meshes/body.stl` 是一个米制的通用固定翼外形，源自已有分件样例，机身、推进电机和中立位置的升降舵已按各安装位置合并为一个显示网格。模型前、左、上分别为 +X、+Y、+Z。`aircraft.urdf` 用相对路径读取网格，把它挂到回放插件的 `aircraft_body` 帧。两份文件与相对目录一起移动即可。

## 用现成样例检查

1. 解压后在 PJ4 用 CSV 加载器打开 `check/combined_flight.csv`，时间列选择 `time_s`，单位选择秒。已有正常日志回放也可直接使用。
2. 在 Aircraft Flight Replay 选择该数据集与 `check/combined_flight_profile.json`，生成图层。CSV 加载器若生成不同字段前缀，以界面字段清单为准，调整 profile 的完整字段路径。
3. 将该回放的 `frames` 与 `actual_track` 放在同一 Scene3D，固定坐标选 `flight_enu`。通过 **Model/URDF → File → +** 加载本目录的 `aircraft.urdf`。
4. 隐藏同场景的旧 `aircraft_*` 外形，保留 TF。回放 5.0 s 时样例机头朝北，10.0 s 朝东。当前模型包只有一个刚体，舵面和电机都随整机姿态运动。

## 换成自己的模型

1. 在 SolidWorks 打开整机零件或装配体，确认外观零件可见。建立用于回放的输出坐标系，原点取你定义的机体基准点，例如飞控安装基准，三轴指向机头、左翼、机背。
2. 通过 **文件 → 另存为 → STL → 选项** 导出。建议选二进制，以米为单位。装配体勾选合并到一个文件，选刚设置的输出坐标系。若版本提供“不要将 STL 输出数据平移到正坐标空间”，启用它以保留选定原点。菜单文字随版本变化。
3. 将结果保存为 `meshes/body.stl`，保持 URDF 内的相对路径一致。若导出数值是毫米，将 URDF 的 `scale` 调为 `0.001 0.001 0.001`。重新加载 URDF 后核对一项已知尺寸，例如你的 Cessna 182 翼展约 1.50 m。
4. 模型若有固定的朝向偏差，可在 `<visual>` 内加入 `<origin xyz="0 0 0" rpy="0 0 0"/>` 后改实际轴角。URDF 的 `rpy` 用弧度，`xyz` 用米。优先在 CAD 中把朝向和原点定好。
5. 网格显示但飞机不随游标移动时，核对该 Scene3D 收到了 `frames`，根 link 名称是 `aircraft_body`，并选择有有效姿态的时间段。网格不显示时，先核对文件名、相对路径和比例。

## 样例范围

包内 CSV、模型和场地为合成资料。包内飞机是通用外形，翼展约 1.68 m。案例相对路径、STL 几何、URDF 根节点和 CSV 对照帧已在制作时检查。Windows 原生 Scene3D 仍需本机试载。

- [SolidWorks STL 导出选项](https://help.solidworks.com/2020/English/api/swconst/FileSaveAsSTLOptions.htm)
- [PJ4-SV 场景模型层](https://github.com/hzysowl/PJ4-SV/blob/d022468f038d7baad1b752434e6d762e6eccbf82/pj_scene3D/docs/ARCHITECTURE.md#L779)
