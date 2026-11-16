// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#include "apm_parameter_metadata.h"

#include <QFile>
#include <QXmlStreamReader>
#include <utility>

namespace {

void appendOption(std::string& options, const QString& code, const QString& text) {
  if (!options.empty()) {
    options += "; ";
  }

  options += code.trimmed().toStdString();
  if (!text.trimmed().isEmpty()) {
    options += ": ";
    options += text.trimmed().toStdString();
  }
}

void loadMetadataFile(const QString& resource_name, APMParameterMetadataMap& metadata) {
  QFile file(resource_name);
  if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
    return;
  }

  QXmlStreamReader xml(&file);
  while (!xml.atEnd()) {
    xml.readNext();
    if (!xml.isStartElement() || xml.name() != QLatin1String("param")) {
      continue;
    }

    QString parameter_name = xml.attributes().value(QLatin1String("name")).toString();
    const int separator = parameter_name.indexOf(QLatin1Char(':'));
    if (separator >= 0) {
      parameter_name = parameter_name.mid(separator + 1);
    }
    parameter_name = parameter_name.trimmed();

    APMParameterMetadata parameter;
    parameter.human_name = xml.attributes().value(QLatin1String("humanName")).toString().trimmed().toStdString();
    parameter.description = xml.attributes().value(QLatin1String("documentation")).toString().trimmed().toStdString();

    while (!xml.atEnd()) {
      xml.readNext();
      if (xml.isEndElement() && xml.name() == QLatin1String("param")) {
        break;
      }
      if (!xml.isStartElement()) {
        continue;
      }

      if (xml.name() == QLatin1String("field")) {
        const QString field_name = xml.attributes().value(QLatin1String("name")).toString();
        const QString field_value = xml.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
        if (field_name == QLatin1String("Units")) {
          parameter.units = field_value.toStdString();
        } else if (field_name == QLatin1String("UnitText")) {
          if (!field_value.isEmpty()) {
            if (!parameter.units.empty()) {
              parameter.units += " (";
              parameter.units += field_value.toStdString();
              parameter.units += ")";
            } else {
              parameter.units = field_value.toStdString();
            }
          }
        } else if (field_name == QLatin1String("Range")) {
          parameter.range = field_value.toStdString();
        }
      } else if (xml.name() == QLatin1String("value")) {
        const QString code = xml.attributes().value(QLatin1String("code")).toString().trimmed();
        const QString text = xml.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
        appendOption(parameter.options, code, text);
        parameter.value_descriptions[code.toStdString()] = text.toStdString();
      }
    }

    if (!parameter_name.isEmpty() && metadata.find(parameter_name.toStdString()) == metadata.end()) {
      metadata.emplace(parameter_name.toStdString(), std::move(parameter));
    }
  }
}
}  // namespace

const APMParameterMetadataMap& getAPMParameterMetadata() {
  static const APMParameterMetadataMap metadata = [] {
    APMParameterMetadataMap result;

    // Keep Copter entries first for parameters shared by Copter and Plane.
    // Vehicle-specific entries from the second file are still added.
    loadMetadataFile(QStringLiteral(":/DataLoadAPBin/ParameterMetadata/Copter.xml"), result);
    loadMetadataFile(QStringLiteral(":/DataLoadAPBin/ParameterMetadata/Plane.xml"), result);
    return result;
  }();

  return metadata;
}
