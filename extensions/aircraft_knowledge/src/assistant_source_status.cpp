// SPDX-License-Identifier: MPL-2.0

#include "assistant_source_status.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace aircraft_knowledge::ai {

SourceValidity sourceValidity(
    const QString& project_root, const SourceRecord& source,
    QString& detail) {
  detail.clear();
  if (source.locator.isEmpty() || source.content_version.isEmpty()) {
    detail = QStringLiteral("来源没有可校验的位置或内容版本");
    return SourceValidity::kUnknown;
  }
  const QString relative = source.locator.section(u'#', 0, 0);
  const QFileInfo relative_info(relative);
  if (relative_info.isAbsolute() || relative.contains(QStringLiteral(".."))) {
    detail = QStringLiteral("来源位置不符合项目相对路径约束");
    return SourceValidity::kUnknown;
  }
  const QDir root(project_root);
  const QString absolute =
      QDir::cleanPath(root.absoluteFilePath(relative));
  const QString root_path = QDir::cleanPath(root.absolutePath());
  if (!absolute.startsWith(root_path + u'/')) {
    detail = QStringLiteral("来源位置越出项目目录");
    return SourceValidity::kUnknown;
  }
  QFile file(absolute);
  if (!file.open(QIODevice::ReadOnly)) {
    detail = QStringLiteral("来源文件已缺失");
    return SourceValidity::kExpired;
  }
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!hash.addData(&file)) {
    detail = QStringLiteral("无法读取来源内容");
    return SourceValidity::kUnknown;
  }
  const QString current =
      QString::fromLatin1(hash.result().toHex());
  if (current != source.content_version) {
    detail = QStringLiteral("来源内容已变化，旧回答引用已过期");
    return SourceValidity::kExpired;
  }
  detail = QStringLiteral("来源内容版本有效");
  return SourceValidity::kValid;
}

QString sourceValidityLabel(SourceValidity validity) {
  switch (validity) {
    case SourceValidity::kValid:
      return QStringLiteral("有效");
    case SourceValidity::kExpired:
      return QStringLiteral("已过期");
    case SourceValidity::kUnknown:
      return QStringLiteral("未知");
  }
  return QStringLiteral("未知");
}

}  // namespace aircraft_knowledge::ai
