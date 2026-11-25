// SPDX-License-Identifier: MPL-2.0

#include "assistant_settings.h"

#include <QSettings>

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincred.h>
#endif

namespace aircraft_knowledge::ai {
namespace {

constexpr int kMinToolRounds = 1;
constexpr int kMaxToolRounds = 12;

#ifdef Q_OS_WIN
QString windowsErrorText(DWORD error) {
  wchar_t* buffer = nullptr;
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, error, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
  const QString text =
      length > 0 ? QString::fromWCharArray(buffer, static_cast<int>(length)).trimmed()
                 : QStringLiteral("Windows error %1").arg(error);
  if (buffer != nullptr) {
    LocalFree(buffer);
  }
  return text;
}
#endif

}  // namespace

QString AssistantSettingsStore::credentialTarget() {
  return QStringLiteral("PlotJuggler/AircraftKnowledge/DeepSeekApiKey/v1");
}

ApiSettings AssistantSettingsStore::loadApiSettings() {
  QSettings store(QStringLiteral("PlotJuggler"), QStringLiteral("AircraftKnowledge"));
  ApiSettings settings;
  const QUrl stored_url(store.value(QStringLiteral("assistant/base_url")).toString());
  if (stored_url.isValid() && !stored_url.isEmpty()) {
    settings.base_url = stored_url;
  }
  const QString model = store.value(QStringLiteral("assistant/model")).toString().trimmed();
  if (!model.isEmpty()) {
    settings.model = model;
  }
  const int timeout_ms =
      store.value(QStringLiteral("assistant/timeout_ms"), settings.timeout_ms).toInt();
  if (timeout_ms >= 5000 && timeout_ms <= 300000) {
    settings.timeout_ms = timeout_ms;
  }
  const int tool_rounds =
      store.value(
               QStringLiteral("assistant/max_tool_rounds"),
               settings.max_tool_rounds)
          .toInt();
  settings.max_tool_rounds =
      std::clamp(tool_rounds, kMinToolRounds, kMaxToolRounds);
  return settings;
}

void AssistantSettingsStore::saveApiSettings(const ApiSettings& settings) {
  QSettings store(QStringLiteral("PlotJuggler"), QStringLiteral("AircraftKnowledge"));
  const int tool_rounds =
      std::clamp(settings.max_tool_rounds, kMinToolRounds, kMaxToolRounds);
  store.setValue(QStringLiteral("assistant/base_url"), settings.base_url.toString());
  store.setValue(QStringLiteral("assistant/model"), settings.model);
  store.setValue(QStringLiteral("assistant/timeout_ms"), settings.timeout_ms);
  store.setValue(QStringLiteral("assistant/max_tool_rounds"), tool_rounds);
}

QString AssistantSettingsStore::loadApiKey(QString& error) {
  error.clear();
#ifdef Q_OS_WIN
  const QString target = credentialTarget();
  PCREDENTIALW credential = nullptr;
  if (!CredReadW(
          reinterpret_cast<LPCWSTR>(target.utf16()), CRED_TYPE_GENERIC, 0,
          &credential)) {
    const DWORD code = GetLastError();
    if (code != ERROR_NOT_FOUND) {
      error = QStringLiteral("读取 Windows 凭据管理器失败：%1")
                  .arg(windowsErrorText(code));
    }
    return {};
  }
  const QByteArray key(
      reinterpret_cast<const char*>(credential->CredentialBlob),
      static_cast<int>(credential->CredentialBlobSize));
  CredFree(credential);
  return QString::fromUtf8(key);
#else
  error = QStringLiteral("当前平台不支持 Windows 凭据管理器；Key 仅在本次运行内使用");
  return {};
#endif
}

bool AssistantSettingsStore::saveApiKey(
    const QString& api_key, bool remember_in_credential_manager,
    QString& error) {
  error.clear();
#ifdef Q_OS_WIN
  const QString target = credentialTarget();
  if (!remember_in_credential_manager || api_key.trimmed().isEmpty()) {
    if (!CredDeleteW(
            reinterpret_cast<LPCWSTR>(target.utf16()), CRED_TYPE_GENERIC, 0)) {
      const DWORD code = GetLastError();
      if (code != ERROR_NOT_FOUND) {
        error = QStringLiteral("删除 Windows 凭据失败：%1")
                    .arg(windowsErrorText(code));
        return false;
      }
    }
    return true;
  }

  QByteArray utf8 = api_key.trimmed().toUtf8();
  if (utf8.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE) {
    error = QStringLiteral("API Key 长度超过 Windows 凭据管理器限制");
    utf8.fill('\0');
    return false;
  }
  CREDENTIALW credential{};
  credential.Type = CRED_TYPE_GENERIC;
  credential.TargetName = const_cast<LPWSTR>(
      reinterpret_cast<LPCWSTR>(target.utf16()));
  credential.Comment = const_cast<LPWSTR>(
      reinterpret_cast<LPCWSTR>(L"DeepSeek API key for PlotJuggler aircraft knowledge assistant"));
  credential.CredentialBlobSize = static_cast<DWORD>(utf8.size());
  credential.CredentialBlob =
      reinterpret_cast<LPBYTE>(utf8.data());
  credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
  credential.UserName = const_cast<LPWSTR>(
      reinterpret_cast<LPCWSTR>(L"DeepSeek"));
  const BOOL written = CredWriteW(&credential, 0);
  const DWORD code = written ? ERROR_SUCCESS : GetLastError();
  SecureZeroMemory(utf8.data(), static_cast<SIZE_T>(utf8.size()));
  utf8.clear();
  if (!written) {
    error = QStringLiteral("写入 Windows 凭据管理器失败：%1")
                .arg(windowsErrorText(code));
    return false;
  }
  return true;
#else
  if (remember_in_credential_manager && !api_key.trimmed().isEmpty()) {
    error = QStringLiteral("当前平台不支持 Windows 凭据管理器；Key 仅在本次运行内使用");
    return false;
  }
  return true;
#endif
}

QString AssistantSettingsStore::credentialBackend() {
#ifdef Q_OS_WIN
  return QStringLiteral("Windows 凭据管理器");
#else
  return QStringLiteral("仅进程内存（当前平台无 Windows 凭据管理器）");
#endif
}

}  // namespace aircraft_knowledge::ai
