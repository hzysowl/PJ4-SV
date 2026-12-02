# SVehicle SLG Loader (PJ4)

`data_load_slg` is a standalone Windows x64 PJ4 4.1.0 extension. Use **Marketplace → Install from ZIP** to install its archive, then open a `.slg` or `.slog` from File → Open Data File. Restart if Marketplace requests it. The extension does not claim `.ulg` or `.bin`.

```powershell
.\build.bat --skip-conan-install --target DataLoadSLGPlugin
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\packaging\pack_slg_windows.ps1
```

This produces `dist/slg-plugin/data_load_slg-1.0.0-windows-x64.zip`, containing the plugin DLL, its embedded PJ4 manifest, and the matching Qt6Core runtime needed by PJ4's isolated Marketplace admission helper. The ZIP can be hosted as a download or referenced from a compatible Marketplace registry. This repository does not publish an entry to a remote registry.

Format reference: `SVehicleDataploter/plotjuggler_plugins/DataLoadULog/ulog_parser.cpp`. The loader uses the original SLog microsecond clock, numeric fields and per-message instances. Topics appear as `SLG/<name>` for instance 0 and `SLG/<name>/#<instance>` for other instances. Array indices use the old editor's `.00`, `.01`, … suffixes. Firmware/board information and the initial logged parameter snapshot are shown under Dataset Info. Timed text is published at its original time under `SLG/Events/Log`. The latest value carried by each untimed `Q` record is listed separately in loader metadata; it does not overwrite the initial snapshot. Unknown records and untimed boot text are not published as synthetic events. Units are not inferred from field names.

The curve tree presents SLG data under **常用数据** (the original DataLoadULog Chinese groups and field names) and **详细数据** (the original parsed topic and field paths). When a message has multiple instances, the detailed tree groups instance 0 with every other `#N` instance and keeps those groups collapsed.

Right-click a loaded SLG dataset and choose **Event Labels...** to choose which timed log, event and state labels remain on the plot. Clicking a row seeks to its trigger time; **Show all** restores every label, while **Show selected** keeps only the checked selection.

For APBin and SLG, right-click a loaded dataset → **Parameters…**. The selector switches among parameter-bearing datasets that were loaded when the dialog opened. The dataset ID and path distinguish same-named files. Export applies to the complete snapshot of the selected dataset, independent of filtering. For an already-open BIN imported with an older loader, reload it with APBin 1.3.0 first.

To repeat the loader smoke test, launch a fresh PJ4 instance with `--mcp` and
the extension installed, then run:

```powershell
python pj_app/plugins/DataLoadSLG/tests/smoke_windows.py <PJ4-PID>
```

The probe tests a synthetic nested array, two instances, a parameter and a
timed text channel, and rejects a truncated file. Pass `--sample` with CD35
`log_28_2026-11-6-14-21-51.slg` to check the 319 barometer samples against the
legacy parser. Pass `--evidence` to retain the requests and replies.

The native plot overlay shades `vehicle_status.nav_state` intervals by PX4 flight mode and places timed `L` log messages, `event` records, and key arming/failsafe/landing state changes on the time axis. These markers share the SLG microsecond clock with the curves. `SLG/Events/Timeline` also exposes marker time, category, label, description, severity and end time as regular fields for inspection and export.

Flight-mode names follow SVehicle's original `DataLoadULog` mapping rather than stock PX4 numbering: for example,
`15` is **自稳**, not `AUTO_TAKEOFF`.
