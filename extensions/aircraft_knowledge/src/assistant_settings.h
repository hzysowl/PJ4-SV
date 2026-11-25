#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QString>

#include "assistant_types.h"

namespace aircraft_knowledge::ai {

/// Non-secret settings use the user's application settings store. The API key
/// uses Windows Credential Manager and is never written into this store.
class AssistantSettingsStore {
 public:
  static ApiSettings loadApiSettings();
  static void saveApiSettings(const ApiSettings& settings);

  static QString loadApiKey(QString& error);
  static bool saveApiKey(
      const QString& api_key, bool remember_in_credential_manager,
      QString& error);
  static QString credentialBackend();

 private:
  static QString credentialTarget();
};

}  // namespace aircraft_knowledge::ai
