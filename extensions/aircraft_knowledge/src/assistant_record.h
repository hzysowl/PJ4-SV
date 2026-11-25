#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QString>

#include "assistant_types.h"

namespace aircraft_knowledge::ai {

/// Saves a user-confirmed assistant draft. New SmartTune outcomes produced
/// during the turn are first stored under analysis/<run_id>/, then the AI
/// record is committed atomically and linked from the owning aircraft only.
bool saveAssistantRecord(
    const AssistantDraftRecord& draft, QString& output_directory,
    QString& error);

[[nodiscard]] QString assistantRecordLinkMarkdown(
    const AssistantDraftRecord& draft);

}  // namespace aircraft_knowledge::ai
