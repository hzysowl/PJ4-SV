// SPDX-License-Identifier: MPL-2.0

#include "aircraft_knowledge_widget.h"

#include <QAbstractItemView>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QSplitter>
#include <QTableWidgetItem>
#include <QTextBrowser>
#include <QTextCursor>
#include <QVBoxLayout>

#include "issue_dialog.h"
#include "log_evidence_plot.h"
#include "log_dialog.h"
#include "ui_aircraft_knowledge_widget.h"
#include "analysis_record.h"
#include "assistant_record.h"
#include "workflow_catalog.h"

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
  evidence_runner_ = std::make_unique<LogEvidenceRunner>(this);
  ui_->assistantPanel->setContextProvider(
      [this]() { return assistantContext(); });
  connect(
      ui_->assistantPanel, &ai::AssistantPanel::saveDraftRequested, this,
      &AircraftKnowledgeWidget::onAssistantSaveRequested);
  connect(
      ui_->assistantPanel, &ai::AssistantPanel::showWindowRequested, this,
      &AircraftKnowledgeWidget::showAssistantEvidenceWindow);
  setupResearchTab();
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

void AircraftKnowledgeWidget::setPj4DataProvider(
    std::shared_ptr<Pj4DataProvider> provider) {
  pj4_data_ = std::move(provider);
  ui_->assistantPanel->refreshContext();
  updateLogSourceStatus();
  updateResearchState();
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
  connect(
      ui_->loadPj4Button, &QPushButton::clicked, this,
      &AircraftKnowledgeWidget::loadSelectedLogInPj4);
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
  connect(
      evidence_runner_.get(), &LogEvidenceRunner::stateChanged, this,
      [this](const QString& state) {
        if (evidenceStatusLabel_) {
          evidenceStatusLabel_->setText(state);
        }
      });
  connect(
      evidence_runner_.get(), &LogEvidenceRunner::finished, this,
      [this](EvidenceOutcome outcome) { onEvidenceFinished(outcome); });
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
    ui_->assistantPanel->refreshContext();
  });
  connect(ui_->contentTabs, &QTabWidget::currentChanged, this, [this](int index) {
    if (ui_->contentTabs->widget(index) == ui_->previewTab) {
      updatePreview();
    }
    if (ui_->contentTabs->widget(index) == ui_->logsTab) {
      updateLogTable();
    }
    if (ui_->contentTabs->widget(index) == researchTab_) {
      refreshWorkflowCombo();
      updateResearchTable();
      updateResearchState();
    }
  });
  connect(ui_->logTable, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
    relinkSelectedLog();
  });
  connect(ui_->logTable, &QTableWidget::itemSelectionChanged, this, [this]() {
    updateLogSourceStatus();
    updateActions();
    updateAnalysisState();
  });

  auto* save_shortcut = new QShortcut(QKeySequence::Save, this);
  connect(save_shortcut, &QShortcut::activated, this, [this]() { (void)saveCurrent(true); });
}

void AircraftKnowledgeWidget::setupResearchTab() {
  researchTab_ = new QWidget(ui_->contentTabs);
  researchTab_->setObjectName(QStringLiteral("researchTab"));
  auto* root = new QVBoxLayout(researchTab_);
  root->setContentsMargins(0, 0, 0, 0);

  auto* workflow_row = new QHBoxLayout();
  workflow_row->addWidget(new QLabel(tr("声明式分析流程："), researchTab_));
  workflowCombo_ = new QComboBox(researchTab_);
  workflowCombo_->setObjectName(QStringLiteral("workflowCombo"));
  workflowCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  workflow_row->addWidget(workflowCombo_, 1);
  runWorkflowButton_ = new QPushButton(tr("在当前日志运行"), researchTab_);
  runWorkflowButton_->setObjectName(QStringLiteral("runWorkflowButton"));
  saveEvidenceButton_ = new QPushButton(tr("保存证据记录"), researchTab_);
  saveEvidenceButton_->setObjectName(QStringLiteral("saveEvidenceButton"));
  locateEvidenceButton_ = new QPushButton(tr("定位选中记录"), researchTab_);
  locateEvidenceButton_->setObjectName(QStringLiteral("locateEvidenceButton"));
  auto* host_catalog_button =
      new QPushButton(tr("PJ4 宿主字段"), researchTab_);
  host_catalog_button->setObjectName(
      QStringLiteral("pj4HostCatalogButton"));
  auto* host_window_button =
      new QPushButton(tr("读取 PJ4 窗口"), researchTab_);
  host_window_button->setObjectName(
      QStringLiteral("pj4HostWindowButton"));
  workflow_row->addWidget(runWorkflowButton_);
  workflow_row->addWidget(saveEvidenceButton_);
  workflow_row->addWidget(locateEvidenceButton_);
  workflow_row->addWidget(host_catalog_button);
  workflow_row->addWidget(host_window_button);
  root->addLayout(workflow_row);

  evidenceStatusLabel_ = new QLabel(
      tr("选择“关联日志”页中的日志，再运行流程。所有结果来自真实字段和窗口。"),
      researchTab_);
  evidenceStatusLabel_->setObjectName(
      QStringLiteral("evidenceStatusLabel"));
  evidenceStatusLabel_->setWordWrap(true);
  root->addWidget(evidenceStatusLabel_);

  auto* evidence_split = new QSplitter(Qt::Horizontal, researchTab_);
  evidencePlot_ = new LogEvidencePlot(evidence_split);
  evidencePreview_ = new QTextBrowser(evidence_split);
  evidencePreview_->setObjectName(QStringLiteral("evidencePreview"));
  evidencePreview_->setOpenExternalLinks(false);
  evidencePreview_->setMarkdown(
      tr("运行流程后这里显示窗口覆盖、缺项、版本和人工复核状态。"));
  evidence_split->addWidget(evidencePlot_);
  evidence_split->addWidget(evidencePreview_);
  evidence_split->setStretchFactor(0, 3);
  evidence_split->setStretchFactor(1, 2);
  evidence_split->setSizes({720, 420});
  root->addWidget(evidence_split, 1);

  researchTable_ = new QTableWidget(researchTab_);
  researchTable_->setObjectName(QStringLiteral("researchTable"));
  researchTable_->setColumnCount(5);
  researchTable_->setHorizontalHeaderLabels(
      {tr("类型"), tr("标题"), tr("状态/结果"), tr("关联"), tr("稳定 ID")});
  researchTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  researchTable_->setSelectionMode(QAbstractItemView::SingleSelection);
  researchTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  researchTable_->horizontalHeader()->setSectionResizeMode(
      0, QHeaderView::ResizeToContents);
  researchTable_->horizontalHeader()->setSectionResizeMode(
      1, QHeaderView::Stretch);
  researchTable_->horizontalHeader()->setSectionResizeMode(
      2, QHeaderView::ResizeToContents);
  researchTable_->horizontalHeader()->setSectionResizeMode(
      3, QHeaderView::ResizeToContents);
  researchTable_->horizontalHeader()->setSectionResizeMode(
      4, QHeaderView::ResizeToContents);
  root->addWidget(researchTable_, 1);

  auto* record_row = new QHBoxLayout();
  auto add_button = [&](const QString& text, const QString& name,
                        auto slot) {
    auto* button = new QPushButton(text, researchTab_);
    button->setObjectName(name);
    connect(button, &QPushButton::clicked, this, slot);
    record_row->addWidget(button);
  };
  add_button(
      tr("新建配置快照"), QStringLiteral("addConfigurationButton"),
      &AircraftKnowledgeWidget::addConfigurationRecord);
  add_button(
      tr("新建架次"), QStringLiteral("addSortieButton"),
      &AircraftKnowledgeWidget::addSortieRecord);
  add_button(
      tr("添加修改"), QStringLiteral("addModificationButton"),
      &AircraftKnowledgeWidget::addModificationRecord);
  add_button(
      tr("添加复测"), QStringLiteral("addRetestButton"),
      &AircraftKnowledgeWidget::addRetestRecord);
  add_button(
      tr("推进问题状态"), QStringLiteral("advanceIssueButton"),
      &AircraftKnowledgeWidget::advanceSelectedIssue);
  add_button(
      tr("撤销最近状态"), QStringLiteral("undoIssueStatusButton"),
      &AircraftKnowledgeWidget::undoSelectedIssueStatus);
  record_row->addStretch();
  root->addLayout(record_row);

  connect(
      runWorkflowButton_, &QPushButton::clicked, this,
      &AircraftKnowledgeWidget::runSelectedWorkflow);
  connect(
      saveEvidenceButton_, &QPushButton::clicked, this,
      &AircraftKnowledgeWidget::saveEvidenceResult);
  connect(
      locateEvidenceButton_, &QPushButton::clicked, this,
      &AircraftKnowledgeWidget::locateSelectedEvidence);
  connect(
      host_catalog_button, &QPushButton::clicked, this,
      &AircraftKnowledgeWidget::showPj4HostCatalog);
  connect(
      host_window_button, &QPushButton::clicked, this,
      &AircraftKnowledgeWidget::diagnosePj4HostWindow);

  ui_->contentTabs->addTab(researchTab_, tr("记录与流程"));
  updateResearchState();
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
  state.insert(
      QStringLiteral("assistant_state"),
      ui_->assistantPanel->stateJson());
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
  if (state.contains(QStringLiteral("assistant_state"))) {
    QString assistant_error;
    if (!ui_->assistantPanel->restoreState(
            state.value(QStringLiteral("assistant_state")).toObject(),
            assistant_error)) {
      error = assistant_error;
      return false;
    }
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
  refreshWorkflowCombo();
  updateResearchTable();
  last_evidence_.reset();
  evidence_saved_ = false;
  if (evidencePlot_) {
    evidencePlot_->clearEvidence(tr("当前飞机的真实日志窗口尚未运行。"));
  }
  updateActions();
  updateStatus(
      dirty_ ? tr("已恢复未保存内容，请确认后保存。")
             : tr("已打开：%1").arg(aircraft.name));
  if (dirty_) {
    scheduleRecoverySave();
  }
  ui_->assistantPanel->refreshContext();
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
  IssueRecord issue;
  issue.title = dialog.title();
  issue.observation =
      tr("现象：%1\n观测时间：%2\n严重程度：%3")
          .arg(
              dialog.phenomenon(),
              dialog.observedAt().isEmpty() ? tr("待补充")
                                            : dialog.observedAt(),
              dialog.severity());
  issue.hypothesis = dialog.analysis();
  issue.tags = {QStringLiteral("人工记录")};
  for (const LogReference& log : aircraft->logs) {
    if (log.title == dialog.logTitle()) {
      issue.supporting_evidence_ids.append(log.id);
      break;
    }
  }
  addStructuredIssue(std::move(issue));
  (void)dialog.conclusion();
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
  ui_->assistantPanel->refreshContext();
  ui_->contentTabs->setCurrentWidget(ui_->logsTab);
  updateStatus(tr("已关联日志；原始日志文件未修改或移动。"));
}

void AircraftKnowledgeWidget::relinkSelectedLog() {
  AircraftRecord* aircraft = currentAircraft();
  const int row = selectedLogRow();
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
  ui_->assistantPanel->refreshContext();
  updateStatus(tr("日志引用已重新关联。"));
}

void AircraftKnowledgeWidget::removeSelectedLog() {
  AircraftRecord* aircraft = currentAircraft();
  const int row = selectedLogRow();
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
  ui_->assistantPanel->refreshContext();
  updateStatus(tr("已移除日志引用；原始日志文件保持不变。"));
}

void AircraftKnowledgeWidget::updateLogSourceStatus() {
  if (ui_->logStatusLabel == nullptr || ui_->loadPj4Button == nullptr) {
    return;
  }
  const LogReference* log = selectedLog();
  if (log == nullptr) {
    ui_->logStatusLabel->setText(
        tr("关联状态：未选择日志  |  PJ4 加载状态：未知"));
    ui_->loadPj4Button->setEnabled(false);
    return;
  }
  const QString log_path =
      project_ ? ProjectStore::resolveLogPath(project_->root_path, *log)
               : QString();
  const bool associated =
      !log_path.isEmpty() && QFileInfo(log_path).isFile();
  QString host_state = tr("宿主通道不可用");
  bool loaded = false;
  if (pj4_data_ && pj4_data_->available()) {
    const QJsonObject catalog = pj4_data_->catalog();
    if (!catalog.value(QStringLiteral("ok")).toBool(false)) {
      host_state = tr("目录读取失败");
    } else {
      QStringList dataset_ids;
      const QFileInfo log_info(log_path);
      const QString canonical =
          log_info.canonicalFilePath().isEmpty()
              ? log_info.absoluteFilePath()
              : log_info.canonicalFilePath();
      for (const QJsonValue& value :
           catalog.value(QStringLiteral("datasets")).toArray()) {
        const QJsonObject dataset = value.toObject();
        const QFileInfo source(
            dataset.value(QStringLiteral("source_path")).toString());
        const QString source_path =
            source.canonicalFilePath().isEmpty()
                ? source.absoluteFilePath()
                : source.canonicalFilePath();
        if (!canonical.isEmpty() && source_path == canonical) {
          dataset_ids.push_back(QString::number(
              static_cast<qint64>(
                  dataset.value(QStringLiteral("dataset_id"))
                      .toDouble())));
        }
      }
      loaded = !dataset_ids.isEmpty();
      host_state =
          loaded
              ? tr("已加载 dataset #%1")
                    .arg(dataset_ids.join(QStringLiteral(", #")))
              : tr("未加载");
    }
  }
  ui_->logStatusLabel->setText(
      tr("关联状态：%1；类型：%2  |  PJ4 加载状态：%3")
          .arg(
              associated ? tr("已关联") : tr("引用缺失"),
              log->external ? tr("外部引用") : tr("项目内部"),
              host_state));
  ui_->loadPj4Button->setEnabled(associated && !loaded);
}

void AircraftKnowledgeWidget::loadSelectedLogInPj4() {
  if (!project_ || !pj4_data_ || !pj4_data_->available()) {
    QMessageBox::warning(
        this, tr("PJ4 宿主不可用"),
        pj4_data_ ? pj4_data_->description()
                  : tr("知识库未取得 PJ4 宿主读取桥。"));
    return;
  }
  const LogReference* log = selectedLog();
  if (log == nullptr) {
    return;
  }
  const QString path =
      ProjectStore::resolveLogPath(project_->root_path, *log);
  if (path.isEmpty() || !QFileInfo(path).isFile()) {
    QMessageBox::warning(
        this, tr("日志文件缺失"),
        tr("请先重新关联日志，原始文件不会由插件创建。"));
    return;
  }
  const QJsonObject started = pj4_data_->requestSourceLoad(path);
  if (!started.value(QStringLiteral("ok")).toBool(false)) {
    QMessageBox::critical(
        this, tr("PJ4 加载失败"),
        started.value(QStringLiteral("error"))
            .toObject()
            .value(QStringLiteral("message"))
            .toString());
    return;
  }
  const QString status =
      started.value(QStringLiteral("status")).toString();
  if (status == QStringLiteral("loaded")) {
    updateLogSourceStatus();
    updateStatus(tr("日志已在 PJ4 中加载。"));
    return;
  }
  const qint64 request_id = static_cast<qint64>(
      started.value(QStringLiteral("request_id")).toDouble());
  ui_->loadPj4Button->setEnabled(false);
  ui_->logStatusLabel->setText(
      tr("关联状态：已关联  |  PJ4 加载状态：正在加载（请求 %1）")
          .arg(request_id));
  auto poll = std::make_shared<std::function<void()>>();
  *poll = [this, request_id, poll]() {
    if (!pj4_data_ || !pj4_data_->available()) {
      updateLogSourceStatus();
      return;
    }
    const QJsonObject state = pj4_data_->sourceLoadStatus(request_id);
    const QString status =
        state.value(QStringLiteral("status")).toString();
    if (status == QStringLiteral("loading")) {
      QTimer::singleShot(250, this, [poll]() { (*poll)(); });
      return;
    }
    updateLogSourceStatus();
    if (status == QStringLiteral("loaded")) {
      updateStatus(tr("PJ4 导入完成，已刷新日志宿主状态。"));
    } else {
      QMessageBox::warning(
          this, tr("PJ4 加载未完成"),
          tr("加载状态：%1").arg(status));
    }
  };
  (*poll)();
}

const LogReference* AircraftKnowledgeWidget::selectedLog() const {
  const AircraftRecord* aircraft = currentAircraft();
  const int row = selectedLogRow();
  if (aircraft == nullptr || row < 0 || row >= aircraft->logs.size()) {
    return nullptr;
  }
  return &aircraft->logs[row];
}

int AircraftKnowledgeWidget::selectedLogRow() const {
  if (ui_->logTable == nullptr) {
    return -1;
  }
  const int current = ui_->logTable->currentRow();
  if (current >= 0) {
    return current;
  }
  const QList<QTableWidgetItem*> selected = ui_->logTable->selectedItems();
  return selected.isEmpty() ? -1 : selected.front()->row();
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

void AircraftKnowledgeWidget::refreshWorkflowCombo() {
  if (workflowCombo_ == nullptr) {
    return;
  }
  const QString current =
      workflowCombo_->currentData().toString();
  const QSignalBlocker blocker(workflowCombo_);
  workflowCombo_->clear();
  if (!project_) {
    updateResearchState();
    return;
  }
  QString error;
  const QList<AnalysisWorkflowDefinition> workflows =
      WorkflowCatalog::loadAll(project_->root_path, error);
  if (!error.isEmpty()) {
    evidenceStatusLabel_->setText(error);
    updateResearchState();
    return;
  }
  for (const AnalysisWorkflowDefinition& workflow : workflows) {
    workflowCombo_->addItem(
        tr("%1  v%2").arg(workflow.title, workflow.version),
        workflow.id);
    const int index = workflowCombo_->count() - 1;
    workflowCombo_->setItemData(
        index,
        QStringLiteral("ID：%1\n来源：%2")
            .arg(workflow.id, workflow.source),
        Qt::ToolTipRole);
    if (workflow.id == current) {
      workflowCombo_->setCurrentIndex(index);
    }
  }
  updateResearchState();
}

QString AircraftKnowledgeWidget::selectedResearchType() const {
  if (researchTable_ == nullptr || researchTable_->currentRow() < 0) {
    return {};
  }
  auto* item = researchTable_->item(researchTable_->currentRow(), 0);
  return item == nullptr ? QString() : item->data(Qt::UserRole).toString();
}

QString AircraftKnowledgeWidget::selectedResearchId() const {
  if (researchTable_ == nullptr || researchTable_->currentRow() < 0) {
    return {};
  }
  auto* item = researchTable_->item(researchTable_->currentRow(), 0);
  return item == nullptr
             ? QString()
             : item->data(Qt::UserRole + 1).toString();
}

void AircraftKnowledgeWidget::updateResearchTable() {
  if (researchTable_ == nullptr) {
    return;
  }
  const QString selected_type = selectedResearchType();
  const QString selected_id = selectedResearchId();
  researchTable_->setRowCount(0);
  const AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr) {
    updateResearchState();
    return;
  }
  const auto append = [&](const QString& type, const QString& id,
                          const QString& title, const QString& status,
                          const QString& relation) {
    const int row = researchTable_->rowCount();
    researchTable_->insertRow(row);
    auto* type_item = new QTableWidgetItem(type);
    type_item->setData(Qt::UserRole, type);
    type_item->setData(Qt::UserRole + 1, id);
    researchTable_->setItem(row, 0, type_item);
    researchTable_->setItem(row, 1, new QTableWidgetItem(title));
    researchTable_->setItem(row, 2, new QTableWidgetItem(status));
    researchTable_->setItem(row, 3, new QTableWidgetItem(relation));
    researchTable_->setItem(row, 4, new QTableWidgetItem(id));
    if (type == selected_type && id == selected_id) {
      researchTable_->selectRow(row);
    }
  };
  for (const ConfigurationSnapshot& value : aircraft->configurations) {
    append(
        tr("配置"), value.id, value.name,
        value.firmware.isEmpty() ? tr("未知固件") : value.firmware,
        value.parameters.isEmpty()
            ? tr("参数未知")
            : tr("%1 个参数").arg(value.parameters.size()));
  }
  for (const SortieRecord& value : aircraft->sorties) {
    append(
        tr("架次"), value.id, value.title,
        value.environment.isEmpty() ? tr("环境未知") : value.environment,
        tr("配置 %1；日志 %2")
            .arg(
                value.configuration_id.isEmpty() ? tr("未指定")
                                                  : value.configuration_id,
                QString::number(value.log_ids.size())));
  }
  for (const EvidenceRecord& value : aircraft->evidence) {
    append(
        tr("证据"), value.id, value.title, value.review_status,
        tr("流程 %1 v%2；日志 %3")
            .arg(
                value.workflow_id.isEmpty() ? value.type : value.workflow_id,
                value.workflow_version.isEmpty() ? tr("未知")
                                                  : value.workflow_version,
                value.log_id));
  }
  for (const IssueRecord& value : aircraft->issues) {
    append(
        tr("问题"), value.id, value.title, value.status,
        tr("支持证据 %1；复测 %2")
            .arg(QString::number(value.supporting_evidence_ids.size()),
                 QString::number(value.retest_ids.size())));
  }
  for (const ModificationRecord& value : aircraft->modifications) {
    append(
        tr("修改"), value.id, value.title,
        value.implemented_version.isEmpty() ? tr("版本未知")
                                             : value.implemented_version,
        tr("配置 %1").arg(
            value.configuration_id.isEmpty() ? tr("未指定")
                                              : value.configuration_id));
  }
  for (const RetestRecord& value : aircraft->retests) {
    append(
        tr("复测"), value.id, value.title,
        value.result.isEmpty() ? tr("结果未知") : value.result,
        tr("架次 %1").arg(
            value.sortie_id.isEmpty() ? tr("未指定") : value.sortie_id));
  }
  updateResearchState();
}

void AircraftKnowledgeWidget::updateResearchState() {
  if (runWorkflowButton_ == nullptr) {
    return;
  }
  const bool has_aircraft = currentAircraft() != nullptr;
  const bool has_log = has_aircraft && selectedLog() != nullptr;
  const bool running = evidence_runner_ && evidence_runner_->isRunning();
  runWorkflowButton_->setEnabled(
      has_log && workflowCombo_ && workflowCombo_->count() > 0 && !running);
  saveEvidenceButton_->setEnabled(
      !running && last_evidence_.has_value() &&
      last_evidence_->status == AnalysisOutcomeStatus::kSuccess &&
      !evidence_saved_);
  locateEvidenceButton_->setEnabled(
      researchTable_ && researchTable_->currentRow() >= 0);
}

void AircraftKnowledgeWidget::runSelectedWorkflow() {
  if (!project_ || evidence_runner_->isRunning()) {
    return;
  }
  const AircraftRecord* aircraft = currentAircraft();
  const LogReference* log = selectedLog();
  const QString workflow_id =
      workflowCombo_ ? workflowCombo_->currentData().toString() : QString();
  if (aircraft == nullptr || log == nullptr || workflow_id.isEmpty()) {
    QMessageBox::information(
        this, tr("缺少运行条件"),
        tr("请在“关联日志”页选择一条日志，并在“记录与流程”页选择分析流程。"));
    ui_->contentTabs->setCurrentWidget(ui_->logsTab);
    return;
  }
  const QString path = ProjectStore::resolveLogPath(project_->root_path, *log);
  if (path.isEmpty() || !QFileInfo(path).isFile()) {
    QMessageBox::warning(
        this, tr("日志不可用"),
        tr("当前日志引用缺失。重新关联后可以再次运行流程；原始日志不会被改写。"));
    return;
  }
  AnalysisWorkflowDefinition workflow;
  QString error;
  if (!WorkflowCatalog::find(
          project_->root_path, workflow_id, workflow, error)) {
    QMessageBox::critical(this, tr("流程不可用"), error);
    return;
  }
  const AnalysisRuntime runtime = LogEvidenceRunner::discoverRuntime();
  if (!runtime.available()) {
    evidenceStatusLabel_->setText(runtime.error);
    QMessageBox::critical(this, tr("日志证据运行时不可用"), runtime.error);
    return;
  }
  EvidenceTaskContext context = LogEvidenceRunner::makeContext(
      project_->root_path, project_->project_id, project_->name,
      aircraft->id, aircraft->name, log->id, log->title, path,
      EvidenceAction::kWorkflow);
  context.workflow = workflow.json;
  last_evidence_.reset();
  evidence_saved_ = false;
  evidenceStatusLabel_->setText(
      tr("正在运行流程 %1 v%2；任务绑定 %3 / %4。")
          .arg(workflow.title, workflow.version, aircraft->name, log->title));
  evidencePreview_->setMarkdown(
      tr("### 正在执行\n\n- 流程：%1 v%2\n- 日志：%3\n- 范围：整份日志；"
         "没有把人工填写的时间区间当作计算窗\n- 运行在独立进程，不阻塞 GUI")
          .arg(workflow.title, workflow.version, log->title));
  evidencePlot_->clearEvidence(tr("正在解析真实字段并准备窗口曲线…"));
  ui_->contentTabs->setCurrentWidget(researchTab_);
  updateResearchState();
  if (!evidence_runner_->start(context, runtime)) {
    evidenceStatusLabel_->setText(tr("日志证据任务未能启动"));
  }
}

void AircraftKnowledgeWidget::onEvidenceFinished(
    const EvidenceOutcome& outcome) {
  last_evidence_ = outcome;
  evidence_saved_ = false;
  if (outcome.status == AnalysisOutcomeStatus::kSuccess) {
    setEvidenceResponse(outcome.response);
    evidenceStatusLabel_->setText(
        outcome.cache_state == QStringLiteral("hit")
            ? tr("命中证据缓存；未启动计算进程。可明确重新计算或保存分析记录。")
            : tr("日志证据任务完成；保存前仍是待人工复核结果。"));
  } else if (outcome.status == AnalysisOutcomeStatus::kCancelled) {
    evidencePlot_->clearEvidence(tr("任务已取消，没有可保存结果"));
    evidencePreview_->setMarkdown(
        tr("### 已取消\n\n%1").arg(outcome.error));
    evidenceStatusLabel_->setText(tr("已取消"));
  } else {
    evidencePlot_->clearEvidence(tr("任务失败，未生成曲线"));
    QString detail = outcome.error;
    if (!outcome.diagnostics.trimmed().isEmpty()) {
      detail += QStringLiteral("\n\n```text\n") + outcome.diagnostics +
                QStringLiteral("\n```");
    }
    evidencePreview_->setMarkdown(
        tr("### 日志证据任务失败\n\n%1").arg(detail));
    evidenceStatusLabel_->setText(tr("失败；没有伪造成功证据"));
  }
  updateResearchState();
}

void AircraftKnowledgeWidget::setEvidenceResponse(
    const QJsonObject& response) {
  evidencePlot_->setEvidence(response);
  const QJsonObject result =
      response.value(QStringLiteral("result")).toObject();
  QString markdown = QStringLiteral(
                         "### 真实日志证据\n\n"
                         "- 解析器：`%1`\n- 算法：`%2`\n"
                         "- 时间基准：%3\n- 日志 SHA-256：`%4`\n\n")
                         .arg(
                             response.value(QStringLiteral("parser_version"))
                                 .toString(),
                             response.value(QStringLiteral("algorithm_version"))
                                 .toString(),
                             response.value(QStringLiteral("time_basis"))
                                 .toString(),
                             response.value(QStringLiteral("log"))
                                 .toObject()
                                 .value(QStringLiteral("sha256"))
                                 .toString());
  if (result.contains(QStringLiteral("workflow"))) {
    markdown += QStringLiteral("#### 流程结果\n\n```json\n%1\n```\n")
                    .arg(QString::fromUtf8(
                        QJsonDocument(result)
                            .toJson(QJsonDocument::Indented)
                            .left(24000)));
  } else {
    markdown += QStringLiteral("#### 窗口覆盖\n\n```json\n%1\n```\n")
                    .arg(QString::fromUtf8(
                        QJsonDocument(result)
                            .toJson(QJsonDocument::Indented)
                            .left(24000)));
  }
  markdown += QStringLiteral(
      "\n> 自动分析记录，待人工复核。缺失或未知不等同于 0。\n");
  evidencePreview_->setMarkdown(markdown);
}

void AircraftKnowledgeWidget::showAssistantEvidenceWindow(
    const QJsonObject& response) {
  if (response.isEmpty()) {
    return;
  }
  QJsonObject enhanced = response;
  const QJsonObject ui_context =
      response.value(QStringLiteral("ui_context")).toObject();
  EvidenceTaskContext context;
  context.project_id =
      ui_context.value(QStringLiteral("project_id")).toString();
  context.project_name =
      ui_context.value(QStringLiteral("project_name")).toString();
  context.project_root =
      ui_context.value(QStringLiteral("project_root")).toString();
  context.aircraft_id =
      ui_context.value(QStringLiteral("aircraft_id")).toString();
  context.aircraft_name =
      ui_context.value(QStringLiteral("aircraft_name")).toString();
  context.log_id = ui_context.value(QStringLiteral("log_id")).toString();
  context.log_title =
      ui_context.value(QStringLiteral("log_title")).toString();
  context.log_path =
      ui_context.value(QStringLiteral("log_path")).toString();
  context.action = EvidenceAction::kWindow;
  context.run_id =
      response.value(QStringLiteral("run_id")).toString();
  for (const QJsonValue& value :
       ui_context.value(QStringLiteral("signal_ids")).toArray()) {
    context.signal_ids.append(value.toString());
  }
  enhanced.remove(QStringLiteral("ui_context"));
  const bool pj4_source =
      ui_context.value(QStringLiteral("data_source")).toString() ==
      QStringLiteral("pj4_datastore");
  if (pj4_source) {
    last_evidence_.reset();
    evidence_saved_ = false;
    setEvidenceResponse(enhanced);
    evidenceStatusLabel_->setText(
        tr("助手已显示 PJ4 datastore 窗口；该宿主证据通过 AI 记录保存，"
           "不会保存成独立文件解析证据。"));
    ui_->contentTabs->setCurrentWidget(researchTab_);
    updateResearchState();
    return;
  }
  EvidenceOutcome outcome;
  outcome.status = AnalysisOutcomeStatus::kSuccess;
  outcome.context = context;
  outcome.response = enhanced;
  outcome.cache_state =
      ui_context.value(QStringLiteral("cache_state")).toString();
  outcome.process_executed =
      ui_context.value(QStringLiteral("process_executed")).toBool();
  last_evidence_ = outcome;
  evidence_saved_ = false;
  setEvidenceResponse(enhanced);
  evidenceStatusLabel_->setText(
      tr("助手已在插件“日志证据”页绘制真实窗口；结果尚未保存到项目。"));
  ui_->contentTabs->setCurrentWidget(researchTab_);
  updateResearchState();
}

void AircraftKnowledgeWidget::saveEvidenceResult() {
  if (!project_ || !last_evidence_ ||
      last_evidence_->status != AnalysisOutcomeStatus::kSuccess ||
      evidence_saved_) {
    return;
  }
  if (!maybeSaveCurrent()) {
    return;
  }
  QString directory;
  QString error;
  if (!LogEvidenceRunner::saveOutcome(*last_evidence_, directory, error)) {
    QMessageBox::critical(this, tr("保存日志证据失败"), error);
    evidenceStatusLabel_->setText(tr("保存失败；内存结果仍保留。"));
    return;
  }
  AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr ||
      aircraft->id != last_evidence_->context.aircraft_id) {
    QMessageBox::critical(
        this, tr("保存日志证据失败"),
        tr("当前飞机已切换；结果仍属于原飞机，不能保存到当前选择。"));
    return;
  }
  const QJsonObject response = last_evidence_->response;
  const QJsonObject result =
      response.value(QStringLiteral("result")).toObject();
  EvidenceRecord record;
  record.type = evidenceActionId(last_evidence_->context.action);
  record.title =
      result.value(QStringLiteral("workflow"))
          .toObject()
          .value(QStringLiteral("title"))
          .toString();
  if (record.title.isEmpty()) {
    record.title = tr("日志字段证据");
  }
  record.run_id =
      response.value(QStringLiteral("run_id")).toString();
  record.log_id = last_evidence_->context.log_id;
  record.report_path =
      QStringLiteral("evidence/%1/report.md").arg(record.run_id);
  record.time_basis =
      response.value(QStringLiteral("time_basis")).toString();
  record.window_start = result.value(QStringLiteral("actual_first_s")).isDouble()
                            ? QString::number(result.value(QStringLiteral("actual_first_s")).toDouble())
                            : QString();
  record.window_end = result.value(QStringLiteral("actual_last_s")).isDouble()
                          ? QString::number(result.value(QStringLiteral("actual_last_s")).toDouble())
                          : QString();
  record.coverage =
      result.value(QStringLiteral("complete")).toBool()
          ? tr("字段完整")
          : tr("含缺项或部分覆盖");
  record.parser_version =
      response.value(QStringLiteral("parser_version")).toString();
  record.algorithm_version =
      response.value(QStringLiteral("algorithm_version")).toString();
  record.workflow_id =
      result.value(QStringLiteral("workflow"))
          .toObject()
          .value(QStringLiteral("id"))
          .toString();
  record.workflow_version =
      result.value(QStringLiteral("workflow_version")).toString();
  record.signal_ids = last_evidence_->context.signal_ids;
  record.tags = {tr("日志证据"), tr("待复核")};
  record.result = response;
  const qsizetype evidence_before = aircraft->evidence.size();
  if (!ProjectStore::addEvidence(
          *project_, project_->root_path, aircraft->id, record, error)) {
    QMessageBox::critical(this, tr("保存证据索引失败"), error);
    return;
  }
  const QString markdown = QStringLiteral(
                               "\n## 日志证据，待人工复核\n\n"
                               "- 证据 ID：`%1`\n"
                               "- 运行 ID：`%2`\n"
                               "- 流程：`%3` v`%4`\n"
                               "- 日志 SHA-256：`%5`\n"
                               "- 时间基准：%6\n"
                               "- 报告：[evidence/%2/report.md](../evidence/%2/report.md)\n"
                               "- 说明：自动分析记录，待人工复核；不得自动晋升为已验证经验。\n")
                               .arg(
                                   record.id, record.run_id,
                                   record.workflow_id, record.workflow_version,
                                   response.value(QStringLiteral("log"))
                                       .toObject()
                                       .value(QStringLiteral("sha256"))
                                       .toString(),
                                   record.time_basis);
  if (!appendMarkdownAndSave(markdown)) {
    if (aircraft->evidence.size() > evidence_before) {
      aircraft->evidence.removeLast();
      QString rollback_error;
      (void)ProjectStore::saveProject(
          *project_, project_->root_path, rollback_error);
    }
    QMessageBox::critical(
        this, tr("追加证据链接失败"),
        tr("证据报告已保留在 %1，但飞机档案链接未保存；可修复权限后重试。")
            .arg(directory));
    return;
  }
  evidence_saved_ = true;
  updateResearchTable();
  updateResearchState();
  evidenceStatusLabel_->setText(
      tr("证据已保存，状态为待人工复核：%1").arg(directory));
}

bool AircraftKnowledgeWidget::appendMarkdownAndSave(
    const QString& markdown) {
  if (!project_ || currentAircraft() == nullptr) {
    return false;
  }
  QString document = ui_->markdownEditor->toPlainText();
  if (!document.endsWith(u'\n')) {
    document += u'\n';
  }
  document += markdown;
  QString error;
  if (!ProjectStore::saveAircraftDocument(
          *project_, *currentAircraft(), document, error)) {
    {
      const QSignalBlocker blocker(ui_->markdownEditor);
      ui_->markdownEditor->setPlainText(document);
    }
    dirty_ = true;
    scheduleRecoverySave();
    updateActions();
    return false;
  }
  {
    const QSignalBlocker blocker(ui_->markdownEditor);
    ui_->markdownEditor->setPlainText(document);
  }
  source_text_ = document;
  dirty_ = false;
  recovery_timer_.stop();
  (void)ProjectStore::clearRecoveryDraft(
      project_->root_path, *currentAircraft());
  updatePreview();
  updateActions();
  return true;
}

void AircraftKnowledgeWidget::addConfigurationRecord() {
  AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr || !project_) {
    return;
  }
  bool ok = false;
  const QString name = QInputDialog::getText(
      this, tr("配置快照"), tr("配置名称："), QLineEdit::Normal, {}, &ok);
  if (!ok || name.trimmed().isEmpty()) {
    return;
  }
  ConfigurationSnapshot configuration;
  configuration.name = name.trimmed();
  configuration.firmware = QInputDialog::getText(
      this, tr("配置快照"), tr("固件（未知留空）："), QLineEdit::Normal, {}, &ok);
  if (!ok) return;
  configuration.power_and_energy = QInputDialog::getMultiLineText(
      this, tr("配置快照"), tr("动力/能源（未知留空）："), {}, &ok);
  if (!ok) return;
  configuration.sensors = QInputDialog::getMultiLineText(
      this, tr("配置快照"), tr("传感器（未知留空）："), {}, &ok);
  if (!ok) return;
  configuration.channel_functions = QInputDialog::getMultiLineText(
      this, tr("配置快照"), tr("通道功能（未知留空）："), {}, &ok);
  if (!ok) return;
  const QString parameters = QInputDialog::getMultiLineText(
      this, tr("配置快照"), tr("参数 JSON 对象（可空，不伪造参数）："),
      QStringLiteral("{}"), &ok);
  if (!ok) return;
  QJsonParseError parse_error;
  const QJsonDocument parameter_document =
      QJsonDocument::fromJson(parameters.toUtf8(), &parse_error);
  if (!parameters.trimmed().isEmpty() &&
      (parse_error.error != QJsonParseError::NoError ||
       !parameter_document.isObject())) {
    QMessageBox::warning(this, tr("参数 JSON 无效"), parse_error.errorString());
    return;
  }
  configuration.parameters = parameter_document.object();
  QString error;
  if (!ProjectStore::addConfiguration(
          *project_, project_->root_path, aircraft->id, configuration,
          error)) {
    QMessageBox::critical(this, tr("保存配置快照失败"), error);
    return;
  }
  (void)appendMarkdownAndSave(
      QStringLiteral("\n## 配置快照\n\n- 配置 ID：`%1`\n- 名称：%2\n"
                     "- 固件：%3\n- 动力/能源：%4\n- 传感器：%5\n"
                     "- 通道功能：%6\n- 参数：`%7 项`\n")
          .arg(
              configuration.id, configuration.name,
              configuration.firmware.isEmpty() ? tr("未知")
                                                : configuration.firmware,
              configuration.power_and_energy.isEmpty() ? tr("未知")
                                                       : configuration.power_and_energy,
              configuration.sensors.isEmpty() ? tr("未知")
                                               : configuration.sensors,
              configuration.channel_functions.isEmpty() ? tr("未知")
                                                        : configuration.channel_functions,
              QString::number(configuration.parameters.size())));
  updateResearchTable();
  evidenceStatusLabel_->setText(tr("配置快照已保存；旧架次绑定不会被修改。"));
}

void AircraftKnowledgeWidget::addSortieRecord() {
  AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr || !project_) {
    return;
  }
  bool ok = false;
  SortieRecord sortie;
  sortie.title = QInputDialog::getText(
      this, tr("新建架次"), tr("架次标题："), QLineEdit::Normal, {}, &ok);
  if (!ok || sortie.title.trimmed().isEmpty()) return;
  sortie.environment = QInputDialog::getMultiLineText(
      this, tr("新建架次"), tr("环境（天气、地点、阶段等；未知留空）："), {}, &ok);
  if (!ok) return;
  QStringList config_labels{tr("未指定")};
  QStringList config_ids;
  for (const ConfigurationSnapshot& value : aircraft->configurations) {
    config_labels.append(tr("%1 (%2)").arg(value.name, value.id));
    config_ids.append(value.id);
  }
  const QString config_label = QInputDialog::getItem(
      this, tr("新建架次"), tr("绑定当时配置："), config_labels, 0, false, &ok);
  if (!ok) return;
  const int config_index = config_labels.indexOf(config_label) - 1;
  if (config_index >= 0 && config_index < config_ids.size()) {
    sortie.configuration_id = config_ids[config_index];
  }
  sortie.log_ids = QInputDialog::getText(
      this, tr("新建架次"),
      tr("已登记日志 ID（逗号分隔；可从关联日志页查看）："),
      QLineEdit::Normal,
      aircraft->logs.isEmpty() ? QString() : aircraft->logs.front().id,
      &ok).split(u',', Qt::SkipEmptyParts);
  if (!ok) return;
  for (QString& id : sortie.log_ids) {
    id = id.trimmed();
  }
  sortie.notes = QInputDialog::getMultiLineText(
      this, tr("新建架次"), tr("备注："), {}, &ok);
  if (!ok) return;
  QString error;
  if (!ProjectStore::addSortie(
          *project_, project_->root_path, aircraft->id, sortie, error)) {
    QMessageBox::critical(this, tr("保存架次失败"), error);
    return;
  }
  updateResearchTable();
  evidenceStatusLabel_->setText(
      tr("架次 %1 已绑定历史配置；之后修改当前配置不会改变该架次。")
          .arg(sortie.title));
}

void AircraftKnowledgeWidget::addStructuredIssue(IssueRecord issue) {
  AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr || !project_) {
    return;
  }
  bool ok = false;
  const QString tags = QInputDialog::getText(
      this, tr("问题标签"), tr("标签（逗号分隔，可空）："),
      QLineEdit::Normal, {}, &ok);
  if (!ok) return;
  issue.tags = tags.split(u',', Qt::SkipEmptyParts);
  for (QString& tag : issue.tags) {
    tag = tag.trimmed();
  }
  QString error;
  if (!ProjectStore::addIssueRecord(
          *project_, project_->root_path, aircraft->id, issue, error)) {
    QMessageBox::critical(this, tr("保存结构化问题失败"), error);
    return;
  }
  const QString markdown = QStringLiteral(
                               "\n## 问题记录，待人工复核\n\n"
                               "- 问题 ID：`%1`\n"
                               "- 状态：%2\n"
                               "- 观测：\n\n%3\n\n"
                               "- 假设/分析：\n\n%4\n\n"
                               "- 关联支持证据：%5\n"
                               "- 说明：状态只能由人工推进；验证通过必须关联实测复测记录。\n")
                               .arg(
                                   issue.id, issue.status, issue.observation,
                                   issue.hypothesis,
                                   issue.supporting_evidence_ids.join(
                                       QStringLiteral(", ")));
  (void)appendMarkdownAndSave(markdown);
  updateResearchTable();
  evidenceStatusLabel_->setText(
      tr("结构化问题 %1 已创建，状态为待复核。").arg(issue.title));
}

void AircraftKnowledgeWidget::addModificationRecord() {
  AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr || !project_) return;
  bool ok = false;
  ModificationRecord modification;
  modification.title = QInputDialog::getText(
      this, tr("修改记录"), tr("修改标题："), QLineEdit::Normal, {}, &ok);
  if (!ok || modification.title.trimmed().isEmpty()) return;
  modification.description = QInputDialog::getMultiLineText(
      this, tr("修改记录"), tr("修改内容与依据："), {}, &ok);
  if (!ok) return;
  modification.implemented_version = QInputDialog::getText(
      this, tr("修改记录"), tr("实施版本（未知留空）："), QLineEdit::Normal, {}, &ok);
  if (!ok) return;
  modification.issue_ids = QInputDialog::getText(
      this, tr("修改记录"), tr("关联问题 ID（逗号分隔，可空）："),
      QLineEdit::Normal, {}, &ok).split(u',', Qt::SkipEmptyParts);
  if (!ok) return;
  for (QString& id : modification.issue_ids) id = id.trimmed();
  if (!aircraft->configurations.isEmpty()) {
    QStringList labels{tr("未指定")};
    for (const ConfigurationSnapshot& value : aircraft->configurations) {
      labels.append(tr("%1 (%2)").arg(value.name, value.id));
    }
    const QString label = QInputDialog::getItem(
        this, tr("修改记录"), tr("应用到的配置："), labels, 0, false, &ok);
    if (!ok) return;
    const int index = labels.indexOf(label) - 1;
    if (index >= 0) {
      modification.configuration_id =
          aircraft->configurations[index].id;
    }
  }
  QString error;
  if (!ProjectStore::addModification(
          *project_, project_->root_path, aircraft->id, modification, error)) {
    QMessageBox::critical(this, tr("保存修改记录失败"), error);
    return;
  }
  updateResearchTable();
  evidenceStatusLabel_->setText(tr("修改记录已保存，等待关联复测。"));
}

void AircraftKnowledgeWidget::addRetestRecord() {
  AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr || !project_) return;
  bool ok = false;
  RetestRecord retest;
  retest.title = QInputDialog::getText(
      this, tr("复测记录"), tr("复测标题："), QLineEdit::Normal, {}, &ok);
  if (!ok || retest.title.trimmed().isEmpty()) return;
  if (!aircraft->sorties.isEmpty()) {
    QStringList labels{tr("未指定")};
    for (const SortieRecord& value : aircraft->sorties) {
      labels.append(tr("%1 (%2)").arg(value.title, value.id));
    }
    const QString label = QInputDialog::getItem(
        this, tr("复测记录"), tr("关联实测架次："), labels, 0, false, &ok);
    if (!ok) return;
    const int index = labels.indexOf(label) - 1;
    if (index >= 0) retest.sortie_id = aircraft->sorties[index].id;
  }
  retest.evidence_ids = QInputDialog::getText(
      this, tr("复测记录"), tr("关联证据 ID（逗号分隔，可空）："),
      QLineEdit::Normal, {}, &ok).split(u',', Qt::SkipEmptyParts);
  if (!ok) return;
  for (QString& id : retest.evidence_ids) id = id.trimmed();
  const QStringList results{
      tr("待补充"), tr("改善"), tr("未改善"), tr("不确定")};
  retest.result = QInputDialog::getItem(
      this, tr("复测记录"), tr("实测结果："), results, 0, false, &ok);
  if (!ok) return;
  retest.notes = QInputDialog::getMultiLineText(
      this, tr("复测记录"), tr("条件、观察与限制："), {}, &ok);
  if (!ok) return;
  QString error;
  if (!ProjectStore::addRetest(
          *project_, project_->root_path, aircraft->id, retest, error)) {
    QMessageBox::critical(this, tr("保存复测记录失败"), error);
    return;
  }
  updateResearchTable();
  evidenceStatusLabel_->setText(
      tr("复测记录已保存；只有人工关联实测记录后才能验证通过。"));
}

void AircraftKnowledgeWidget::advanceSelectedIssue() {
  AircraftRecord* aircraft = currentAircraft();
  const QString issue_id = selectedResearchId();
  if (aircraft == nullptr || !project_ ||
      selectedResearchType() != tr("问题")) {
    QMessageBox::information(
        this, tr("请选择问题"), tr("请在记录表中选择一条问题记录。"));
    return;
  }
  IssueRecord* issue = nullptr;
  for (IssueRecord& value : aircraft->issues) {
    if (value.id == issue_id) {
      issue = &value;
      break;
    }
  }
  if (issue == nullptr) return;
  QStringList targets;
  if (issue->status == QStringLiteral("待复核")) {
    targets.append(QStringLiteral("已复核待验证"));
  } else if (issue->status == QStringLiteral("已复核待验证")) {
    targets = {QStringLiteral("验证通过"), QStringLiteral("验证未通过")};
  } else if (issue->status == QStringLiteral("验证未通过")) {
    targets.append(QStringLiteral("已复核待验证"));
  } else {
    QMessageBox::information(
        this, tr("状态不能自动推进"),
        tr("当前状态“%1”不是可识别的待复核状态。").arg(issue->status));
    return;
  }
  bool ok = false;
  const QString target = QInputDialog::getItem(
      this, tr("人工状态变更"), tr("目标状态："), targets, 0, false, &ok);
  if (!ok) return;
  const QString note = QInputDialog::getMultiLineText(
      this, tr("人工状态变更"), tr("复核说明："), {}, &ok);
  if (!ok) return;
  QString error;
  if (!ProjectStore::transitionIssue(
          *project_, project_->root_path, aircraft->id, issue_id, target,
          note, error)) {
    QMessageBox::warning(this, tr("状态变更未完成"), error);
    return;
  }
  updateResearchTable();
  evidenceStatusLabel_->setText(
      tr("问题状态已由用户变更为“%1”。AI 不会自动晋升经验。").arg(target));
}

void AircraftKnowledgeWidget::undoSelectedIssueStatus() {
  AircraftRecord* aircraft = currentAircraft();
  const QString issue_id = selectedResearchId();
  if (aircraft == nullptr || !project_ ||
      selectedResearchType() != tr("问题")) {
    return;
  }
  QString error;
  if (!ProjectStore::undoIssueStatus(
          *project_, project_->root_path, aircraft->id, issue_id, error)) {
    QMessageBox::information(this, tr("无法撤销"), error);
    return;
  }
  updateResearchTable();
  evidenceStatusLabel_->setText(tr("已由用户撤销最近一次问题状态变更。"));
}

void AircraftKnowledgeWidget::locateSelectedEvidence() {
  const QString type = selectedResearchType();
  const QString id = selectedResearchId();
  const AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr || type.isEmpty() || id.isEmpty()) {
    return;
  }
  if (type == tr("证据")) {
    for (const EvidenceRecord& evidence : aircraft->evidence) {
      if (evidence.id != id) continue;
      QFile file(
          QDir(project_->root_path)
              .filePath(evidence.report_path));
      if (file.open(QIODevice::ReadOnly)) {
        evidencePreview_->setMarkdown(
            QString::fromUtf8(file.readAll()));
      } else {
        evidencePreview_->setMarkdown(
            tr("证据报告缺失：`%1`").arg(evidence.report_path));
      }
      if (evidence.result.contains(QStringLiteral("series"))) {
        evidencePlot_->setEvidence(evidence.result);
      }
      evidenceStatusLabel_->setText(
          tr("已定位证据 %1；状态：%2").arg(id, evidence.review_status));
      return;
    }
  }
  if (type == tr("问题")) {
    for (const IssueRecord& issue : aircraft->issues) {
      if (issue.id != id) continue;
      evidencePreview_->setMarkdown(
          tr("### 问题：%1\n\n- 状态：%2\n- 观测：%3\n- 假设：%4\n"
             "- 支持证据：%5\n- 反对证据：%6\n- 修改：%7\n- 复测：%8\n\n"
             "人工状态历史：\n\n```json\n%9\n```")
              .arg(
                  issue.title, issue.status,
                  issue.observation.isEmpty() ? tr("待补充")
                                               : issue.observation,
                  issue.hypothesis.isEmpty() ? tr("待补充")
                                             : issue.hypothesis,
                  issue.supporting_evidence_ids.join(QStringLiteral(", ")),
                  issue.opposing_evidence_ids.join(QStringLiteral(", ")),
                  issue.modification_ids.join(QStringLiteral(", ")),
                  issue.retest_ids.join(QStringLiteral(", ")),
                  QString::fromUtf8(
                      QJsonDocument(issue.status_history)
                          .toJson(QJsonDocument::Indented))));
      return;
    }
  }
  evidencePreview_->setMarkdown(
      tr("### 选中记录\n\n- 类型：%1\n- 稳定 ID：`%2`\n\n"
         "该记录已保存在 project.json；可在 Markdown 与记录表中交叉检索。")
          .arg(type, id));
}

void AircraftKnowledgeWidget::showPj4HostCatalog() {
  if (!pj4_data_ || !pj4_data_->available()) {
    evidencePreview_->setMarkdown(
        tr("### PJ4 宿主通道不可用\n\n%1")
            .arg(pj4_data_ ? pj4_data_->description()
                           : tr("知识库未收到 CustomWidgetDockWidget 宿主桥")));
    if (researchTab_) {
      ui_->contentTabs->setCurrentWidget(researchTab_);
    }
    return;
  }
  const QJsonObject catalog = pj4_data_->catalog();
  if (!catalog.value(QStringLiteral("ok")).toBool(false)) {
    evidencePreview_->setMarkdown(
        tr("### PJ4 宿主目录读取失败\n\n```json\n%1\n```")
            .arg(QString::fromUtf8(
                QJsonDocument(catalog).toJson(QJsonDocument::Indented))));
    return;
  }
  QSet<QString> registered_paths;
  const AircraftRecord* aircraft = currentAircraft();
  if (aircraft != nullptr && project_) {
    for (const LogReference& log : aircraft->logs) {
      const QString path =
          ProjectStore::resolveLogPath(project_->root_path, log);
      if (!path.isEmpty()) {
        registered_paths.insert(
            QFileInfo(path).canonicalFilePath().isEmpty()
                ? QFileInfo(path).absoluteFilePath()
                : QFileInfo(path).canonicalFilePath());
      }
    }
  }
  QString markdown = tr(
      "### PJ4 datastore 诊断\n\n- 后端：`pj4_datastore`\n"
      "- 宿主入口：`CustomWidgetDockWidget::pj4DatasetSources`\n"
      "- 自动加载：关闭\n\n");
  int shown_datasets = 0;
  for (const QJsonValue& dataset_value :
       catalog.value(QStringLiteral("datasets")).toArray()) {
    const QJsonObject dataset = dataset_value.toObject();
    const QString source_path =
        dataset.value(QStringLiteral("source_path")).toString();
    const QFileInfo source_info(source_path);
    const QString normalized =
        source_info.canonicalFilePath().isEmpty()
            ? source_info.absoluteFilePath()
            : source_info.canonicalFilePath();
    const bool registered = registered_paths.contains(normalized);
    markdown += tr("#### %1\n\n- Dataset ID：`%2`\n- 来源：%3\n"
                   "- 已登记到当前飞机：%4\n- 时长：%5 s\n- 字段数：%6\n\n")
                    .arg(
                        dataset.value(QStringLiteral("display_name")).toString(),
                        QString::number(static_cast<qint64>(
                            dataset.value(QStringLiteral("dataset_id"))
                                .toDouble())),
                        dataset.value(QStringLiteral("source_name")).toString(),
                        registered ? tr("是") : tr("否"),
                        QString::number(
                            dataset.value(QStringLiteral("duration_s"))
                                .toDouble(),
                            'f', 3),
                        QString::number(
                            dataset.value(QStringLiteral("fields"))
                                .toArray()
                                .size()));
    ++shown_datasets;
  }
  if (shown_datasets == 0) {
    markdown += tr(
        "未发现已加载数据集。可能尚未在 PJ4 中打开日志，"
        "或当前飞机没有登记对应文件。\n");
  }
  markdown += tr(
      "\n> 本诊断直接读取 PJ4 SessionManager/CatalogModel/DataReader；"
      "没有使用独立 BIN 文件解析。\n");
  evidencePreview_->setMarkdown(markdown);
  ui_->contentTabs->setCurrentWidget(researchTab_);
}

void AircraftKnowledgeWidget::diagnosePj4HostWindow() {
  if (!pj4_data_ || !pj4_data_->available()) {
    showPj4HostCatalog();
    return;
  }
  const AircraftRecord* aircraft = currentAircraft();
  if (aircraft == nullptr || !project_) {
    return;
  }
  const QJsonObject catalog = pj4_data_->catalog();
  if (!catalog.value(QStringLiteral("ok")).toBool(false)) {
    evidencePreview_->setMarkdown(
        tr("PJ4 宿主目录不可用：%1")
            .arg(catalog.value(QStringLiteral("error"))
                     .toObject()
                     .value(QStringLiteral("message"))
                     .toString()));
    return;
  }
  QStringList dataset_labels;
  QJsonArray datasets;
  for (const QJsonValue& dataset_value :
       catalog.value(QStringLiteral("datasets")).toArray()) {
    const QJsonObject dataset = dataset_value.toObject();
    const QString source_path =
        dataset.value(QStringLiteral("source_path")).toString();
    bool registered = false;
    for (const LogReference& log : aircraft->logs) {
      const QString log_path =
          ProjectStore::resolveLogPath(project_->root_path, log);
      if (!source_path.isEmpty() && !log_path.isEmpty() &&
          QFileInfo(source_path).canonicalFilePath() ==
              QFileInfo(log_path).canonicalFilePath()) {
        registered = true;
        break;
      }
    }
    if (registered) {
      dataset_labels.append(
          tr("%1 (%2)")
              .arg(
                  dataset.value(QStringLiteral("display_name")).toString(),
                  dataset.value(QStringLiteral("source_name")).toString()));
      datasets.append(dataset);
    }
  }
  if (datasets.isEmpty()) {
    evidencePreview_->setMarkdown(
        tr("### dataset_not_loaded\n\n当前飞机没有已加载到 PJ4 的关联日志。"
           "请在 PJ4 中打开日志后重试；本地入口不会自动解析文件冒充宿主数据。"));
    return;
  }
  bool ok = false;
  const QString dataset_label = QInputDialog::getItem(
      this, tr("PJ4 宿主窗口"), tr("选择已加载数据集："),
      dataset_labels, 0, false, &ok);
  if (!ok) {
    return;
  }
  const int dataset_index = dataset_labels.indexOf(dataset_label);
  if (dataset_index < 0) {
    return;
  }
  const QJsonObject dataset = datasets[dataset_index].toObject();
  QStringList field_labels;
  QJsonArray field_items;
  for (const QJsonValue& field_value :
       dataset.value(QStringLiteral("fields")).toArray()) {
    const QJsonObject field = field_value.toObject();
    field_labels.append(
        tr("%1 | %2 | %3")
            .arg(
                field.value(QStringLiteral("topic")).toString(),
                field.value(QStringLiteral("field_path")).toString(),
                field.value(QStringLiteral("unit")).toString()));
    field_items.append(field);
  }
  if (field_items.isEmpty()) {
    evidencePreview_->setMarkdown(tr("该 PJ4 dataset 没有标量字段。"));
    return;
  }
  const QString field_label = QInputDialog::getItem(
      this, tr("PJ4 宿主窗口"), tr("选择字段："), field_labels, 0, false,
      &ok);
  if (!ok) {
    return;
  }
  const int field_index = field_labels.indexOf(field_label);
  if (field_index < 0) {
    return;
  }
  const QJsonObject field = field_items[field_index].toObject();
  const double duration =
      dataset.value(QStringLiteral("duration_s")).toDouble();
  const double t0 = QInputDialog::getDouble(
      this, tr("PJ4 宿主窗口"), tr("起点（文件首个 TimeUS 相对秒）："), 0.0, 0.0,
      std::max(0.0, duration), 6, &ok);
  if (!ok) {
    return;
  }
  const double t1 = QInputDialog::getDouble(
      this, tr("PJ4 宿主窗口"), tr("终点（文件首个 TimeUS 相对秒）："),
      std::min(duration, t0 + 5.0), t0, std::max(duration, t0 + 0.001), 6,
      &ok);
  if (!ok) {
    return;
  }
  const qint64 dataset_id = static_cast<qint64>(
      dataset.value(QStringLiteral("dataset_id")).toDouble());
  const QString field_key =
      field.value(QStringLiteral("field_key")).toString();
  QJsonObject response =
      pj4_data_->readWindow(dataset_id, field_key, t0, t1, 1000);
  if (!response.value(QStringLiteral("ok")).toBool(false)) {
    evidencePreview_->setMarkdown(
        tr("### PJ4 宿主读取失败\n\n- 错误码：`%1`\n- 说明：%2")
            .arg(
                response.value(QStringLiteral("error"))
                    .toObject()
                    .value(QStringLiteral("code"))
                    .toString(),
                response.value(QStringLiteral("error"))
                    .toObject()
                    .value(QStringLiteral("message"))
                    .toString()));
    return;
  }
  QJsonObject plot_response = response;
  plot_response.insert(
      QStringLiteral("series"),
      QJsonArray{QJsonObject{
          {"signal_id", field_key},
          {"unit", response.value(QStringLiteral("unit"))},
          {"points", response.value(QStringLiteral("points"))},
          {"raw_count", response.value(QStringLiteral("raw_sample_count"))},
          {"returned_count",
           response.value(QStringLiteral("returned_count"))},
          {"downsampled", response.value(QStringLiteral("truncated"))},
      }});
  evidencePlot_->setEvidence(plot_response);
  evidencePreview_->setMarkdown(
      tr("### PJ4 datastore 本地窗口\n\n```json\n%1\n```\n\n"
         "> 数据来源：pj4_datastore，不是独立文件解析。")
          .arg(QString::fromUtf8(
              QJsonDocument(response).toJson(QJsonDocument::Indented))));
  evidenceStatusLabel_->setText(
      tr("PJ4 宿主本地读取成功；dataset=%1，字段=%2")
          .arg(QString::number(dataset_id), field_key));
}

void AircraftKnowledgeWidget::onAssistantSaveRequested(
    const ai::AssistantDraftRecord& draft) {
  if (!maybeSaveCurrent()) {
    ui_->assistantPanel->saveCancelled(
        tr("保存已取消；当前飞机档案和助手记录均未写入。"));
    return;
  }
  QString output_directory;
  QString error;
  if (!ai::saveAssistantRecord(draft, output_directory, error)) {
    ui_->assistantPanel->saveFailed(error);
    return;
  }

  if (project_ && currentAircraft() &&
      QFileInfo(project_->root_path).absoluteFilePath() ==
          QFileInfo(draft.context.project_root).absoluteFilePath() &&
      currentAircraft()->id == draft.context.aircraft_id) {
    QString document;
    if (!ProjectStore::loadAircraftDocument(
            *project_, *currentAircraft(), document, error)) {
      ui_->assistantPanel->saveFailed(error);
      return;
    }
    {
      const QSignalBlocker blocker(ui_->markdownEditor);
      ui_->markdownEditor->setPlainText(document);
    }
    source_text_ = document;
    dirty_ = false;
    recovery_timer_.stop();
    (void)ProjectStore::clearRecoveryDraft(
        project_->root_path, *currentAircraft());
    updatePreview();
    updateActions();
    ui_->assistantPanel->refreshContext();
  }
  updateStatus(tr("AI 辅助分析记录已保存：%1").arg(output_directory));
  ui_->assistantPanel->saveSucceeded(output_directory);
}

ai::AssistantContext AircraftKnowledgeWidget::assistantContext() const {
  ai::AssistantContext context;
  const AircraftRecord* aircraft = currentAircraft();
  if (!project_ || aircraft == nullptr) {
    return context;
  }
  context.project_id = project_->project_id;
  context.project_root = QFileInfo(project_->root_path).absoluteFilePath();
  context.project_name = project_->name;
  context.aircraft_id = aircraft->id;
  context.aircraft_name = aircraft->name;
  context.document_relative_path = aircraft->document;
  context.document_text = ui_->markdownEditor->toPlainText();
  context.logs = aircraft->logs;
  context.configurations = aircraft->configurations;
  context.sorties = aircraft->sorties;
  context.evidence = aircraft->evidence;
  context.issues = aircraft->issues;
  context.modifications = aircraft->modifications;
  context.retests = aircraft->retests;
  context.pj4_data = pj4_data_;
  if (project_) {
    QString workflow_error;
    context.workflow_index = WorkflowCatalog::indexJson(
        WorkflowCatalog::loadAll(project_->root_path, workflow_error));
  }
  return context;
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
  if (researchTable_) {
    researchTable_->setRowCount(0);
  }
  if (!project_) {
    ui_->projectPathLabel->setText(tr("尚未打开项目"));
    clearEditor(tr("请新建或打开一个项目。"));
    ui_->assistantPanel->refreshContext();
    refreshWorkflowCombo();
    updateResearchTable();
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
  ui_->assistantPanel->refreshContext();
  refreshWorkflowCombo();
  updateResearchTable();
  updateActions();
}

void AircraftKnowledgeWidget::clearEditor(const QString& message) {
  const QSignalBlocker blocker(ui_->markdownEditor);
  ui_->markdownEditor->clear();
  ui_->markdownEditor->setPlaceholderText(message);
  ui_->markdownPreview->setPlainText(message);
  ui_->aircraftTitleLabel->setText(tr("请选择或新建飞机"));
  ui_->logTable->setRowCount(0);
  if (researchTable_) {
    researchTable_->setRowCount(0);
  }
  current_aircraft_ = -1;
  dirty_ = false;
  ui_->assistantPanel->refreshContext();
  refreshWorkflowCombo();
  updateResearchState();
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
  const int log_row = selectedLogRow();
  ui_->relinkLogButton->setEnabled(has_aircraft && log_row >= 0);
  ui_->removeLogButton->setEnabled(has_aircraft && log_row >= 0);
  ui_->saveButton->setText(dirty_ ? tr("保存 *") : tr("保存"));
  updateAnalysisState();
  updateResearchState();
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
  ui_->assistantPanel->refreshContext();
  updateLogSourceStatus();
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
