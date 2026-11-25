#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QString>

#include "assistant_types.h"

namespace aircraft_knowledge::ai {

enum class SourceValidity {
  kValid,
  kExpired,
  kUnknown,
};

/// Rechecks a source against its recorded content version without granting the
/// renderer new file access: only project-relative locators written by the tool
/// router are accepted.
[[nodiscard]] SourceValidity sourceValidity(
    const QString& project_root, const SourceRecord& source,
    QString& detail);

[[nodiscard]] QString sourceValidityLabel(SourceValidity validity);

}  // namespace aircraft_knowledge::ai
