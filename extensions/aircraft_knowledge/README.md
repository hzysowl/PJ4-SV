# 飞机产品知识库 v0.2

这是 PlotJuggler 4 的独立 Widget 插件试用版。插件只管理普通文件夹中的飞机资料；核心功能完全离线，不调用 AI API、数据库、自动调参或仿真。

## 使用方法

1. 启动带插件的 PJ4：

   ```powershell
   .\run.bat --plugin-dir build\pj4_plugins\RelWithDebInfo
   ```

2. 在 PlotJuggler 中选择 **Custom Widget**，再选择 **飞机产品知识库**。
3. 点击 **打开演示项目**。会在当前用户的“文档/飞机产品知识库/演示项目”建立一个可编辑副本。
4. 左侧切换两架演示飞机，修改 Markdown，关联日志，然后点击 **保存**。
5. 关闭 PJ4 后重新打开项目，检查飞机列表、选中飞机和日志引用是否恢复。

发布包中的 `bin\Launch-Aircraft-Knowledge.cmd` 会加载默认知识库布局。布局恢复需要数据源，因此启动器使用 PJ4 内置的确定性测试数据；它不会影响知识库项目文件。

## 项目格式

每个项目文件夹包含：

```text
project.json
aircraft/
  aircraft_<stable-id>.md
logs/                    # 可选的内部日志目录
.aircraft-knowledge/
  recovery/
    aircraft_<stable-id>.autosave.md
```

`project.json` 的 `schema_version` 为 `1`，记录稳定项目/飞机 ID、Markdown 相对路径和日志引用。飞机问题与经验、分析流程卡保存在单架飞机的 UTF-8 Markdown 中。

内部日志引用使用项目相对路径。外部日志使用绝对路径并明确标记为“外部引用”。插件只登记日志位置、人工时间区间和备注，不复制、移动、改写或删除原始日志；引用缺失时可重新关联。

保存使用 `QSaveFile` 原子提交，并保留上一版 `<文件名>.bak`。编辑过程每 1.5 秒写入恢复草稿，正常保存或明确放弃后清除。项目与飞机资料不会写入 PlotJuggler 安装目录。

## 构建与测试

目标宿主为 PlotJuggler 4.1.0、Qt 6.12.0 MSVC 2022。Widget API 的 `min_sdk_required` 为 `0.39.0`；本仓库当前实际 SDK pin 为 `0.40.0`，未为本任务升级或降级。

```powershell
.\build.bat --skip-conan-install --target AircraftKnowledgePlugin
.\build.bat --skip-conan-install --target aircraft_knowledge_project_store_test
```

测试程序位置：

```text
build\extensions\aircraft_knowledge\RelWithDebInfo\aircraft_knowledge_project_store_test.exe
```

## Windows 试用包

```powershell
.\packaging\aircraft_knowledge\build_windows_trial.ps1
```

只生成便携 ZIP 而不生成安装器：

```powershell
.\packaging\aircraft_knowledge\build_windows_trial.ps1 -PortableOnly
```

脚本先验证并准备 PJ4、知识库插件和 APBin 日志插件，再生成：

```text
dist\aircraft-knowledge-v0.2\
  PlotJuggler-4.1.0-Aircraft-Knowledge-v0.2.0-Windows-x64-portable.zip
  PlotJuggler-4.1.0-Aircraft-Knowledge-v0.2.0-Windows-x64.exe
```

首次运行需安装 Qt Installer Framework。推荐使用本仓库固定的 4.7 安装脚本：

```powershell
powershell -ExecutionPolicy Bypass -File .\packaging\aircraft_knowledge\install_ifw.ps1
```

也可通过 aqtinstall 安装：

```powershell
python -m pip install aqtinstall
python -m aqt install-tool --outputdir .qt windows desktop tools_ifw
```

卸载只由安装器删除安装目录中的程序文件；用户选择的项目和日志不在安装目录中，卸载流程不会删除它们。仍建议在升级或卸载前自行备份项目。

Qt Installer Framework 4.7 会拒绝把程序安装到含中文等非 ASCII 字符的目录。遇到该提示时，请选择一个只含 ASCII 字符、可以使用空格的安装目录；知识库项目本身仍可放在中文和带空格路径中。便携 ZIP 也可直接放在中文路径下运行。

## v0.2 本地日志专业分析

在“关联日志”页选择一条日志，可以运行：

- **日志质量检查**：数据完整性、日志时长、采样率、抖动、丢帧率、质量评级和引擎警告。
- **FFT 频谱分析**：振动等级、振动 RMS（m/s²）、显著峰值频率（Hz）、峰值幅值（dBFS）、噪声基底（如引擎提供）、来源推测和警告。

两种分析都分析整份日志。v0.1 中人工填写的日志时间区间只作为资料保留，不会显示为已经应用的计算窗口。

分析通过独立 Python QProcess 调用 SmartTune 3.5.0
（提交 `a8eb189bd0e65280aea245580aa6e385af44a290`）的：

```text
smarttune.services.analysis.get_log_quality
smarttune.services.analysis.analyze_fft
```

支持的日志格式由 SmartTune 决定，包括 ArduPilot `.bin/.log/.tlog`、PX4 `.ulg`
以及 Betaflight `.bbl/.bfl`。不支持或缺少必要陀螺数据时，界面会显示明确的失败原因。

分析任务启动时固定项目、飞机和日志身份。即使用户切换到另一架飞机或另一份日志，结果仍归属于启动时的飞机。点击“保存分析记录”后，项目内生成：

```text
analysis/<run_id>/request.json
analysis/<run_id>/result.json
analysis/<run_id>/report.md
```

对应飞机 Markdown 只会追加 `../analysis/<run_id>/report.md` 相对链接，并明确标记“自动分析记录，待人工复核”。保存前会处理当前编辑器的未保存内容；保存失败时结果仍保留在内存中，已有报告不会被覆盖。

界面状态区别为运行中、成功待保存、失败和已取消。分析进程超时默认 5 分钟，也可点击“取消分析”；开发时可通过 `PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_TIMEOUT_MS` 调整。

开发版会优先查找 `py -3.10`、常用 Python 3.10 安装位置和 PATH 中的 Python，并实际校验
`rich`、NumPy、SciPy、pymavlink、pyulog 是否可导入。找不到兼容解释器时，可显式指定：

```powershell
$env:PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON = "C:\Python310\python.exe"
.\run.bat --plugin-dir build\pj4_plugins\RelWithDebInfo
```

Windows 发布包包含独立 CPython 3.10.7、NumPy、SciPy、pymavlink、pyulog、Rich、
SmartTune 规则和参数表。生产运行不依赖系统 Python、WSL、全局 `PATH` 或开发机上的
Python 包路径。精确版本记录在 `share/aircraft-knowledge/analysis/analysis-requirements.lock`。
打包流程同时验证已知频率的 FFT 单位、worker 与直接 SmartTune API 的结果一致性，以及缺少
陀螺数据时必须返回明确失败。

相关测试目标：

```powershell
.\build.bat --skip-conan-install --target aircraft_knowledge_analysis_runner_tests
.\build.bat --skip-conan-install --target aircraft_knowledge_widget_tests
.\build.bat --skip-conan-install --target aircraft_knowledge_project_store_test
```

真实 BIN GUI 集成测试通过环境变量指定日志：

```powershell
$env:PJ_TEST_REAL_BIN = "D:\path\to\flight.bin"
```
