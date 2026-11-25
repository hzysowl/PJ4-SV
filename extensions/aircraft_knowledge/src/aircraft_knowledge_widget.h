#pragma once
// SPDX-License-Identifier: MPL-2.0

#include <QJsonObject>
#include <QTimer>
#include <QWidget>

#include <memory>
#include <optional>

#include "analysis_runner.h"
#include "assistant_panel.h"
#include "log_evidence_runner.h"
#include "project_store.h"

class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;
class QTextBrowser;

QT_BEGIN_NAMESPACE
namespace Ui {
class AircraftKnowledgeWidget;
}
QT_END_NAMESPACE

namespace aircraft_knowledge {

class LogEvidencePlot;

/// Main knowledge-base panel created by the Widget plugin. It owns its project
/// view state; the project files remain ordinary user files outside the
/// installation tree.
class AircraftKnowledgeWidget final : public QWidget {
  Q_OBJECT

 public:
  explicit AircraftKnowledgeWidget(QWidget* parent = nullptr);
  ~AircraftKnowledgeWidget() override;

  void setPj4DataProvider(std::shared_ptr<Pj4DataProvider> provider);

  /// Persists only panel routing (project folder, selected aircraft and tab).
  /// Aircraft content remains in the project's Markdown files.
  [[nodiscard]] QJsonObject stateJson() const;
  /// Applies a layout state. Safe before/after constructor completion; a missing
  /// project is reported without discarding the state or creating files.
  bool restoreState(const QJsonObject& state, QString& error);
  /// Flushes the current dirty editor to the crash-recovery draft.
  void flushRecoveryDraft();
  [[nodiscard]] bool hasUnsavedChanges() const {
    return dirty_;
  }

 protected:
  void closeEvent(QCloseEvent* event) override;

 private:
  void connectUi();
  void setProject(std::optional<Project> project, const QString& requested_aircraft_id = {});
  void clearEditor(const QString& message);
  bool maybeSaveCurrent();
  bool saveCurrent(bool notify_success);
  bool loadCurrentAircraft(int row, bool force = false);
  void createProject();
  void openProject();
  void openDemoProject();
  void createAircraft();
  void addIssue();
  void addLog();
  void relinkSelectedLog();
  void removeSelectedLog();
  void loadSelectedLogInPj4();
  void updateLogSourceStatus();
  void startAnalysis(AnalysisAction action);
  void cancelAnalysis();
  bool saveAnalysisResult();
  void onAnalysisFinished(const AnalysisOutcome& outcome);
  void onAssistantSaveRequested(const ai::AssistantDraftRecord& draft);
  void setupResearchTab();
  void refreshWorkflowCombo();
  void updateResearchTable();
  void updateResearchState();
  void runSelectedWorkflow();
  void saveEvidenceResult();
  void locateSelectedEvidence();
  void showPj4HostCatalog();
  void diagnosePj4HostWindow();
  void showAssistantEvidenceWindow(const QJsonObject& response);
  void setEvidenceResponse(const QJsonObject& response);
  void addConfigurationRecord();
  void addSortieRecord();
  void addStructuredIssue(IssueRecord issue);
  void addModificationRecord();
  void addRetestRecord();
  void advanceSelectedIssue();
  void undoSelectedIssueStatus();
  bool appendMarkdownAndSave(const QString& markdown);
  [[nodiscard]] QString selectedResearchType() const;
  [[nodiscard]] QString selectedResearchId() const;
  void onEvidenceFinished(const EvidenceOutcome& outcome);
  [[nodiscard]] ai::AssistantContext assistantContext() const;
  void updateAnalysisState();
  [[nodiscard]] int selectedLogRow() const;
  const LogReference* selectedLog() const;
  void filterAircraft(const QString& text);
  void updatePreview();
  void updateActions();
  void updateLogTable();
  void updateStatus(const QString& text);
  void scheduleRecoverySave();
  void onSelectionChanged();
  AircraftRecord* currentAircraft();
  const AircraftRecord* currentAircraft() const;
  [[nodiscard]] int currentRow() const;
  [[nodiscard]] bool copyEmbeddedDemoProject(const QString& destination, QString& error) const;

  std::unique_ptr<Ui::AircraftKnowledgeWidget> ui_;
  std::unique_ptr<AnalysisRunner> analysis_runner_;
  std::unique_ptr<LogEvidenceRunner> evidence_runner_;
  std::shared_ptr<Pj4DataProvider> pj4_data_;
  QTimer recovery_timer_;
  std::optional<Project> project_;
  std::optional<AnalysisOutcome> last_analysis_;
  std::optional<EvidenceOutcome> last_evidence_;
  QWidget* researchTab_ = nullptr;
  QComboBox* workflowCombo_ = nullptr;
  QPushButton* runWorkflowButton_ = nullptr;
  QPushButton* saveEvidenceButton_ = nullptr;
  QPushButton* locateEvidenceButton_ = nullptr;
  QLabel* evidenceStatusLabel_ = nullptr;
  QTableWidget* researchTable_ = nullptr;
  QTextBrowser* evidencePreview_ = nullptr;
  LogEvidencePlot* evidencePlot_ = nullptr;
  bool evidence_saved_ = false;
  int current_aircraft_ = -1;
  bool dirty_ = false;
  bool switching_aircraft_ = false;
  bool analysis_saved_ = false;
  QString source_text_;
};

}  // namespace aircraft_knowledge
