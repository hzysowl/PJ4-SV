// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include <QString>
#include <QVariant>
#include <QWidget>
#include <functional>
#include <pj_plugins/sdk/widget_data.hpp>
#include <string>

namespace PJ {

/// Host-side factory for the views a plugin panel embeds in one of its QFrames (WidgetData::setSceneView). The
/// dialog host links no scene library: it creates, feeds topics to and deletes an opaque QWidget the application
/// builds. The three lifecycle callbacks must be set (`operator bool`); every call is on the main thread, while
/// widget data is being applied.
struct EmbeddedViewHost {
  /// View-only state carried by the QFrame that embeds the scene. The property survives widget-data updates;
  /// embedders that do not recognize it may ignore it.
  static constexpr const char* kViewStateProperty = "_pj_embedded_view_state";
  using ViewState = std::function<void(QWidget* view, const QVariant& state)>;
  /// Builds a view of `kind` ("3d" / "2d") as a child of `parent` (the frame, which owns it). Null: this host
  /// cannot show that kind.
  std::function<QWidget*(const QString& kind, QWidget* parent)> create = {};
  /// Binds `topic` (resolved in the dataset named `dataset`, by name when empty) to `view`. False, with `error`
  /// filled, when it cannot be attached.
  std::function<bool(QWidget* view, const QString& topic, const QString& dataset, std::string* error)> attach = {};
  /// Undoes a successful attach; never called for a topic whose attach failed.
  std::function<void(QWidget* view, const QString& topic, const QString& dataset)> detach = {};
  /// Optional one-time setup after create() and before the first attach. The flight replay host uses it to select
  /// the aircraft-centred camera without making every embedded-view user depend on scene-specific configuration.
  std::function<void(QWidget* view)> configure = {};
  /// Optional: applies a changed state property without recreating the view or its bound topics.
  ViewState apply_state = {};

  explicit operator bool() const {
    return static_cast<bool>(create) && static_cast<bool>(attach) && static_cast<bool>(detach);
  }
};

/// A `scene_view` request of the frame `frame` that could not be honoured, returned by applyWidgetData for the
/// engine to deliver as a `scene_view_error` widget event once the whole update is applied.
struct EmbeddedViewFailure {
  std::string frame;
  SceneViewError error;
};

}  // namespace PJ
