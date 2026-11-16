# 飞机产品知识库 v0.1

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
dist\aircraft-knowledge-v0.1\
  PlotJuggler-4.1.0-Aircraft-Knowledge-v0.1.0-Windows-x64-portable.zip
  PlotJuggler-4.1.0-Aircraft-Knowledge-v0.1.0-Windows-x64.exe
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
