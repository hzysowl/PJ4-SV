# ArduPilot BIN (`data_load_apbin`)

This optional desktop extension ports the `DataLoadAPBin` functionality from
the PJ3 reference tree into the PJ4 plugin SDK.

It is a normal PJ4 `DataSource` plus embedded `Dialog` DSO. It does not add
ArduPilot-specific branches to `pj_app` or `pj_runtime`.

## Features

- Decodes ArduPilot DataFlash `FMT`, `FMTU`, `MULT`, `UNIT`, `PARM`, `MSG`,
  `EV`, and `ERR` records.
- Publishes scalar message fields as `APM/<message>/<field>` topics and splits
  instance-bearing messages into `APM/<message>/#<instance>` topics.
- Applies `MULT` scaling, `UNIT` metadata, per-instance splitting, and GPS
  week/millisecond time synchronization.
- Converts DataFlash `TimeUS` from microseconds to seconds before time
  synchronization, so multiple BIN files share a real time axis.
- Optionally aligns every file to its first `ARMED`/`AUTO_ARMED` event (the PJ3
  "align to takeoff" behavior), making multi-flight comparisons start together.
- Adds semantic labels for RC inputs/outputs and GPS, compass, barometer, and
  IMU instances using decoded parameters.
- Exposes parameters, status text, decoded message/field documentation, and
  file statistics in the source configuration dialog.
- Exports parameters in the Mission Planner `NAME<TAB>VALUE` format.
- Publishes parameter, status-text, event, and combined event streams.
- Publishes a dataset-scope `PlotMarkers` set with:
  - colored ArduPilot flight-mode regions and labels;
  - EV event markers;
  - warning markers derived from MSG severity and `PreArm`/WARN text;
  - error markers from MSG and ERR records.
- The source dialog can enable/disable mode regions, EV, warnings, errors and
  info messages, and select Auto/Copter/Plane mode naming.

The PJ3 plugin showed a separate "APM Params" action after loading. PJ4's
DataSource API presents the source dialog before import, so this port keeps the
same data available in that dialog and also publishes values into the
datastore.

## Build

The target is built by default with the desktop app:

```powershell
.\build.bat --target DataLoadAPBinPlugin
```

The output is:

```text
build\pj4_plugins\<config>\data_load_apbin.dll
```

Disable it with `-DPJ_BUILD_DATALOAD_APBIN=OFF`.

The repository's Windows Conan graph is currently resolved for
`RelWithDebInfo`. A `Debug` plugin needs a separate CMake tree built from a
`build_type=Debug` Conan install, just like the rest of the application.

## Run

Point PJ4 at the plugin output directory:

```powershell
.\run.bat --plugin-dir build\pj4_plugins\RelWithDebInfo
```

Then open a `.BIN` DataFlash log. The `ArduPilot BIN` source handles the load
and its dialog provides display, parameter, message, status-text, and file-info
tabs.

After import, the Curve Editor footer contains a `Dataset markers` toggle for
the APM overlays. Changing the category checkboxes in the source dialog and
reloading the BIN regenerates the overlay set.

The dataset can also be right-clicked in **Datasets** and `Source dialog...`
opened after loading. This is the post-load APM Parameters entry point: inspect
the parameter/status/message tables, change display filters, then accept to
reload and apply the new marker selection.

Event annotations use short ticks at the chart top and up to three horizontal
label lanes. They no longer draw full-height colored lines across the data.
Mode regions use a low-opacity tint so curves remain readable.

## Test

```powershell
.\test.bat -R DataLoadAPBinParserTest
.\run.bat --validate-plugins build\pj4_plugins\RelWithDebInfo --expect-plugin data_load_apbin=1.3.0
```

After import, right-click a dataset in **Datasets** and choose **Parameters…**.
The file selector shows each loaded dataset's own logged values. Search filters
the table, while export writes the selected dataset's snapshot. The source
dialog is still available for import and alignment options.
