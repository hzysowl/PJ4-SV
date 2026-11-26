// Copyright 2026 Davide Faconti
// SPDX-License-Identifier: MPL-2.0

#include "ui/DatasetInfoDialog.h"

#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QTabWidget>
#include <QTableWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <algorithm>

#include "pj_runtime/CatalogModel.h"
#include "ui_DatasetInfoDialog.h"
using namespace Qt::StringLiterals;

namespace PJ {

namespace {

QString scalarText(const QJsonValue& value) {
  switch (value.type()) {
    case QJsonValue::Bool:
      return value.toBool() ? u"true"_s : u"false"_s;
    case QJsonValue::Double: {
      // Through QVariant, which keeps Qt's qint64 for integral values: toDouble() would round nanosecond
      // timestamps past 2^53.
      const QVariant variant = value.toVariant();
      if (variant.typeId() == QMetaType::LongLong || variant.typeId() == QMetaType::ULongLong ||
          variant.typeId() == QMetaType::Int) {
        return variant.toString();
      }
      return QString::number(value.toDouble());
    }
    case QJsonValue::String:
      return value.toString();
    case QJsonValue::Null:
      return u"null"_s;
    default:
      return {};
  }
}

// Objects and arrays become expandable nodes, scalars leaves; keys are shown verbatim.
void addJsonChildren(QTreeWidgetItem* parent, const QJsonValue& value) {
  if (value.isObject()) {
    const QJsonObject object = value.toObject();
    for (auto it = object.begin(); it != object.end(); ++it) {
      auto* row = new QTreeWidgetItem(parent);
      row->setText(0, it.key());
      if (it.value().isObject() || it.value().isArray()) {
        addJsonChildren(row, it.value());
      } else {
        row->setText(1, scalarText(it.value()));
      }
    }
    return;
  }
  if (value.isArray()) {
    const QJsonArray array = value.toArray();
    for (qsizetype i = 0; i < array.size(); ++i) {
      auto* row = new QTreeWidgetItem(parent);
      row->setText(0, u"[%1]"_s.arg(i));
      if (array[i].isObject() || array[i].isArray()) {
        addJsonChildren(row, array[i]);
      } else {
        row->setText(1, scalarText(array[i]));
      }
    }
  }
}

QTreeWidgetItem* addRow(QTreeWidget* tree, const QString& key, const QString& value) {
  auto* row = new QTreeWidgetItem(tree);
  row->setText(0, key);
  row->setText(1, value);
  return row;
}

// The raw text stands in when `json` does not parse.
void addJsonSection(QTreeWidget* tree, const QString& title, const QString& json) {
  auto* section = new QTreeWidgetItem(tree);
  section->setText(0, title);
  QJsonParseError parse_error{};
  const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8(), &parse_error);
  if (parse_error.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray())) {
    addJsonChildren(section, doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(doc.array()));
  } else {
    section->setText(1, json);
  }
}

}  // namespace

DatasetInfoDialog::DatasetInfoDialog(
    const QString& dataset_name, const QString& source_path, const SourceRecord* record,
    const DatasetMetadata* metadata, QWidget* parent)
    : Dialog(parent), ui_(new Ui::DatasetInfoDialog) {
  setDialogTitle(tr("Dataset Info"));
  setAttribute(Qt::WA_DeleteOnClose, true);
  setMinimumSize(560, 420);

  auto* body = new QWidget;
  ui_->setupUi(body);
  contentLayout()->addWidget(body);

  QTreeWidget* tree = ui_->treeInfo;
  addRow(tree, tr("Name"), dataset_name);
  addRow(tree, tr("File"), source_path.isEmpty() ? u"—"_s : source_path);

  if (record != nullptr && !record->provider_id.isEmpty()) {
    auto* provenance = new QTreeWidgetItem(tree);
    provenance->setText(0, tr("Provenance"));
    auto add_child = [&](const QString& key, const QString& value) {
      auto* row = new QTreeWidgetItem(provenance);
      row->setText(0, key);
      row->setText(1, value);
      return row;
    };
    add_child(tr("Provider"), record->provider_id);
    add_child(tr("Identity"), record->source_identity);

    QJsonParseError parse_error{};
    const QJsonDocument doc = QJsonDocument::fromJson(record->descriptor_json.toUtf8(), &parse_error);
    if (parse_error.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray())) {
      auto* descriptor = new QTreeWidgetItem(provenance);
      descriptor->setText(0, tr("Descriptor"));
      addJsonChildren(descriptor, doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(doc.array()));
    } else if (!record->descriptor_json.isEmpty()) {
      // An unparseable descriptor is still provenance.
      add_child(tr("Descriptor"), record->descriptor_json);
    }
  }

  if (metadata != nullptr && !metadata->json.isEmpty()) {
    const QString title =
        metadata->plugin_id.isEmpty() ? tr("Loader metadata") : tr("Loader metadata (%1)").arg(metadata->plugin_id);
    const auto parsed = QJsonDocument::fromJson(metadata->json.toUtf8());
    if (parsed.isObject() && parsed.object().value("parameter_snapshot"_L1).isObject()) {
      QJsonObject facts = parsed.object();
      facts.remove("parameter_snapshot"_L1);
      addJsonSection(tree, title, QString::fromUtf8(QJsonDocument(facts).toJson(QJsonDocument::Compact)));
    } else {
      addJsonSection(tree, title, metadata->json);
    }
  }

  tree->expandAll();
  tree->resizeColumnToContents(0);

  if (parent != nullptr) {
    const QPoint centre = parent->mapToGlobal(parent->rect().center());
    move(centre.x() - width() / 2, centre.y() - height() / 2);
  }
}

void DatasetInfoDialog::setParameterDatasets(
    const CatalogModel& catalog, const SessionManager& manager, DatasetId selected) {
  QList<ParameterDataset> datasets;
  for (const auto& [id, dataset_name] : catalog.datasets()) {
    if (const auto* metadata = manager.datasetMetadata(id)) {
      datasets.append({id, dataset_name, manager.datasetSourcePath(id), metadata->json});
    }
  }
  setParameterDatasets(std::move(datasets), selected);
}

void DatasetInfoDialog::setParameterDatasets(QList<ParameterDataset> datasets, DatasetId selected) {
  struct Snapshot {
    QString label;
    QString path;
    QJsonObject rows;
    qint64 reported;
  };
  QList<Snapshot> snapshots;
  int selected_index = -1;
  for (const auto& dataset : datasets) {
    const auto metadata = QJsonDocument::fromJson(dataset.metadata_json.toUtf8()).object();
    const auto rows = metadata.value("parameter_snapshot"_L1).toObject();
    if (rows.isEmpty()) {
      continue;
    }
    if (dataset.id == selected) {
      selected_index = static_cast<int>(snapshots.size());
    }
    snapshots.append(
        {tr("%1 (dataset #%2)").arg(dataset.name).arg(dataset.id), dataset.path, rows,
         metadata.value("parameters"_L1).toInteger(rows.size())});
  }
  if (snapshots.isEmpty()) {
    return;
  }

  auto* tabs = new QTabWidget;
  ui_->verticalLayout->removeWidget(ui_->treeInfo);
  tabs->addTab(ui_->treeInfo, tr("Info"));
  auto* page = new QWidget;
  auto* layout = new QVBoxLayout(page);
  auto* files = new QComboBox;
  files->setObjectName("parameterDatasetPicker"_L1);
  files->setAccessibleName(tr("Parameter source dataset"));
  for (const auto& snapshot : snapshots) {
    files->addItem(snapshot.label);
  }
  auto* path = new QLabel;
  path->setTextFormat(Qt::PlainText);
  path->setTextInteractionFlags(Qt::TextSelectableByMouse);
  path->setWordWrap(true);
  auto* filter = new QLineEdit;
  filter->setPlaceholderText(tr("Filter by parameter name, value, or unit"));
  filter->setClearButtonEnabled(true);
  auto* table = new QTableWidget(0, 4);
  table->setObjectName("datasetParameterTable"_L1);
  table->setHorizontalHeaderLabels({tr("Name"), tr("Value"), tr("Default"), tr("Unit")});
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table->setSelectionBehavior(QAbstractItemView::SelectRows);
  table->setAlternatingRowColors(true);
  table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  auto* count = new QLabel;
  auto* export_button = new QPushButton(tr("Export parameters…"));
  layout->addWidget(files);
  layout->addWidget(path);
  layout->addWidget(filter);
  layout->addWidget(table);
  layout->addWidget(count);
  layout->addWidget(export_button);
  tabs->addTab(page, tr("Parameters"));
  ui_->verticalLayout->addWidget(tabs);

  const auto refresh = [files, path, filter, table, count, snapshots]() {
    if (files->currentIndex() < 0) {
      return;
    }
    const auto& snapshot = snapshots.at(files->currentIndex());
    path->setText(snapshot.path);
    table->setSortingEnabled(false);
    table->setRowCount(0);
    const QString query = filter->text().trimmed();
    for (auto it = snapshot.rows.begin(); it != snapshot.rows.end(); ++it) {
      const auto cells = it.value().toArray();
      const auto value = cells.isEmpty() ? it.value() : cells.at(0);
      const QString value_text = value.isDouble() ? QString::number(value.toDouble(), 'g', 12) : scalarText(value);
      const QString unit = cells.size() > 2 ? cells.at(2).toString() : QString();
      if (!(it.key() + u' ' + value_text + u' ' + unit).contains(query, Qt::CaseInsensitive)) {
        continue;
      }
      const int row = table->rowCount();
      table->insertRow(row);
      table->setItem(row, 0, new QTableWidgetItem(it.key()));
      table->setItem(row, 1, new QTableWidgetItem(value_text));
      table->setItem(
          row, 2,
          new QTableWidgetItem(
              cells.size() > 1 && cells.at(1).isDouble() ? QString::number(cells.at(1).toDouble(), 'g', 12)
                                                         : QString()));
      table->setItem(row, 3, new QTableWidgetItem(unit));
    }
    table->setSortingEnabled(true);
    QString summary = tr("%1 of %2 parameters shown").arg(table->rowCount()).arg(snapshot.rows.size());
    if (snapshot.reported > snapshot.rows.size()) {
      summary += tr(" (%1 in file; use the import dialog for the complete list)").arg(snapshot.reported);
    }
    count->setText(summary);
  };
  connect(files, &QComboBox::currentIndexChanged, this, refresh);
  connect(filter, &QLineEdit::textChanged, this, refresh);
  connect(export_button, &QPushButton::clicked, this, [this, files, snapshots]() {
    const auto& snapshot = snapshots.at(files->currentIndex());
    const auto target = QFileDialog::getSaveFileName(
        this, tr("Export parameters"), QFileInfo(snapshot.path).completeBaseName() + u".param"_s,
        tr("Parameter files (*.param);;All files (*)"));
    if (target.isEmpty()) {
      return;
    }
    QSaveFile file(target);
    QByteArray bytes;
    for (auto it = snapshot.rows.begin(); it != snapshot.rows.end(); ++it) {
      const auto cells = it.value().toArray();
      const auto value = cells.isEmpty() ? it.value() : cells.at(0);
      bytes += it.key().toUtf8() + '\t' + QByteArray::number(value.toDouble(), 'g', 12) + '\n';
    }
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
      QMessageBox::warning(this, tr("Export parameters"), file.errorString());
    }
  });
  files->setCurrentIndex(std::max(0, selected_index));
  refresh();
  if (selected_index >= 0) {
    tabs->setCurrentWidget(page);
  }
}

DatasetInfoDialog::~DatasetInfoDialog() {
  delete ui_;
}

}  // namespace PJ
