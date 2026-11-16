#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QString>

#include "analysis_runner.h"

namespace aircraft_knowledge {

/// Human-readable Chinese report generated from the worker's actual JSON.
/// Parameter recommendations are intentionally omitted: this product only
/// records objective analysis indicators for later human review.
[[nodiscard]] QString analysisReportMarkdown(const AnalysisOutcome& outcome);

/// Markdown appended to the owning aircraft document after the user explicitly
/// saves an analysis. The link is relative to aircraft/<id>.md.
[[nodiscard]] QString analysisLinkMarkdown(const AnalysisOutcome& outcome);

/// Writes analysis/<run_id>/{request.json,result.json,report.md} atomically.
/// Existing run directories are never overwritten.
bool saveAnalysisArtifacts(
    const QString& project_root, const AnalysisOutcome& outcome, QString& output_directory,
    QString& error);

}  // namespace aircraft_knowledge
