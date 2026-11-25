# 飞机产品知识库 v0.6

这是 PlotJuggler 4 的独立 Widget 插件试用版。知识库、日志引用和 SmartTune
分析可完全离线使用；v0.6 提供飞机配置/架次、真实 ArduPilot BIN 字段窗口、
声明式分析流程、证据/问题/修改/复测关联，以及可追溯的 DeepSeek 资料分析助手。

## 使用方法

1. 启动带插件的 PJ4：

   ```powershell
   .\run.bat --plugin-dir build\pj4_plugins\RelWithDebInfo
   ```

2. 在 PlotJuggler 中选择 **Custom Widget**，再选择 **飞机产品知识库**。
3. 点击 **打开演示项目**。会在当前用户的“文档/飞机产品知识库/演示项目”建立一个可编辑副本。
4. 左侧切换两架演示飞机，修改 Markdown，关联日志，然后点击 **保存**。
5. 关闭 PJ4 后重新打开项目，检查飞机列表、选中飞机和日志引用是否恢复。
6. 如需使用 AI 助手，打开 **AI 助手** 页，通过 **API 设置...** 配置用户自己的
   DeepSeek API Key，再新建会话并提问。没有 Key 时不要新建 API 请求，原有知识和
   离线分析功能不受影响。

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
dist\aircraft-knowledge-v0.6\
  PlotJuggler-4.1.0-Aircraft-Knowledge-v0.6.0-Windows-x64-portable.zip
  PlotJuggler-4.1.0-Aircraft-Knowledge-v0.6.0-Windows-x64.exe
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

## DeepSeek 本地资料与分析助手

AI 助手位于知识库的 **AI 助手** 页，只能访问创建会话时绑定的项目、飞机、已登记日志和
该飞机档案中已关联的报告。切换飞机不会改变运行中回复的归属；如果当前选择与会话归属
不同，“保存为分析记录”会保持禁用。

基础本地工具为：

```text
read_aircraft_context
read_analysis_report
run_log_quality
run_fft
list_log_signals
read_log_window
analyze_log_window
show_log_window
run_analysis_workflow
```

模型只能提供实际注册的工具名和参数；应用会校验 `log_id`、`run_id`、当前飞机和项目边界。
`run_log_quality` 与 `run_fft` 实际复用 v0.2 的异步 SmartTune 任务，并优先读取同一日志
SHA-256 的已有报告。原始日志、任意路径、脚本命令和其他飞机资料不会作为工具能力开放。

当知识库 Widget 已绑定 PJ4 宿主数据桥时，工具表会动态增加：

```text
list_pj4_datasets
read_pj4_window
analyze_pj4_window
show_pj4_window
compare_pj4_windows
```

这五个工具只读取当前飞机已登记、且已经加载到 PJ4 datastore 的 dataset。数据直接经
`CustomWidgetDockWidget::pj4DatasetSources` 和 `pj4ReadWindowData` 访问
SessionManager、CatalogModel 和 DataReader，结果标记为 `pj4_datastore`。如果日志文件存在
但 dataset 未加载，返回值是 `dataset_not_loaded`；工具不会自动加载，也不会回退到独立
BIN 文件解析。独立文件工具必须明确标记为备用解析来源，不能冒充 PJ4 宿主读取。

`list_pj4_datasets` 的目录项包含 dataset、字段、实例、单位、原始/派生标记和日志
SHA-256；绝对 `source_path` 不会发送给模型。`compare_pj4_windows` 只在字段名、实例、
数值类型、单位、窗口时长、配置版本和用户明确给出的飞行阶段标签均通过检查时计算差异。
配置未知、配置不同或阶段未提供时，仍返回两份各自窗口的客观指标，但
`comparison.comparable=false`，不生成差异结论。

默认服务配置：

```text
API 地址：https://api.deepseek.com
模型名：deepseek-chat
协议：Chat Completions，非流式
工具轮次上限：4
默认超时：60 秒
```

模型名可配置。使用思考模型时，应用会保留并回传 `reasoning_content`；本轮不实现流式输出。
任何配置为非 HTTPS 的地址都会被拒绝，只有 `localhost`/`127.0.0.1`/`::1` 允许 HTTP，
用于本地模拟协议测试。

“API 设置...”中的“最大工具循环”可配置为 1～12 轮，默认 4 轮。一个 DeepSeek
响应即使包含多个工具调用也只计一轮。事故类问题通常需要先查背景、字段和事件，再读取
局部窗口并运行流程，建议临时提高到 6～10 轮；完成后可恢复 4 轮。达到上限时会明确提示
到 API 设置中提高该值，不把未完成回答显示为成功。

API Key 优先保存到 Windows 凭据管理器；凭据不可用时只保留在本次进程内存中。Key 不会写入
项目、日志、报告、安装包或命令行。应用不读取 Codex 或其他开发工具的配置/凭据。

助手发送范围会在每次发送前展示，包括当前飞机、日志索引、报告数量和问题预览。档案和报告
按字符数截断并隐藏绝对路径。正文只能引用程序生成并返回给模型的 `[S1]` 等来源 ID；无法映射
的引用会标记为“未确认引用”。

用户点击“保存为分析记录”后，项目内生成：

```text
assistant/<record_id>/request.json
assistant/<record_id>/response.json
assistant/<record_id>/sources.json
assistant/<record_id>/tool_calls.json
assistant/<record_id>/execution_events.json
assistant/<record_id>/report.md
```

本轮新执行的 SmartTune 结果先以 v0.2 格式保存到 `analysis/<run_id>/`。助手记录和飞机档案
链接使用原子保存，统一标记“AI 辅助分析，待人工复核”。模型输出不会自动修改飞机档案，
用户不点击保存时只存在于当前内存会话。

### 界面与执行追溯

- 顶部紧凑显示当前飞机、可用日志数、模型、API Key 状态和任务状态。
- “发送范围与内容预览”默认折叠；聊天为主区域，输入、发送和停止按钮固定可见。
- 草稿/来源/执行记录侧栏可折叠、可拖动，宽度和折叠状态随知识库布局保存。
- 每次问答生成稳定 `message_id`。侧栏可切换历史回答，并查看该回答对应的草稿、来源、
  提问时间和回答时间；保存只绑定当前选中的回答。
- 草稿提供 Markdown 预览与原文编辑两种模式；“复制 Markdown”复制原始文本，表格不会
  被渲染结果替换。
- “执行记录”直接来自 API 客户端、工具路由和 AnalysisRunner 事件，显示 request_id、
  tool_call_id、run_id、缓存状态以及是否实际启动计算进程。技术细节位于可展开子节点。
- 来源显示“有效/已过期/未知”。来源带有项目相对位置和内容哈希；源文件变化后旧引用不会
  被误判为仍然有效。
- 分析工具支持 `force_refresh=true`，界面上的“分析工具重新计算”会让本轮质量/FFT 工具
  绕过缓存。只有日志 SHA-256、输出语义版本、SmartTune 版本和当前规则指纹全部匹配时才
  允许缓存复用。
- 分析输出语义版本提升为 `2`。旧 v0.2/v0.3 报告仍保留，但不会再被当作当前语义下的
  可复用缓存。
- 磁罗盘未映射时样本数显示“未知”而不是占位值 `1`；Motor 未映射时明确说明无法区分
  “原始日志缺失、未映射或未检查”。RATE/PID 的抖动和丢帧只描述该消息间隔，不代表整份
  日志或事故期间完整。
- v0.3.1 当时没有原始字段窗口能力；v0.6 已通过下述真实字段工具补足。只有实际调用
  工具并返回窗口证据时，界面和助手才能声明已读取相应字段、时间窗或曲线。

## v0.6 配置、日志取证与分析流程

v0.6 将原计划的配置/架次、日志取证、复用流程、问题闭环和新会话检索合并交付。

### 项目 schema 2

项目打开时：

- schema 1 会自动备份为 `project.json.bak` 并迁移为 schema 2。
- 原有项目 ID、飞机 ID、Markdown 和日志引用保持不变。
- 缺失的配置、架次、证据或状态背景显示为未知，不自动编造。

每架飞机新增以下稳定 ID 记录：

- 配置快照：固件、动力/能源、传感器、通道功能和可选参数 JSON。
- 架次：环境、当时配置 ID、已登记日志 ID、标签和备注。
- 证据：日志指纹、字段/实例、时间基准、实际覆盖、解析/算法/流程版本和结果。
- 问题：观测、假设、支持/反对证据、修改和复测关联、人工状态历史。
- 修改：内容、实施版本、配置和问题关联。
- 复测：实测架次、配置、证据、结果和备注。

修改当前配置只影响新记录，不会改写旧架次绑定的配置 ID。

问题状态只能由人工按以下路径变更：

```text
待复核 → 已复核待验证 → 验证通过 / 验证未通过
```

`验证通过`前必须关联至少一条实测复测记录。界面可撤销最近一次状态变更；
AI 和本地自动分析都不会自动晋升经验。

### 真实日志证据

“记录与流程”页对当前飞机已登记日志运行整份分析流程。真实字段工具包括：

- `list_log_signals(log_id)`：真实消息、字段、实例、单位、数量、时间范围和事件索引。
- `read_log_window(log_id, signal_ids, t0, t1)`：字段窗口、实际覆盖、缺项和降采样。
- `analyze_log_window(...)`：极值、时间、变化量、间隙和最近时间戳对齐的期望/实际偏差。
- `show_log_window(...)`：在插件自有“日志证据”页实际绘制曲线并标记窗口。
- `run_analysis_workflow(...)`：运行 JSON 声明的固定流程。

`t0/t1` 使用日志第一个 `TimeUS` 为 0 秒。当前字段窗口只支持 ArduPilot DataFlash
`.bin`；不支持的格式明确报不可用。角度变化可启用周期跨界处理。降采样使用桶内
最小/最大并保留首尾，界面和结果均标记“已降采样”。

证据查询缓存键包含日志 SHA-256、查询范围、解析器版本、算法版本和流程版本。
勾选“分析工具重新计算”会绕过缓存。失败或取消不会回退成缓存成功。

### PJ4 宿主数据桥与历史联合分析

知识库 Widget 创建时会接收宿主 `CustomWidgetDockWidget` 的只读桥。它不是 SDK 自动
提供的全局目录：插件只能通过该宿主的当前 SessionManager/CatalogModel 读取数据。
“记录与流程”页的“PJ4 宿主字段”和“读取 PJ4 窗口”不需要经过模型，可直接列出已加载
dataset/字段、读取选定窗口，并在插件自有“日志证据”页画出曲线。

对当前和历史日志做联合分析时，必须分别提供当前与历史日志的相对窗口，并显式填写两侧
阶段标签；程序会核对字段实例、类型、单位、窗口时长、日志 SHA-256 和架次配置 ID。
两份日志各用自己的 dataset 时间基准，不使用绝对路径或文件名作为身份。配置或阶段
不可证明一致时只显示各自窗口指标和不可比原因，仍可保存为待人工复核记录。SmartTune
的质量/FFT仍是整份日志任务，不会冒充窗口计算；`run_log_quality`/`run_fft` 的实际范围
会在执行记录中单独标明。

启动器应使用打包目录中的插件：

```powershell
.\run.bat --plugin-dir build\pj4_plugins\RelWithDebInfo
```

如果开发者同时安装了旧版扩展，PJ4 的启动诊断会显示重复插件被忽略；以
`build\pj4_plugins\RelWithDebInfo\aircraft_knowledge.dll` 或安装包内的权威副本为准。
可用 `--validate-plugins` 和 `--expect-plugin aircraft-knowledge=0.6.0` 检查实际版本。

### 三套内置流程

内置流程位于插件资源中，也可在项目的 `workflows/<id>.json` 覆盖：

- `attitude_rate_tracking`：姿态/角速率跟踪。
- `power_change`：供电变化。
- `mode_error_events`：模式/错误事件关联。

流程声明适用性、前置字段、单位、步骤、判读条件和限制。步骤只能使用
`expected_actual`、`extrema`、`delta`、`gaps`、`events` 白名单操作，
不支持任意脚本、命令或通用规则语言。未提供可靠阈值时只输出客观值并标记
“待人工复核”。

从安装包的 `share/aircraft-knowledge/workflows/` 复制 JSON 到项目的
`workflows/` 即可编辑；相同 ID 的项目定义覆盖内置版本。版本变化会改变
缓存键，旧运行目录和旧报告不会覆盖。

### 保存和检索

- 用户点击“保存证据记录”后，项目写入 `evidence/<run_id>/result.json` 和
  `report.md`，并在飞机 Markdown 追加相对链接。
- AI 记录确认后会保存来源、工具调用、执行事件和本轮生成的证据。
- 新会话通过 `read_aircraft_context` 检索当前飞机的配置、架次、问题标签、
  证据、修改和复测索引。
- 所有自动内容统一标记“待人工复核”；状态晋升仍需人工操作。

### v0.6 限制

- PJ4 字段发现与时间窗读取通过白名单工具完成；不支持任意脚本、命令或通用规则语言。
- 事件接近只表示时间相关，不自动声明因果。
- RATE/PID 间隔只描述相应消息，RCOU 不解释为实测转速或推力。
- 状态“验证通过”基于用户关联并确认的实测复测记录，不由模型判定。
