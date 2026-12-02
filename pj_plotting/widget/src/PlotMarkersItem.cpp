// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#include "pj_plotting/PlotMarkersItem.h"

#include <qwt_plot.h>
#include <qwt_plot_legenditem.h>
#include <qwt_scale_map.h>

#include <QFontMetrics>
#include <QPainter>
#include <QPalette>
#include <QRectF>
#include <QWidget>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "pj_base/builtin/plot_markers_codec.hpp"
#include "pj_datastore/object_store.hpp"
#include "pj_plotting/MarkerPainter.h"
#include "pj_runtime/MarkerTopics.h"
#include "pj_runtime/SessionManager.h"
#include "pj_runtime/Time.h"

namespace PJ {

std::vector<MarkerTargetTopic> markerTargetTopics(
    const MarkerTarget& target, const std::vector<MarkerTopic>& dataset_topics,
    const std::vector<MarkerTopic>& shared_topics) {
  std::vector<MarkerTargetTopic> topics;
  if (target.marker.scope != MarkerScopeKind::kAll) {
    for (const ObjectTopicId id : markerTopicsOf(dataset_topics, target.marker)) {
      topics.push_back(MarkerTargetTopic{.id = id, .display_frame = false});
    }
  }
  for (const ObjectTopicId id : markerTopicsOf(shared_topics, target.marker)) {
    topics.push_back(MarkerTargetTopic{.id = id, .display_frame = true});
  }
  return topics;
}

PlotMarkersItem::PlotMarkersItem(SessionManager* session) : session_(session) {
  setZ(40.0);  // above curves (curves sit around z 20)
  setRenderHint(QwtPlotItem::RenderAntialiased, true);
}

void PlotMarkersItem::setTargetsProvider(std::function<std::vector<MarkerTarget>()> provider) {
  targets_provider_ = std::move(provider);
}

namespace {
constexpr qreal kNoteMargin = 8.0;
constexpr qreal kNotePadding = 6.0;
}  // namespace

bool PlotMarkersItem::setStatusNote(const QString& text) {
  if (status_note_ == text) {
    return false;
  }
  status_note_ = text;
  return true;
}

QRectF PlotMarkersItem::statusNoteRect(const QRectF& canvas_rect) const {
  if (status_note_.isEmpty() || plot() == nullptr) {
    return {};
  }
  const QFontMetricsF fm(plot()->canvas()->font());
  const QSizeF size(fm.horizontalAdvance(status_note_) + 2 * kNotePadding, fm.height() + kNotePadding);
  // The top-left corner, unless the legend is aligned there.
  const QwtPlotItemList legends = plot()->itemList(QwtPlotItem::Rtti_PlotLegend);
  const bool legend_top_left = std::ranges::any_of(legends, [](const QwtPlotItem* item) {
    const auto* legend = static_cast<const QwtPlotLegendItem*>(item);
    return legend->isVisible() && (legend->alignmentInCanvas() & Qt::AlignLeft) &&
           (legend->alignmentInCanvas() & Qt::AlignTop);
  });
  const qreal left =
      legend_top_left ? canvas_rect.right() - kNoteMargin - size.width() : canvas_rect.left() + kNoteMargin;
  return QRectF(QPointF(left, canvas_rect.top() + kNoteMargin), size);
}

void PlotMarkersItem::drawStatusNote(QPainter* painter, const QRectF& canvas_rect) const {
  const QRectF rect = statusNoteRect(canvas_rect);
  if (rect.isEmpty()) {
    return;
  }
  const QWidget* canvas = plot()->canvas();
  painter->save();
  painter->setFont(canvas->font());
  QColor background = canvas->palette().color(QPalette::Window);
  background.setAlpha(220);
  painter->setPen(canvas->palette().color(QPalette::Mid));
  painter->setBrush(background);
  painter->drawRoundedRect(rect, 3.0, 3.0);
  painter->setPen(canvas->palette().color(QPalette::WindowText));
  painter->drawText(rect, Qt::AlignCenter, status_note_);
  painter->restore();
}

void PlotMarkersItem::draw(
    QPainter* painter, const QwtScaleMap& xMap, const QwtScaleMap& yMap, const QRectF& canvasRect) const {
  drawMarkerSets(painter, xMap, yMap, canvasRect);
  drawStatusNote(painter, canvasRect);
}

void PlotMarkersItem::drawMarkerSets(
    QPainter* painter, const QwtScaleMap& xMap, const QwtScaleMap& yMap, const QRectF& canvasRect) const {
  if (session_ == nullptr || !targets_provider_) {
    return;
  }
  ObjectStore& store = session_->objectStore();
  const std::vector<MarkerTarget> targets = targets_provider_();
  const QFontMetrics fm(painter->font());  // constant for the whole paint; built once
  const int max_label_lanes = std::clamp(static_cast<int>((canvasRect.height() * 0.30) / (fm.height() + 12.0)), 1, 8);
  std::vector<std::vector<std::pair<double, double>>> label_intervals(static_cast<std::size_t>(max_label_lanes));
  // A display-frame family carries no dataset alignment: only the global origin.
  const DisplayOffset display_frame_offset{Duration{session_->globalTimeReference()}};
  std::set<std::uint32_t> drawn;  // topic ids already painted this pass
  // Each dataset's marker topics, scanned from the store once per paint however many
  // targets (one per curve) name it.
  std::map<DatasetId, std::vector<MarkerTopic>> scans;
  const auto scanOf = [&](DatasetId dataset) -> const std::vector<MarkerTopic>& {
    const auto found = scans.find(dataset);
    return found != scans.end() ? found->second
                                : scans.emplace(dataset, scanMarkerTopics(store, dataset)).first->second;
  };

  for (const MarkerTarget& target : targets) {
    const DisplayOffset dataset_offset = session_->displayOffset(target.dataset);
    for (const MarkerTargetTopic& topic :
         markerTargetTopics(target, scanOf(target.dataset), scanOf(kAllDatasetsMarkerDataset))) {
      if (!drawn.insert(topic.id.id).second) {
        continue;
      }
      drawTopic(
          painter, xMap, yMap, canvasRect, fm, store, topic.id, target.dataset,
          topic.display_frame ? display_frame_offset : dataset_offset, label_intervals, max_label_lanes);
    }
  }
}

void PlotMarkersItem::drawTopic(
    QPainter* painter, const QwtScaleMap& xMap, const QwtScaleMap& yMap, const QRectF& canvasRect,
    const QFontMetrics& fm, const ObjectStore& store, ObjectTopicId topic_id, DatasetId dataset, DisplayOffset offset,
    std::vector<std::vector<std::pair<double, double>>>& label_intervals, int max_label_lanes) const {
  // Read the latest set regardless of playback position (sentinel timestamp).
  const std::optional<ResolvedObjectEntry> entry = store.latestAt(topic_id, std::numeric_limits<Timestamp>::max());
  if (!entry) {
    return;
  }
  // Re-decode only when the producer republished (uid changed); otherwise reuse
  // the cached set. Avoids a full deserialize (+ string/vector allocs) per paint.
  CachedMarkers& slot = decode_cache_[topic_id.id];
  if (slot.uid != entry->sequential_uid.value) {
    const Expected<sdk::PlotMarkers> decoded =
        deserializePlotMarkers(entry->payload.bytes.data(), entry->payload.bytes.size());
    if (!decoded.has_value()) {
      return;
    }
    slot.markers = decoded.value();
    slot.uid = entry->sequential_uid.value;
  }
  // Marker times are payload-embedded, so a time-shifted dataset merge moves the
  // entry but not the bytes; the entry records the delta instead. Apply it here
  // (per paint, NOT baked into the decode cache — the shift can change while the
  // payload uid does not) so markers land on the merged clock like their curves.
  const Timestamp stamp_shift = entry->payload_stamp_shift;
  const QWidget* canvas = plot() != nullptr ? plot()->canvas() : nullptr;
  QColor label_background = canvas != nullptr ? canvas->palette().color(QPalette::Window) : QColor(32, 32, 32);
  const QColor label_text = canvas != nullptr ? canvas->palette().color(QPalette::WindowText) : QColor(Qt::white);
  label_background.setAlpha(228);
  for (const sdk::PlotMarker& m : slot.markers.markers) {
    const auto event_key = std::ranges::find_if(
        m.metadata, [](const sdk::MarkerProperty& property) { return property.key == "event_key"; });
    if (event_key != m.metadata.end() && !session_->isMarkerLabelVisible(dataset, event_key->value)) {
      continue;
    }
    const double x0 = rawToDisplaySeconds(m.t_start + stamp_shift, offset).value;
    int label_lane = 0;
    std::string_view drawn_label = m.label;
    if (m.kind == sdk::MarkerKind::kEvent && !m.has_value && !m.label.empty()) {
      const double x = xMap.transform(x0);
      const QString label = QString::fromUtf8(m.label.data(), static_cast<qsizetype>(m.label.size()));
      const double width = fm.horizontalAdvance(label) + 12.0;
      double left = x + 5.0;
      if (left + width > canvasRect.right() - 4.0) {
        left = x - width - 5.0;
      }
      const double min_left = canvasRect.left() + 4.0;
      const double max_left = std::max(min_left, canvasRect.right() - width - 4.0);
      left = std::clamp(left, min_left, max_left);
      const double right = left + width;
      bool placed = false;
      for (int lane = 0; lane < max_label_lanes; ++lane) {
        const bool overlaps =
            std::ranges::any_of(label_intervals[static_cast<std::size_t>(lane)], [left, right](const auto& interval) {
              return left < interval.second + 6.0 && right > interval.first - 6.0;
            });
        if (!overlaps) {
          label_lane = lane;
          label_intervals[static_cast<std::size_t>(lane)].emplace_back(left, right);
          placed = true;
          break;
        }
      }
      if (!placed) {
        drawn_label = {};
      }
    }
    paintMarker(
        painter, xMap, yMap, canvasRect, fm,
        MarkerPaintData{
            .kind = m.kind,
            .x0 = x0,
            .x1 = rawToDisplaySeconds(m.t_end + stamp_shift, offset).value,
            .y0 = m.value_low,
            .y1 = m.value_high,
            .has_value = m.has_value,
            .color = markerSeverityColor(m.severity, m.color),
            .label = drawn_label,
            .label_background = m.kind == sdk::MarkerKind::kEvent && !m.has_value ? label_background : QColor{},
            .label_text_color = m.kind == sdk::MarkerKind::kEvent && !m.has_value ? label_text : QColor{},
            .label_lane = label_lane,
            .full_height_line = event_key != m.metadata.end(),
        });
  }
}

}  // namespace PJ
