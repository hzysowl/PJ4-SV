// SPDX-License-Identifier: MPL-2.0

#include "aircraft_knowledge_widget.h"

#include <QAbstractItemView>
#include <QCloseEvent>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QMessageBox>
#include <QSaveFile>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTableWidgetItem>
#include <QTextCursor>

#include "issue_dialog.h"
#include "log_dialog.h"
#include "ui_aircraft_knowledge_widget.h"
#include "analysis_record.h"

namespace aircraft_knowledge {
namespace {

constexpr auto kUnknown = "待补充";

QString projectFile(const QString& root) {
  return QDir(root).filePath(QStringLiteral("project.json"));
}

bool isInsideApplicationDirectory(const QString& path) {
  const QString app = QDir(QCoreApplication::applicationDirPath()).canonicalPath();
  const QString candidate = QFileInfo(path).canonicalFilePath();
  if (app.isEmpty() || candidate.isEmpty()) {
    return false;
  }
  const QString prefix = app.endsWith(u'/') ? app : app + u'/';
  return candidate == app || candidate.startsWith(prefix, Qt::CaseSensitive);
}

QString uniqueDemoDirectory(const QString& preferred) {
  if (!QFileInfo::exists(preferred)) {
    return preferred;
  }
  if (QFileInfo::exists(projectFile(preferred))) {
    return preferred;
  }
  for (int index = 2; index < 1000; ++index) {
    const QString candidate = preferred + QStringLiteral(" (%1)").arg(index);
    if (!QFileInfo::exists(candidate)) {
      return candidate;
    }
  }
  return preferred + QStringLiteral(" (new)");
}

}  // namespace

AircraftKnowledgeWidget::AircraftKnowledgeWidget(QWidget* parent)
    : QWidget(parent), ui_(std::make_unique<Ui::AircraftKnowledgeWidget>()) {
  setObjectName(QStringLiteral("AircraftKnowledgeWidget"));
  ui_->setupUi(this);
  ui_->mainSplitter->setStretchFactor(0, 0);
  ui_->mainSplitter->setStretchFactor(1, 1);
  ui_->mainSplitter->setSizes({280, 980});
  ui_->logTable->setColumnCount(5);
  ui_->logTable->setHorizontalHeaderLabels(
      {tr("名称"), tr("类型"), tr("时间区间"), tr("备注"), tr("位置")});
  ui_->logTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  ui_->logTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  ui_->logTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  ui_->logTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
  ui_->logTable->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);

  analysis_runner_ = std::make_unique<AnalysisRunner>(this);
  recovery_timer_.setSingleShot(true);
  recovery_timer_.setInterval(1500);
  connect(&recovery_timer_, &QTimer::timeout, this, &AircraftKnowledgeWidget::flushRecoveryDraft);
  connectUi();
  clearEditor(tr("请新建或打开一个项目。"));
  updateActions();
}

AircraftKnowledgeWidget::~AircraftKnowledgeWidget() {
  flushRecoveryDraft();
}

void AircraftKnowledgeWidget::connectUi() {
  connect(ui_->newProjectButton, &QPushButton::clicked, this, &AircraftKnowledgeWidget::createProject);
  connect(ui_->openProjectButton, &QPushButton::clicked, this, &AircraftKnowledgeWidget::openProject);
  connect(ui_->demoProjectButton, &QPushButton::clicked, this, &AircraftKnowledgeWidget::openDemoProject);
  connect(ui_->newAircraftButton, &QPushButton::clicked, this, &AircraftKnowledgeWidget::createAircraft);
  connect(ui_->saveButton, &QPushButton::clicked, this, [this]() { (void)saveCurrent(true); });
  connect(ui_->addIssueButton, &QPushButton::clicked, this, &AircraftKnowledgeWidget::addIssue);
  connect(ui_->addLogButton, &QPushButton::clicked, this, &AircraftKnowledgeWidget::addLog);
  connect(ui_->relinkLogButton, &QPushButton::clicked, this, &AircraftKnowledgeWidget::relinkSelectedLog);
  connect(ui_->removeLogButton, &QPushButton::clicked, this, &AircraftKnowledgeWidget::removeSelectedLog);
  connect(ui_->qualityAnalysisButton, &QPushButton::clicked, this, [this]() {
    startAnalysis(AnalysisAction::kQuality);
  });
  connect(ui_->fftAnalysisButton, &QPushButton::clicked, this, [this]() {
    startAnalysis(AnalysisAction::kFft);
  });
  connect(ui_->cancelAnalysisButton, &QPushButton::clicked, this, &AircraftKnowledgeWidget::cancelAnalysis);
  connect(ui_->saveAnalysisButton, &QPushButton::clicked, this, [this]() { (void)saveAnalysisResult(); });
  connect(
      analysis_runner_.get(), &AnalysisRunner::stateChanged, this,
      [this](const QString& state) { ui_->analysisStateLabel->setText(state); });
  connect(
      analysis_runner_.get(), &AnalysisRunner::finished, this,
      [this](AnalysisOutcome outcome) { onAnalysisFinished(outcome); });
  connect(ui_->searchEdit, &QLineEdit::textChanged, this, &AircraftKnowledgeWidget::filterAircraft);
  connect(ui_->aircraftList, &QListWidget::itemSelectionChanged, this, [this]() {
    if (switching_aircraft_) {
      return;
    }
    switching_aircraft_ = true;
    const int selected_row = ui_->aircraftList->currentRow();
    if (!loadCurrentAircraft(selected_row)) {
      const QSignalBlocker blocker(ui_->aircraftList);
      const int previous_row = currentRow();
      ui_->aircraftList->setCurrentRow(previous_row);
    }
    switching_aircraft_ = false;
  });
  connect(ui_->markdownEditor, &QPlainTextEdit::textChanged, this, [this]() {
    if (switching_aircraft_) {
      return;
    }
    dirty_ = true;
    updatePreview();
    updateActions();
    updateStatus(tr("有未保存修改；正在维护恢复草稿。"));
    scheduleRecoverySave();
  });
  connect(ui_->contentTabs, &QTabWidget::currentChanged, this, [this](int index) {
    if (ui_->contentTabs->widget(index) == ui_->previewTab) {
      updatePreview();
    }
    if (ui_->contentTabs->widget(index) == ui_->logsTab) {
      updateLogTable();
    }
  });
  connect(ui_->logTable, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
    relinkSelectedLog();
  });
  connect(ui_->logTable, &QTableWidget::itemSelectionChanged, this, [this]() {
    updateActions();
    updateAnalysisState();
  });

  auto* save_shortcut = new QShortcut(QKeySequence::Save, this);
  connect(save_shortcut, &QShortcut::activated, this, [this]() { (void)saveCurrent(true); });
}

QJsonObject AircraftKnowledgeWidget::stateJson() const {
  QJsonObject state;
  if (project_) {
    state.insert(QStringLiteral("project_path"), project_->root_path);
  }
  if (const AircraftRecord* aircraft = currentAircraft(); aircraft != nullptr) {
    state.insert(QStringLiteral("aircraft_id"), aircraft->id);
  }
  state.insert(QStringLiteral("tab_index"), ui_->contentTabs->currentIndex());
  return state;
}

bool AircraftKnowledgeWidget::restoreState(const QJsonObject& state, QString& error) {
  const QString project_path = state.value(QStringLiteral("project_path")).toString();
  const QString aircraft_id = state.value(QStringLiteral("aircraft_id")).toString();
  const int tab_index = state.value(QStringLiteral("tab_index")).toInt(0);

  if (!project_path.isEmpty()) {
    if (!project_ || QFileInfo(project_->root_path).absoluteFilePath() !=
                         QFileInfo(project_path).absoluteFilePath()) {
      ProjectLoadResult loaded = ProjectStore::loadProject(project_path);
      if (!loaded.project) {
        error = loaded.error;
        updateStatus(tr("无法恢复布局中的项目：%1").arg(loaded.error));
        return true;
      }
      setProject(std::move(loaded.project), aircraft_id);
    } else if (!aircraft_id.isEmpty()) {
      for (int index = 0; index < project_->aircraft.size(); ++index) {
        if (project_->aircraft[index].id == aircraft_id) {
          switching_aircraft_ = true;
          ui_->aircraftList->setCurrentRow(index);
          (void)loadCurrentAircraft(index, true);
          switching_aircraft_ = false;
          break;
        }
      }
    }
  }
  if (tab_index >= 0 && tab_index < ui_->contentTabs->count()) {
    ui_->contentTabs->setCurrentIndex(tab_index);
  }
  return true;
}

void AircraftKnowledgeWidget::flushRecoveryDraft() {
  if (!dirty_ || !project_) {
    return;
  }
  const AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr) {
    return;
  }
  QString error;
  if (!ProjectStore::saveRecoveryDraft(
          project_->root_path, *aircraft, ui_->markdownEditor->toPlainText(), error)) {
    updateStatus(tr("恢复草稿写入失败：%1").arg(error));
  }
}

void AircraftKnowledgeWidget::scheduleRecoverySave() {
  recovery_timer_.start();
}

void AircraftKnowledgeWidget::closeEvent(QCloseEvent* event) {
  if (maybeSaveCurrent()) {
    event->accept();
  } else {
    event->ignore();
  }
}

bool AircraftKnowledgeWidget::maybeSaveCurrent() {
  if (!dirty_) {
    return true;
  }
  QMessageBox box(QMessageBox::Warning, tr("未保存的飞机档案"),
                  tr("当前飞机的 Markdown 内容尚未保存。"), QMessageBox::NoButton, this);
  QPushButton* save = box.addButton(tr("保存"), QMessageBox::AcceptRole);
  box.addButton(tr("放弃修改"), QMessageBox::DestructiveRole);
  QPushButton* cancel = box.addButton(tr("取消"), QMessageBox::RejectRole);
  box.setDefaultButton(save);
  box.exec();
  if (box.clickedButton() == cancel || box.clickedButton() == nullptr) {
    return false;
  }
  if (box.clickedButton() == save) {
    return saveCurrent(true);
  }

  const AircraftRecord* aircraft = currentAircraft();
  if (aircraft != nullptr && project_) {
    (void)ProjectStore::clearRecoveryDraft(project_->root_path, *aircraft);
  }
  dirty_ = false;
  recovery_timer_.stop();
  updateActions();
  return true;
}

bool AircraftKnowledgeWidget::saveCurrent(bool notify_success) {
  if (!project_) {
    return false;
  }
  const AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr) {
    return false;
  }
  QString error;
  if (!ProjectStore::saveAircraftDocument(
          *project_, *aircraft, ui_->markdownEditor->toPlainText(), error)) {
    // Keep dirty_ and the recovery draft: a failed save must not discard edits.
    QMessageBox::critical(this, tr("保存失败"), error);
    updateStatus(tr("保存失败，编辑内容仍保留在编辑器和恢复草稿中。"));
    return false;
  }
  source_text_ = ui_->markdownEditor->toPlainText();
  dirty_ = false;
  recovery_timer_.stop();
  (void)ProjectStore::clearRecoveryDraft(project_->root_path, *aircraft);
  updateStatus(notify_success ? tr("已保存：%1").arg(aircraft->name) : tr("已保存。"));
  updateActions();
  return true;
}

bool AircraftKnowledgeWidget::loadCurrentAircraft(int row, bool force) {
  if (!project_) {
    clearEditor(tr("请新建或打开一个项目。"));
    return false;
  }
  if (row < 0 || row >= ui_->aircraftList->count()) {
    current_aircraft_ = -1;
    clearEditor(tr("请选择或新建飞机。"));
    updateActions();
    return true;
  }

  const QString id = ui_->aircraftList->item(row)->data(Qt::UserRole).toString();
  int project_index = -1;
  for (int index = 0; index < project_->aircraft.size(); ++index) {
    if (project_->aircraft[index].id == id) {
      project_index = index;
      break;
    }
  }
  if (project_index < 0) {
    updateStatus(tr("飞机列表与 project.json 不一致。"));
    return false;
  }
  if (project_index == current_aircraft_ && !force) {
    return true;
  }
  if (!force && !maybeSaveCurrent()) {
    return false;
  }

  const AircraftRecord& aircraft = project_->aircraft[project_index];
  QString document;
  QString error;
  if (!ProjectStore::loadAircraftDocument(*project_, aircraft, document, error)) {
    QMessageBox::critical(this, tr("打开飞机档案失败"), error);
    return false;
  }

  QString text = document;
  if (const std::optional<QString> recovery =
          ProjectStore::loadRecoveryDraft(project_->root_path, aircraft);
      recovery && *recovery != document) {
    QMessageBox box(QMessageBox::Question, tr("发现未保存内容"),
                    tr("检测到“%1”的异常退出恢复草稿。是否恢复该内容？").arg(aircraft.name),
                    QMessageBox::NoButton, this);
    QPushButton* restore = box.addButton(tr("恢复"), QMessageBox::AcceptRole);
    box.addButton(tr("使用磁盘版本"), QMessageBox::DestructiveRole);
    QPushButton* cancel = box.addButton(tr("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(restore);
    box.exec();
    if (box.clickedButton() == cancel || box.clickedButton() == nullptr) {
      return false;
    }
    if (box.clickedButton() == restore) {
      text = *recovery;
    } else {
      (void)ProjectStore::clearRecoveryDraft(project_->root_path, aircraft);
    }
  } else if (recovery) {
    (void)ProjectStore::clearRecoveryDraft(project_->root_path, aircraft);
  }

  {
    const QSignalBlocker blocker(ui_->markdownEditor);
    ui_->markdownEditor->setPlainText(text);
  }
  current_aircraft_ = project_index;
  source_text_ = document;
  dirty_ = text != document;
  ui_->aircraftTitleLabel->setText(aircraft.name);
  updatePreview();
  updateLogTable();
  updateActions();
  updateStatus(
      dirty_ ? tr("已恢复未保存内容，请确认后保存。")
             : tr("已打开：%1").arg(aircraft.name));
  if (dirty_) {
    scheduleRecoverySave();
  }
  return true;
}

void AircraftKnowledgeWidget::createProject() {
  if (!maybeSaveCurrent()) {
    return;
  }
  const QString root = QFileDialog::getExistingDirectory(
      this, tr("选择用于保存新项目的文件夹"),
      QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
  if (root.isEmpty()) {
    return;
  }
  if (isInsideApplicationDirectory(root)) {
    QMessageBox::warning(this, tr("不能使用安装目录"), tr("请选择文档目录或其他用户可写目录。"));
    return;
  }

  bool accepted = false;
  const QString default_name = QFileInfo(root).fileName();
  const QString name = QInputDialog::getText(
      this, tr("新建项目"), tr("项目名称："), QLineEdit::Normal, default_name, &accepted);
  if (!accepted) {
    return;
  }

  Project project;
  QString error;
  if (!ProjectStore::createProject(root, name, project, error)) {
    QMessageBox::critical(this, tr("新建项目失败"), error);
    return;
  }
  setProject(project);
  updateStatus(tr("项目已创建：%1").arg(root));
}

void AircraftKnowledgeWidget::openProject() {
  if (!maybeSaveCurrent()) {
    return;
  }
  const QString root = QFileDialog::getExistingDirectory(
      this, tr("打开项目文件夹"),
      QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
  if (root.isEmpty()) {
    return;
  }
  if (isInsideApplicationDirectory(root)) {
    QMessageBox::warning(
        this, tr("不能使用安装目录"),
        tr("飞机档案不能写入 PlotJuggler 安装目录，请将项目移动到文档目录后重试。"));
    return;
  }

  ProjectLoadResult loaded = ProjectStore::loadProject(root);
  if (!loaded.project) {
    QMessageBox::critical(this, tr("打开项目失败"), loaded.error);
    return;
  }
  setProject(std::move(loaded.project));
  updateStatus(tr("已打开项目：%1").arg(root));
}

void AircraftKnowledgeWidget::openDemoProject() {
  if (!maybeSaveCurrent()) {
    return;
  }
  const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
  if (documents.isEmpty()) {
    QMessageBox::critical(this, tr("无法创建演示项目"), tr("系统没有返回可写的文档目录。"));
    return;
  }
  const QString preferred = QDir(documents).filePath(tr("飞机产品知识库/演示项目"));
  const QString destination = uniqueDemoDirectory(preferred);

  if (!QFileInfo::exists(projectFile(destination))) {
    QString error;
    if (!copyEmbeddedDemoProject(destination, error)) {
      QMessageBox::critical(this, tr("创建演示项目失败"), error);
      return;
    }
  }

  ProjectLoadResult loaded = ProjectStore::loadProject(destination);
  if (!loaded.project) {
    QMessageBox::critical(this, tr("打开演示项目失败"), loaded.error);
    return;
  }
  setProject(std::move(loaded.project));
  updateStatus(tr("演示项目位于：%1。该副本可直接编辑。").arg(destination));
}

bool AircraftKnowledgeWidget::copyEmbeddedDemoProject(const QString& destination, QString& error) const {
  static constexpr const char* kFiles[] = {
      ":/aircraft_knowledge/examples/demo-project/project.json",
      ":/aircraft_knowledge/examples/demo-project/aircraft/demo-dart-01.md",
      ":/aircraft_knowledge/examples/demo-project/aircraft/demo-trainer-02.md",
      ":/aircraft_knowledge/examples/demo-project/logs/demo-flight.csv",
  };
  for (const char* resource : kFiles) {
    QFile source(QString::fromLatin1(resource));
    if (!source.open(QIODevice::ReadOnly)) {
      error = tr("安装包缺少演示资源：%1").arg(QString::fromLatin1(resource));
      return false;
    }
    const QString relative =
        QString::fromLatin1(resource).section(QStringLiteral("/demo-project/"), 1, 1);
    const QString target = QDir(destination).filePath(relative);
    if (!QDir().mkpath(QFileInfo(target).absolutePath())) {
      error = tr("无法创建演示目录：%1").arg(QFileInfo(target).absolutePath());
      return false;
    }
    QSaveFile output(target);
    if (!output.open(QIODevice::WriteOnly) || output.write(source.readAll()) < 0 || !output.commit()) {
      error = tr("无法复制演示资源：%1\n%2").arg(target, output.errorString());
      return false;
    }
  }
  return true;
}

void AircraftKnowledgeWidget::createAircraft() {
  if (!project_) {
    QMessageBox::information(this, tr("尚未打开项目"), tr("请先新建或打开项目。"));
    return;
  }
  bool accepted = false;
  const QString name =
      QInputDialog::getText(this, tr("新建飞机"), tr("飞机名称："), QLineEdit::Normal, {}, &accepted)
          .trimmed();
  if (!accepted) {
    return;
  }
  AircraftRecord aircraft;
  QString error;
  if (!ProjectStore::createAircraft(*project_, project_->root_path, name, aircraft, error)) {
    QMessageBox::warning(this, tr("新建飞机失败"), error);
    return;
  }
  setProject(*project_, aircraft.id);
  updateStatus(tr("已创建飞机档案：%1").arg(name));
}

void AircraftKnowledgeWidget::addIssue() {
  const AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr) {
    QMessageBox::information(this, tr("尚未选择飞机"), tr("请先选择一架飞机。"));
    return;
  }

  QStringList logs{tr("未关联")};
  for (const LogReference& log : aircraft->logs) {
    logs.push_back(log.title);
  }
  IssueDialog dialog(logs, this);
  if (dialog.exec() != QDialog::Accepted) {
    return;
  }
  const QString markdown = ProjectStore::makeIssueMarkdown(
      dialog.title(), dialog.severity(), dialog.status(), dialog.logTitle(), dialog.observedAt(),
      dialog.phenomenon(), dialog.analysis(), dialog.conclusion());
  QTextCursor cursor = ui_->markdownEditor->textCursor();
  cursor.movePosition(QTextCursor::End);
  ui_->markdownEditor->setTextCursor(cursor);
  ui_->markdownEditor->insertPlainText(markdown);
  ui_->contentTabs->setCurrentWidget(ui_->editTab);
  updateStatus(tr("问题卡已追加，请检查内容后保存。"));
}

void AircraftKnowledgeWidget::addLog() {
  AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr || !project_) {
    QMessageBox::information(this, tr("尚未选择飞机"), tr("请先选择一架飞机。"));
    return;
  }
  LogDialog dialog(project_->root_path, {}, this);
  if (dialog.exec() != QDialog::Accepted) {
    return;
  }

  LogReference log =
      ProjectStore::makeLogReference(project_->root_path, dialog.selectedPath(), dialog.title());
  log.start_time = dialog.startTime();
  log.end_time = dialog.endTime();
  log.notes = dialog.notes();
  aircraft->logs.push_back(log);
  QString error;
  if (!ProjectStore::saveProject(*project_, project_->root_path, error)) {
    aircraft->logs.removeLast();
    QMessageBox::critical(this, tr("保存日志引用失败"), error);
    return;
  }
  updateLogTable();
  ui_->contentTabs->setCurrentWidget(ui_->logsTab);
  updateStatus(tr("已关联日志；原始日志文件未修改或移动。"));
}

void AircraftKnowledgeWidget::relinkSelectedLog() {
  AircraftRecord* aircraft = currentAircraft();
  const int row = ui_->logTable->currentRow();
  if (aircraft == nullptr || !project_ || row < 0 || row >= aircraft->logs.size()) {
    return;
  }
  LogReference& log = aircraft->logs[row];
  const QString selected = QFileDialog::getOpenFileName(
      this, tr("重新关联日志"), QFileInfo(ProjectStore::resolveLogPath(project_->root_path, log)).absolutePath(),
      tr("所有文件 (*.*)"));
  if (selected.isEmpty()) {
    return;
  }

  const LogReference previous = log;
  LogReference replacement = ProjectStore::makeLogReference(project_->root_path, selected, log.title);
  replacement.id = log.id;
  replacement.start_time = log.start_time;
  replacement.end_time = log.end_time;
  replacement.notes = log.notes;
  log = replacement;
  QString error;
  if (!ProjectStore::saveProject(*project_, project_->root_path, error)) {
    log = previous;
    QMessageBox::critical(this, tr("保存重新关联结果失败"), error);
    return;
  }
  updateLogTable();
  updateStatus(tr("日志引用已重新关联。"));
}

void AircraftKnowledgeWidget::removeSelectedLog() {
  AircraftRecord* aircraft = currentAircraft();
  const int row = ui_->logTable->currentRow();
  if (aircraft == nullptr || !project_ || row < 0 || row >= aircraft->logs.size()) {
    return;
  }
  QMessageBox box(QMessageBox::Question, tr("移除日志引用"),
                  tr("只移除知识库中的引用，不删除原始日志文件“%1”。继续吗？")
                      .arg(aircraft->logs[row].title),
                  QMessageBox::NoButton, this);
  QPushButton* remove = box.addButton(tr("移除引用"), QMessageBox::DestructiveRole);
  QPushButton* cancel = box.addButton(tr("取消"), QMessageBox::RejectRole);
  box.setDefaultButton(cancel);
  box.exec();
  if (box.clickedButton() != remove) {
    return;
  }
  const LogReference previous = aircraft->logs.takeAt(row);
  QString error;
  if (!ProjectStore::saveProject(*project_, project_->root_path, error)) {
    aircraft->logs.insert(row, previous);
    QMessageBox::critical(this, tr("保存日志引用失败"), error);
    return;
  }
  updateLogTable();
  updateStatus(tr("已移除日志引用；原始日志文件保持不变。"));
}

const LogReference* AircraftKnowledgeWidget::selectedLog() const {
  const AircraftRecord* aircraft = currentAircraft();
  const int row = ui_->logTable->currentRow();
  if (aircraft == nullptr || row < 0 || row >= aircraft->logs.size()) {
    return nullptr;
  }
  return &aircraft->logs[row];
}

void AircraftKnowledgeWidget::startAnalysis(AnalysisAction action) {
  if (analysis_runner_->isRunning() || !project_) {
    return;
  }
  const AircraftRecord* aircraft = currentAircraft();
  const LogReference* log = selectedLog();
  if (aircraft == nullptr || log == nullptr) {
    QMessageBox::information(
        this, tr("请选择日志"), tr("请在“关联日志”页选择一条已关联日志后再运行分析。"));
    ui_->contentTabs->setCurrentWidget(ui_->logsTab);
    return;
  }

  if (last_analysis_ && last_analysis_->status == AnalysisOutcomeStatus::kSuccess && !analysis_saved_) {
    QMessageBox box(
        QMessageBox::Question, tr("当前分析结果尚未保存"),
        tr("开始新分析前，请保存当前结果、明确丢弃，或取消本次操作。"),
        QMessageBox::NoButton, this);
    QPushButton* save = box.addButton(tr("保存结果并继续"), QMessageBox::AcceptRole);
    box.addButton(tr("丢弃并继续"), QMessageBox::DestructiveRole);
    QPushButton* cancel = box.addButton(tr("取消"), QMessageBox::RejectRole);
    box.setDefaultButton(save);
    box.exec();
    if (box.clickedButton() == cancel || box.clickedButton() == nullptr) {
      return;
    }
    if (box.clickedButton() == save && !saveAnalysisResult()) {
      return;
    }
  }

  const QString log_path = ProjectStore::resolveLogPath(project_->root_path, *log);
  if (log_path.isEmpty() || !QFileInfo(log_path).isFile()) {
    QMessageBox::warning(
        this, tr("日志不可用"),
        tr("当前日志引用缺失或不是普通文件。请先在“关联日志”页重新关联。"));
    return;
  }
  const AnalysisRuntime runtime = AnalysisRunner::discoverRuntime();
  if (!runtime.available()) {
    last_analysis_.reset();
    analysis_saved_ = false;
    ui_->analysisOwnerLabel->setText(tr("分析运行时不可用"));
    ui_->analysisStateLabel->setText(tr("失败"));
    ui_->analysisPreview->setMarkdown(
        tr("### 本地分析不可用\n\n%1\n\n随试用包装载时应包含独立 Python 和 SmartTune；开发版可通过 "
           "`PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON` 指定 Python，程序也会自动校验 "
           "Python 3.10 分析依赖。")
            .arg(runtime.error));
    ui_->contentTabs->setCurrentWidget(ui_->analysisTab);
    updateAnalysisState();
    return;
  }

  last_analysis_.reset();
  analysis_saved_ = false;
  const AnalysisTaskContext context = AnalysisRunner::makeContext(
      project_->root_path, project_->project_id, project_->name, aircraft->id, aircraft->name,
      log->id, log->title, log_path, action);
  ui_->analysisOwnerLabel->setText(
      tr("任务归属：%1 / %2 / %3\n运行时：%4")
          .arg(aircraft->name, log->title, analysisActionDisplayName(action), runtime.source_description));
  ui_->analysisProgress->setVisible(true);
  ui_->analysisPreview->setMarkdown(
      tr("### 正在分析\n\n- 飞机：%1\n- 日志：%2\n- 类型：%3\n- 范围：整份日志\n\n"
         "分析在独立进程中运行，不会阻塞界面。切换飞机或日志不会改变本次任务的归属。")
          .arg(aircraft->name, log->title, analysisActionDisplayName(action)));
  ui_->contentTabs->setCurrentWidget(ui_->analysisTab);
  updateAnalysisState();

  bool timeout_ok = false;
  const int configured_timeout =
      qEnvironmentVariableIntValue("PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_TIMEOUT_MS", &timeout_ok);
  const int timeout_ms = timeout_ok && configured_timeout >= 1000 ? configured_timeout : 300000;
  if (!analysis_runner_->start(context, runtime, timeout_ms)) {
    updateAnalysisState();
  }
}

void AircraftKnowledgeWidget::cancelAnalysis() {
  analysis_runner_->cancel();
  updateAnalysisState();
}

void AircraftKnowledgeWidget::onAnalysisFinished(const AnalysisOutcome& outcome) {
  last_analysis_ = outcome;
  analysis_saved_ = false;
  ui_->analysisOwnerLabel->setText(
      tr("任务归属：%1 / %2 / %3\nRun ID：%4")
          .arg(
              outcome.context.aircraft_name, outcome.context.log_title,
              analysisActionDisplayName(outcome.context.action), outcome.context.run_id));
  ui_->analysisProgress->setVisible(false);

  if (outcome.status == AnalysisOutcomeStatus::kSuccess) {
    ui_->analysisPreview->setMarkdown(analysisReportMarkdown(outcome));
    ui_->analysisStateLabel->setText(tr("成功，待保存"));
    ui_->contentTabs->setCurrentWidget(ui_->analysisTab);
  } else if (outcome.status == AnalysisOutcomeStatus::kCancelled) {
    ui_->analysisPreview->setMarkdown(
        tr("### 分析已取消\n\n任务 `%1` 已由用户取消，没有生成可保存结果。")
            .arg(outcome.context.run_id));
    ui_->analysisStateLabel->setText(tr("已取消"));
  } else {
    QString detail = outcome.error;
    if (!outcome.diagnostics.trimmed().isEmpty()) {
      detail += QStringLiteral("\n\n### 诊断输出\n\n```text\n") + outcome.diagnostics +
                QStringLiteral("\n```");
    }
    ui_->analysisPreview->setMarkdown(
        tr("### 分析失败\n\n任务 `%1`\n\n%2").arg(outcome.context.run_id, detail));
    ui_->analysisStateLabel->setText(tr("失败"));
    ui_->contentTabs->setCurrentWidget(ui_->analysisTab);
  }
  updateAnalysisState();
}

void AircraftKnowledgeWidget::updateAnalysisState() {
  if (!analysis_runner_) {
    return;
  }
  const bool running = analysis_runner_->isRunning();
  const bool has_log = currentAircraft() != nullptr && selectedLog() != nullptr;
  ui_->qualityAnalysisButton->setEnabled(has_log && !running);
  ui_->fftAnalysisButton->setEnabled(has_log && !running);
  ui_->cancelAnalysisButton->setEnabled(running);
  ui_->saveAnalysisButton->setEnabled(
      !running && last_analysis_.has_value() &&
      last_analysis_->status == AnalysisOutcomeStatus::kSuccess && !analysis_saved_);
  if (running) {
    ui_->analysisProgress->setVisible(true);
  }
}

bool AircraftKnowledgeWidget::saveAnalysisResult() {
  if (!last_analysis_ || last_analysis_->status != AnalysisOutcomeStatus::kSuccess) {
    return false;
  }
  if (analysis_saved_) {
    updateStatus(tr("该分析结果已保存，原报告不会被覆盖。"));
    return true;
  }
  if (!maybeSaveCurrent()) {
    return false;
  }

  const AnalysisOutcome& outcome = *last_analysis_;
  QString output_directory;
  QString error;
  if (!saveAnalysisArtifacts(outcome.context.project_root, outcome, output_directory, error)) {
    QMessageBox::critical(this, tr("保存分析记录失败"), error);
    ui_->analysisPreview->setMarkdown(
        tr("### 保存失败，结果仍在内存中\n\n%1\n\n可修复目录权限或冲突后再次点击“保存分析记录”。")
            .arg(error));
    updateStatus(tr("分析结果保存失败，内存结果未丢弃。"));
    return false;
  }

  ProjectLoadResult loaded = ProjectStore::loadProject(outcome.context.project_root);
  if (!loaded.project) {
    QMessageBox::critical(this, tr("追加分析链接失败"), loaded.error);
    return false;
  }
  AircraftRecord* owner = nullptr;
  for (AircraftRecord& candidate : loaded.project->aircraft) {
    if (candidate.id == outcome.context.aircraft_id) {
      owner = &candidate;
      break;
    }
  }
  if (owner == nullptr) {
    QMessageBox::critical(
        this, tr("追加分析链接失败"),
        tr("原任务所属飞机已不存在：%1").arg(outcome.context.aircraft_id));
    return false;
  }

  QString document;
  if (!ProjectStore::loadAircraftDocument(*loaded.project, *owner, document, error)) {
    QMessageBox::critical(this, tr("读取原飞机档案失败"), error);
    return false;
  }
  const QString relative_link =
      QStringLiteral("[analysis/%1/report.md](../analysis/%1/report.md)").arg(outcome.context.run_id);
  if (!document.contains(relative_link)) {
    if (!document.endsWith(u'\n')) {
      document += u'\n';
    }
    document += analysisLinkMarkdown(outcome);
    if (!ProjectStore::saveAircraftDocument(*loaded.project, *owner, document, error)) {
      QMessageBox::critical(this, tr("追加分析链接失败"), error);
      return false;
    }
  }

  if (project_ && QFileInfo(project_->root_path).absoluteFilePath() ==
                     QFileInfo(outcome.context.project_root).absoluteFilePath() &&
      currentAircraft() != nullptr && currentAircraft()->id == outcome.context.aircraft_id) {
    {
      const QSignalBlocker blocker(ui_->markdownEditor);
      ui_->markdownEditor->setPlainText(document);
    }
    source_text_ = document;
    dirty_ = false;
    recovery_timer_.stop();
    (void)ProjectStore::clearRecoveryDraft(project_->root_path, *currentAircraft());
    updatePreview();
    updateActions();
  }
  analysis_saved_ = true;
  updateAnalysisState();
  ui_->analysisStateLabel->setText(tr("已保存，待人工复核"));
  updateStatus(tr("分析记录已保存：%1").arg(output_directory));
  return true;
}

void AircraftKnowledgeWidget::setProject(
    std::optional<Project> project, const QString& requested_aircraft_id) {
  recovery_timer_.stop();
  project_ = std::move(project);
  current_aircraft_ = -1;
  dirty_ = false;
  source_text_.clear();

  const QSignalBlocker blocker(ui_->aircraftList);
  ui_->aircraftList->clear();
  if (!project_) {
    ui_->projectPathLabel->setText(tr("尚未打开项目"));
    clearEditor(tr("请新建或打开一个项目。"));
    updateActions();
    return;
  }

  ui_->projectPathLabel->setText(project_->root_path);
  ui_->projectPathLabel->setToolTip(project_->root_path);
  int requested_row = -1;
  for (int index = 0; index < project_->aircraft.size(); ++index) {
    const AircraftRecord& aircraft = project_->aircraft[index];
    auto* item = new QListWidgetItem(aircraft.name, ui_->aircraftList);
    item->setData(Qt::UserRole, aircraft.id);
    item->setToolTip(
        tr("稳定 ID：%1\n日志引用：%2").arg(aircraft.id).arg(aircraft.logs.size()));
    if (!requested_aircraft_id.isEmpty() && aircraft.id == requested_aircraft_id) {
      requested_row = index;
    }
  }
  filterAircraft(ui_->searchEdit->text());
  if (ui_->aircraftList->count() == 0) {
    clearEditor(tr("项目还没有飞机档案。点击左侧“新建飞机”开始建档。"));
  } else {
    const int row = requested_row >= 0 ? requested_row : 0;
    ui_->aircraftList->setCurrentRow(row);
    switching_aircraft_ = true;
    (void)loadCurrentAircraft(row, true);
    switching_aircraft_ = false;
  }
  updateActions();
}

void AircraftKnowledgeWidget::clearEditor(const QString& message) {
  const QSignalBlocker blocker(ui_->markdownEditor);
  ui_->markdownEditor->clear();
  ui_->markdownEditor->setPlaceholderText(message);
  ui_->markdownPreview->setPlainText(message);
  ui_->aircraftTitleLabel->setText(tr("请选择或新建飞机"));
  ui_->logTable->setRowCount(0);
  current_aircraft_ = -1;
  dirty_ = false;
  updateActions();
}

void AircraftKnowledgeWidget::filterAircraft(const QString& text) {
  const QString needle = text.trimmed();
  for (int row = 0; row < ui_->aircraftList->count(); ++row) {
    QListWidgetItem* item = ui_->aircraftList->item(row);
    item->setHidden(!needle.isEmpty() && !item->text().contains(needle, Qt::CaseInsensitive));
  }
}

void AircraftKnowledgeWidget::updatePreview() {
  ui_->markdownPreview->setMarkdown(ui_->markdownEditor->toPlainText());
}

void AircraftKnowledgeWidget::updateActions() {
  const bool has_project = project_.has_value();
  const bool has_aircraft = currentAircraft() != nullptr;
  ui_->newAircraftButton->setEnabled(has_project);
  ui_->saveButton->setEnabled(has_aircraft);
  ui_->addIssueButton->setEnabled(has_aircraft);
  ui_->addLogButton->setEnabled(has_aircraft);
  const int log_row = ui_->logTable->currentRow();
  ui_->relinkLogButton->setEnabled(has_aircraft && log_row >= 0);
  ui_->removeLogButton->setEnabled(has_aircraft && log_row >= 0);
  ui_->saveButton->setText(dirty_ ? tr("保存 *") : tr("保存"));
  updateAnalysisState();
}

void AircraftKnowledgeWidget::updateLogTable() {
  const AircraftRecord* aircraft = currentAircraft();
  ui_->logTable->setRowCount(0);
  if (aircraft == nullptr || !project_) {
    updateActions();
    return;
  }

  int missing = 0;
  ui_->logTable->setRowCount(aircraft->logs.size());
  for (int row = 0; row < aircraft->logs.size(); ++row) {
    const LogReference& log = aircraft->logs[row];
    const bool exists = ProjectStore::logExists(project_->root_path, log);
    if (!exists) {
      ++missing;
    }
    const QString type =
        log.external ? (exists ? tr("外部引用") : tr("外部引用（缺失）"))
                     : (exists ? tr("项目内部") : tr("项目内部（缺失）"));
    const QString interval =
        log.start_time.trimmed().isEmpty() || log.end_time.trimmed().isEmpty()
            ? QString::fromUtf8(kUnknown)
            : tr("%1 — %2").arg(log.start_time, log.end_time);

    auto* title = new QTableWidgetItem(log.title);
    title->setData(Qt::UserRole, log.id);
    ui_->logTable->setItem(row, 0, title);
    ui_->logTable->setItem(row, 1, new QTableWidgetItem(type));
    ui_->logTable->setItem(row, 2, new QTableWidgetItem(interval));
    ui_->logTable->setItem(row, 3, new QTableWidgetItem(log.notes));
    const QString resolved = ProjectStore::resolveLogPath(project_->root_path, log);
    auto* path = new QTableWidgetItem(resolved.isEmpty() ? log.path : resolved);
    path->setToolTip(resolved.isEmpty() ? log.path : resolved);
    ui_->logTable->setItem(row, 4, path);
    if (!exists) {
      for (int column = 0; column < ui_->logTable->columnCount(); ++column) {
        ui_->logTable->item(row, column)->setBackground(QColor(255, 224, 224));
      }
    }
  }
  if (missing > 0) {
    updateStatus(tr("有 %1 个日志引用缺失；双击对应行可重新关联。").arg(missing));
  }
  updateActions();
}

void AircraftKnowledgeWidget::updateStatus(const QString& text) {
  ui_->statusLabel->setText(text);
}

AircraftRecord* AircraftKnowledgeWidget::currentAircraft() {
  if (!project_ || current_aircraft_ < 0 || current_aircraft_ >= project_->aircraft.size()) {
    return nullptr;
  }
  return &project_->aircraft[current_aircraft_];
}

const AircraftRecord* AircraftKnowledgeWidget::currentAircraft() const {
  if (!project_ || current_aircraft_ < 0 || current_aircraft_ >= project_->aircraft.size()) {
    return nullptr;
  }
  return &project_->aircraft[current_aircraft_];
}

int AircraftKnowledgeWidget::currentRow() const {
  const AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr) {
    return -1;
  }
  for (int row = 0; row < ui_->aircraftList->count(); ++row) {
    if (ui_->aircraftList->item(row)->data(Qt::UserRole).toString() == aircraft->id) {
      return row;
    }
  }
  return -1;
}

}  // namespace aircraft_knowledge
