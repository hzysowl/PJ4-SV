// SPDX-License-Identifier: MPL-2.0

#include "assistant_panel.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTextDocument>
#include <QToolButton>
#include <QUuid>

#include "assistant_settings.h"
#include "assistant_settings_dialog.h"
#include "assistant_source_status.h"
#include "ui_assistant_panel.h"

#include <algorithm>

namespace aircraft_knowledge::ai {
namespace {

QString escapedUserText(QString text) {
  text.replace(QStringLiteral("&"), QStringLiteral("&amp;"));
  text.replace(QStringLiteral("<"), QStringLiteral("&lt;"));
  text.replace(QStringLiteral(">"), QStringLiteral("&gt;"));
  return text;
}

}  // namespace

AssistantPanel::AssistantPanel(QWidget* parent)
    : QWidget(parent), ui_(std::make_unique<Ui::AssistantPanel>()) {
  ui_->setupUi(this);
  ui_->assistantSplitter->setStretchFactor(0, 3);
  ui_->assistantSplitter->setStretchFactor(1, 2);
  ui_->assistantSplitter->setSizes(last_splitter_sizes_);
  ui_->assistantExecutionTree->setColumnWidth(0, 300);
  ui_->assistantOutputSidebar->setMaximumWidth(520);
  QFont readable_font = QApplication::font();
  readable_font.setPointSizeF(
      std::max(10.0, readable_font.pointSizeF()));
  setFont(readable_font);
  ui_->assistantConversationView->document()->setDefaultFont(readable_font);
  ui_->assistantDraftPreview->document()->setDefaultFont(readable_font);
  ui_->assistantSourceDetail->document()->setDefaultFont(readable_font);
  ui_->assistantExecutionDetail->document()->setDefaultFont(readable_font);
  loadStoredSettings();
  connectUi();
  updateSidebarVisibility();
  updateActionState();
}

AssistantPanel::~AssistantPanel() = default;

void AssistantPanel::setContextProvider(ContextProvider provider) {
  context_provider_ = std::move(provider);
  refreshContext();
}

QJsonObject AssistantPanel::stateJson() const {
  QJsonArray sizes;
  for (int size : last_splitter_sizes_) {
    sizes.append(size);
  }
  return {
      {QStringLiteral("scope_expanded"),
       ui_->assistantScopeToggleButton->isChecked()},
      {QStringLiteral("sidebar_visible"),
       ui_->assistantSidebarToggleButton->isChecked()},
      {QStringLiteral("splitter_sizes"), sizes},
      {QStringLiteral("message_id"), current_message_id_},
  };
}

bool AssistantPanel::restoreState(
    const QJsonObject& state, QString& error) {
  error.clear();
  const QJsonArray sizes = state.value(QStringLiteral("splitter_sizes")).toArray();
  if (sizes.size() == 2) {
    last_splitter_sizes_ = {sizes[0].toInt(), sizes[1].toInt()};
    ui_->assistantSplitter->setSizes(last_splitter_sizes_);
  }
  ui_->assistantScopeToggleButton->setChecked(
      state.value(QStringLiteral("scope_expanded")).toBool(false));
  ui_->assistantSidebarToggleButton->setChecked(
      state.value(QStringLiteral("sidebar_visible")).toBool(true));
  const QString message_id =
      state.value(QStringLiteral("message_id")).toString();
  if (!message_id.isEmpty()) {
    selectTurn(message_id);
  }
  updateSidebarVisibility();
  return true;
}

void AssistantPanel::loadStoredSettings() {
  settings_ = AssistantSettingsStore::loadApiSettings();
  QString credential_error;
  session_api_key_ = AssistantSettingsStore::loadApiKey(credential_error);
  if (!credential_error.isEmpty()) {
    ui_->assistantStateLabel->setText(credential_error);
  }
  ui_->assistantModelSummaryLabel->setText(
      QStringLiteral("模型：%1").arg(settings_.model));
}

void AssistantPanel::connectUi() {
  connect(
      ui_->assistantSettingsButton, &QPushButton::clicked, this,
      &AssistantPanel::openSettings);
  connect(
      ui_->assistantScopeToggleButton, &QToolButton::toggled, this,
      [this](bool expanded) {
        ui_->assistantScopePreview->setVisible(expanded);
        ui_->assistantScopeToggleButton->setArrowType(
            expanded ? Qt::DownArrow : Qt::RightArrow);
      });
  connect(
      ui_->assistantSidebarToggleButton, &QToolButton::toggled, this,
      &AssistantPanel::updateSidebarVisibility);
  connect(
      ui_->assistantSplitter, &QSplitter::splitterMoved, this,
      [this]() {
        const QList<int> sizes = ui_->assistantSplitter->sizes();
        if (sizes.size() == 2 && sizes[0] > 0 && sizes[1] > 0) {
          last_splitter_sizes_ = sizes;
        }
      });
  connect(
      ui_->newAssistantSessionButton, &QPushButton::clicked, this,
      &AssistantPanel::startNewSession);
  connect(
      ui_->assistantSendButton, &QPushButton::clicked, this,
      &AssistantPanel::sendPrompt);
  connect(
      ui_->assistantStopButton, &QPushButton::clicked, this,
      &AssistantPanel::stopRequest);
  connect(
      ui_->assistantSaveDraftButton, &QPushButton::clicked, this,
      &AssistantPanel::requestSave);
  connect(
      ui_->assistantDraftEdit, &QPlainTextEdit::textChanged, this,
      &AssistantPanel::updateDraftFromEditor);
  connect(
      ui_->assistantCopyDraftButton, &QPushButton::clicked, this,
      [this]() {
        QApplication::clipboard()->setText(
            ui_->assistantDraftEdit->toPlainText());
        ui_->assistantStateLabel->setText(QStringLiteral("已复制原始 Markdown"));
      });
  connect(
      ui_->assistantTurnSelector,
      qOverload<int>(&QComboBox::currentIndexChanged), this,
      [this](int index) {
        if (updating_turn_selector_ || index < 0) {
          return;
        }
        const QString message_id =
            ui_->assistantTurnSelector->itemData(index).toString();
        selectTurn(message_id);
      });
  connect(
      ui_->assistantPromptEdit, &QPlainTextEdit::textChanged, this,
      [this]() {
        if (!controller_ || !controller_->isRunning()) {
          updateScopePreview(
              ui_->assistantPromptEdit->toPlainText());
        }
      });
  connect(
      ui_->assistantSourcesList, &QListWidget::currentRowChanged, this,
      [this](int row) {
        if (row < 0 || row >= ui_->assistantSourcesList->count()) {
          ui_->assistantSourceDetail->clear();
          return;
        }
        const QString excerpt =
            ui_->assistantSourcesList->item(row)->data(Qt::UserRole).toString();
        ui_->assistantSourceDetail->setPlainText(excerpt);
      });
  connect(
      ui_->assistantExecutionTree, &QTreeWidget::currentItemChanged, this,
      [this](QTreeWidgetItem* current, QTreeWidgetItem*) {
        if (current != nullptr) {
          ui_->assistantExecutionDetail->setPlainText(
              current->data(0, Qt::UserRole).toString());
        }
      });
  connect(
      ui_->assistantForceRefreshCheckBox, &QCheckBox::toggled, this,
      [this](bool checked) {
        if (controller_) {
          controller_->setForceRefresh(checked);
        }
      });
}

void AssistantPanel::refreshContext() {
  if (context_provider_) {
    AssistantContext context = context_provider_();
    if (context.project_id.isEmpty() || context.aircraft_id.isEmpty()) {
      current_context_.reset();
    } else {
      current_context_ = std::move(context);
    }
  } else {
    current_context_.reset();
  }
  if (current_context_) {
    int available_logs = 0;
    for (const LogReference& log : current_context_->logs) {
      const QString path =
          ProjectStore::resolveLogPath(current_context_->project_root, log);
      if (!path.isEmpty() && QFileInfo(path).isFile()) {
        ++available_logs;
      }
    }
    ui_->assistantAircraftSummaryLabel->setText(
        tr("飞机：%1").arg(current_context_->aircraft_name));
    ui_->assistantLogSummaryLabel->setText(
        tr("日志：%1/%2 可用 · PJ4：%3")
            .arg(available_logs)
            .arg(current_context_->logs.size())
            .arg(
                current_context_->pj4_data &&
                        current_context_->pj4_data->available()
                    ? tr("已连接")
                    : tr("未绑定")));
  } else {
    ui_->assistantAircraftSummaryLabel->setText(tr("飞机：—"));
    ui_->assistantLogSummaryLabel->setText(tr("日志：0 · PJ4：未绑定"));
  }
  ui_->assistantModelSummaryLabel->setText(
      tr("模型：%1%2 · 工具≤%3 轮")
          .arg(
              settings_.model.isEmpty() ? tr("未配置") : settings_.model,
              effectiveApiKey().isEmpty() ? tr("（无 Key）") : QString())
          .arg(settings_.max_tool_rounds));
  if (controller_) {
    const bool matches = sessionMatchesCurrent();
    ui_->assistantOwnerLabel->setText(
        matches ? tr("会话已绑定")
                : tr("原会话：%1（当前：%2）")
                      .arg(
                          controller_->context().aircraft_name,
                          current_context_ ? current_context_->aircraft_name
                                           : tr("无")));
  } else if (current_context_) {
    ui_->assistantOwnerLabel->setText(
        tr("尚未新建会话"));
  } else {
    ui_->assistantOwnerLabel->setText(tr("尚未打开飞机档案"));
  }
  updateActionState();
}

void AssistantPanel::openSettings() {
  if (controller_ && controller_->isRunning()) {
    QMessageBox::information(
        this, tr("助手正在运行"), tr("请先停止当前请求，再修改 API 设置。"));
    return;
  }
  AssistantSettingsDialog dialog(settings_, effectiveApiKey(), this);
  if (dialog.exec() != QDialog::Accepted) {
    return;
  }
  settings_ = dialog.settings();
  session_api_key_ = dialog.apiKey();
  controller_.reset();
  startNewSession();
  ui_->assistantStateLabel->setText(
      QStringLiteral("API 设置已保存；Key 后端：%1")
          .arg(AssistantSettingsStore::credentialBackend()));
}

void AssistantPanel::startNewSession() {
  if (controller_ && controller_->isRunning()) {
    QMessageBox::information(
        this, tr("助手正在运行"), tr("请先停止当前请求，再新建会话。"));
    return;
  }
  refreshContext();
  if (!current_context_) {
    QMessageBox::information(
        this, tr("尚未选择飞机"), tr("请先打开项目并选择一架飞机。"));
    return;
  }
  controller_.reset();
  controller_ = std::make_unique<AssistantController>(
      *current_context_, settings_, effectiveApiKey());
  controller_->setForceRefresh(
      ui_->assistantForceRefreshCheckBox->isChecked());
  connect(
      controller_.get(), &AssistantController::messageAdded, this,
      &AssistantPanel::onMessageAdded);
  connect(
      controller_.get(), &AssistantController::completed, this,
      &AssistantPanel::onCompleted);
  connect(
      controller_.get(), &AssistantController::stateChanged, this,
      &AssistantPanel::onStateChanged);
  connect(
      controller_.get(), &AssistantController::showWindowRequested, this,
      &AssistantPanel::showWindowRequested);

  conversation_markdown_.clear();
  last_result_.reset();
  pending_draft_.reset();
  draft_saved_ = false;
  turns_.clear();
  current_message_id_.clear();
  {
    const QSignalBlocker blocker(ui_->assistantTurnSelector);
    ui_->assistantTurnSelector->clear();
  }
  ui_->assistantConversationView->setMarkdown(
      tr("会话已绑定 **%1 / %2**。助手只能访问当前飞机已登记的日志、档案和报告。")
          .arg(current_context_->project_name, current_context_->aircraft_name));
  ui_->assistantDraftEdit->clear();
  ui_->assistantDraftPreview->clear();
  ui_->assistantSourcesList->clear();
  ui_->assistantSourceDetail->clear();
  ui_->assistantSourceStateLabel->setText(tr("尚无来源"));
  ui_->assistantExecutionTree->clear();
  ui_->assistantExecutionDetail->clear();
  ui_->assistantTurnMetaLabel->setText(tr("尚无回答"));
  ui_->assistantCopyDraftButton->setEnabled(false);
  ui_->assistantProgress->setVisible(false);
  ui_->assistantStateLabel->setText(
      effectiveApiKey().isEmpty()
          ? tr("等待配置 DeepSeek API Key")
          : tr("会话已新建，等待提问"));
  refreshContext();
}

bool AssistantPanel::ensureSession() {
  refreshContext();
  if (!current_context_) {
    QMessageBox::information(
        this, tr("尚未选择飞机"), tr("请先打开项目并选择一架飞机。"));
    return false;
  }
  if (controller_ && controller_->isRunning() && !sessionMatchesCurrent()) {
    QMessageBox::information(
        this, tr("原会话仍在运行"),
        tr("当前选择已切换，但回复仍归属于原飞机。请停止原请求或等待完成。"));
    return false;
  }
  if (!controller_ || !sessionMatchesCurrent()) {
    startNewSession();
  }
  return controller_ != nullptr && sessionMatchesCurrent();
}

void AssistantPanel::sendPrompt() {
  const QString prompt = ui_->assistantPromptEdit->toPlainText().trimmed();
  if (prompt.isEmpty()) {
    QMessageBox::information(this, tr("问题为空"), tr("请输入本轮问题。"));
    return;
  }
  if (effectiveApiKey().isEmpty()) {
    QMessageBox::information(
        this, tr("尚未配置 API Key"),
        tr("请先打开“API 设置...”配置用户自己的 DeepSeek API Key。"
           "本地知识库和离线 SmartTune 分析不依赖 API。"));
    return;
  }
  if (!ensureSession()) {
    return;
  }
  last_result_.reset();
  pending_draft_.reset();
  draft_saved_ = false;
  updateScopePreview(prompt);
  if (!controller_->startTurn(prompt)) {
    updateActionState();
    return;
  }
  ui_->assistantPromptEdit->clear();
  ui_->assistantOutputTabs->setCurrentWidget(ui_->draftTab);
}

void AssistantPanel::stopRequest() {
  if (controller_) {
    controller_->cancel();
  }
}

void AssistantPanel::onMessageAdded(const ChatMessage& message) {
  if (message.role == QStringLiteral("user")) {
    QString text = escapedUserText(message.content);
    text.replace(u'\n', QStringLiteral("<br>"));
    appendConversation(
        tr("用户 · %1")
            .arg(controller_ ? controller_->currentMessageId().left(8)
                             : QString()),
        text);
  }
}

void AssistantPanel::onCompleted(const AssistantResult& result) {
  last_result_ = result;
  draft_saved_ = false;
  ui_->assistantProgress->setVisible(false);
  addTurn(result);
  if (result.cancelled) {
    appendConversation(tr("状态"), tr("本轮已取消，没有生成可保存草稿。"));
    ui_->assistantStateLabel->setText(tr("已取消"));
    updateActionState();
    return;
  }
  if (!result.success) {
    appendConversation(
        tr("助手失败"),
        escapedUserText(result.error.isEmpty() ? tr("未知错误") : result.error));
    ui_->assistantStateLabel->setText(tr("失败"));
    updateActionState();
    return;
  }
  appendConversation(
      tr("助手 · %1").arg(result.message_id.left(8)), result.content);
  ui_->assistantOutputTabs->setCurrentWidget(ui_->draftTab);
  ui_->assistantStateLabel->setText(
      result.truncated
          ? tr("回答被截断，草稿待人工确认")
          : result.has_unknown_citations
                ? tr("含未确认引用，草稿待人工复核")
                : result.has_unsupported_capability_claim
                      ? tr("含不可验证能力表述，草稿待人工复核")
                : tr("回答完成，草稿待人工确认"));
  updateActionState();
}

void AssistantPanel::onStateChanged(const QString& state) {
  ui_->assistantStateLabel->setText(state);
  const bool running = controller_ && controller_->isRunning();
  ui_->assistantProgress->setVisible(running);
  updateActionState();
}

void AssistantPanel::updateActionState() {
  const bool has_context = current_context_.has_value();
  const bool running = controller_ && controller_->isRunning();
  const bool matches = sessionMatchesCurrent();
  const AssistantTurnView* turn = currentTurn();
  const bool success = turn != nullptr && turn->result.success;
  const bool saved = turn != nullptr && turn->saved;
  ui_->assistantSendButton->setEnabled(has_context && !running);
  ui_->assistantStopButton->setEnabled(running);
  ui_->newAssistantSessionButton->setEnabled(!running);
  ui_->assistantSettingsButton->setEnabled(!running);
  ui_->assistantSaveDraftButton->setEnabled(
      success && matches && !running && !saved &&
      !ui_->assistantDraftEdit->toPlainText().trimmed().isEmpty());
  ui_->assistantCopyDraftButton->setEnabled(
      !ui_->assistantDraftEdit->toPlainText().isEmpty());
  ui_->assistantProgress->setVisible(running);
}

AssistantPanel::AssistantTurnView* AssistantPanel::currentTurn() {
  for (AssistantTurnView& turn : turns_) {
    if (turn.result.message_id == current_message_id_) {
      return &turn;
    }
  }
  return nullptr;
}

const AssistantPanel::AssistantTurnView* AssistantPanel::currentTurn() const {
  for (const AssistantTurnView& turn : turns_) {
    if (turn.result.message_id == current_message_id_) {
      return &turn;
    }
  }
  return nullptr;
}

void AssistantPanel::addTurn(const AssistantResult& result) {
  AssistantTurnView turn;
  turn.result = result;
  turn.draft = result.success && controller_
                   ? controller_->draftMarkdown(result)
                   : QString();
  for (AssistantTurnView& existing : turns_) {
    if (existing.result.message_id == result.message_id) {
      existing = turn;
      current_message_id_ = result.message_id;
      updateTurnOptions();
      selectTurn(current_message_id_);
      return;
    }
  }
  turns_.append(turn);
  current_message_id_ = result.message_id;
  updateTurnOptions();
  selectTurn(current_message_id_);
}

void AssistantPanel::updateTurnOptions() {
  const QSignalBlocker blocker(ui_->assistantTurnSelector);
  ui_->assistantTurnSelector->clear();
  for (int index = 0; index < turns_.size(); ++index) {
    const AssistantTurnView& turn = turns_[index];
    QString state = turn.result.success ? tr("完成")
                                         : turn.result.cancelled ? tr("取消")
                                                                 : tr("失败");
    if (turn.saved) {
      state += tr(" / 已保存");
    }
    QString question = turn.result.user_prompt.simplified();
    if (question.size() > 42) {
      question = question.left(42) + QStringLiteral("...");
    }
    ui_->assistantTurnSelector->addItem(
        QStringLiteral("%1. %2 · %3").arg(index + 1).arg(question, state),
        turn.result.message_id);
    if (turn.result.message_id == current_message_id_) {
      ui_->assistantTurnSelector->setCurrentIndex(index);
    }
  }
}

void AssistantPanel::selectTurn(const QString& message_id) {
  current_message_id_ = message_id;
  AssistantTurnView* turn = currentTurn();
  if (turn == nullptr) {
    return;
  }
  last_result_ = turn->result;
  draft_saved_ = turn->saved;
  ui_->assistantTurnMetaLabel->setText(
      tr("消息：`%1`\n提问：%2\n回答：%3\n状态：%4")
          .arg(
              turn->result.message_id,
              turn->result.started_at.toLocalTime().toString(
                  QStringLiteral("yyyy-MM-dd HH:mm:ss")),
              turn->result.completed_at.toLocalTime().toString(
                  QStringLiteral("yyyy-MM-dd HH:mm:ss")),
              turn->result.success ? tr("完成，待人工复核")
                                   : turn->result.cancelled ? tr("已取消")
                                                            : tr("失败")));
  updating_draft_ = true;
  ui_->assistantDraftEdit->setPlainText(turn->draft);
  updating_draft_ = false;
  if (turn->result.success) {
    ui_->assistantDraftPreview->setMarkdown(turn->draft);
  } else {
    ui_->assistantDraftPreview->setMarkdown(
        tr("### 该轮没有完成\n\n%1")
            .arg(turn->result.error.toHtmlEscaped()));
  }
  updateSources(turn->result.sources);
  updateExecutionTree(turn->result.execution_events);
  ui_->assistantCopyDraftButton->setEnabled(!turn->draft.isEmpty());
  ui_->assistantStateLabel->setText(
      turn->saved ? tr("该回答已保存")
                  : turn->result.success ? tr("正在查看待保存回答")
                                         : tr("正在查看未完成回答"));
  updateActionState();
}

void AssistantPanel::updateDraftFromEditor() {
  if (updating_draft_) {
    return;
  }
  AssistantTurnView* turn = currentTurn();
  if (turn != nullptr) {
    turn->draft = ui_->assistantDraftEdit->toPlainText();
    const bool was_saved = turn->saved;
    turn->saved = false;
    if (turn->result.success) {
      ui_->assistantDraftPreview->setMarkdown(turn->draft);
    }
    if (was_saved) {
      updateTurnOptions();
    }
  }
  updateActionState();
}

void AssistantPanel::updateSidebarVisibility() {
  const bool visible =
      ui_->assistantSidebarToggleButton->isChecked();
  ui_->assistantOutputSidebar->setMinimumWidth(visible ? 320 : 0);
  ui_->assistantOutputSidebar->setVisible(visible);
  if (visible) {
    ui_->assistantSplitter->setSizes(last_splitter_sizes_);
  }
  ui_->assistantSidebarToggleButton->setText(
      visible ? tr("收起侧栏") : tr("展开侧栏"));
}

bool AssistantPanel::sessionMatchesCurrent() const {
  if (!controller_ || !current_context_) {
    return false;
  }
  return controller_->context().project_id == current_context_->project_id &&
         QDir::cleanPath(controller_->context().project_root) ==
             QDir::cleanPath(current_context_->project_root) &&
         controller_->context().aircraft_id == current_context_->aircraft_id;
}

QString AssistantPanel::effectiveApiKey() const {
  return session_api_key_.trimmed();
}

void AssistantPanel::updateScopePreview(const QString& prompt) {
  refreshContext();
  const bool reuse_session = controller_ && sessionMatchesCurrent();
  const AssistantContext* scope_context =
      reuse_session
          ? &controller_->context()
          : current_context_
                ? &*current_context_
                : nullptr;
  if (scope_context == nullptr) {
    ui_->assistantScopePreview->setMarkdown(
        tr("尚未选择飞机，不能发送。"));
    return;
  }
  QString logs;
  int available = 0;
  for (const LogReference& log : scope_context->logs) {
    const QString path =
        ProjectStore::resolveLogPath(scope_context->project_root, log);
    if (!path.isEmpty() && QFileInfo(path).isFile()) {
      ++available;
    }
    logs += QStringLiteral("- %1（%2）\n")
                .arg(
                    log.title,
                    log.external ? tr("外部引用") : tr("项目内部"));
  }
  if (logs.isEmpty()) {
    logs = tr("- 当前飞机没有登记日志\n");
  }
  const int linked_report_count =
      scope_context->document_text.count(QStringLiteral("../analysis/"));
  ui_->assistantScopePreview->setMarkdown(
      tr("### 本轮发送范围\n\n"
         "- 项目：**%1**\n"
         "- 飞机：**%2**（`%3`）\n"
         "- 已登记日志：%4 条，可用 %5 条\n"
         "- 档案中历史分析链接：%6 个\n"
         "- 会话上文：%7 字符（随本轮请求发送）\n"
         "- 分析缓存策略：%10\n"
         "- 模型仅接收限量档案片段、报告摘要、日志标题/ID 和本地工具结果。\n"
         "- 不上传原始日志文件、绝对路径或无关飞机资料。\n\n"
         "### 日志索引\n\n%8\n"
         "### 本轮问题预览\n\n> %9")
          .arg(
              scope_context->project_name, scope_context->aircraft_name,
              scope_context->aircraft_id)
          .arg(scope_context->logs.size())
          .arg(available)
          .arg(linked_report_count)
          .arg(conversation_markdown_.size())
          .arg(logs, escapedUserText(prompt.left(1200)).replace(u'\n', QStringLiteral("\n> ")))
          .arg(
              ui_->assistantForceRefreshCheckBox->isChecked()
                  ? tr("强制重新计算，绕过已有报告缓存")
                  : tr("优先复用指纹、引擎版本和规则均匹配的已有报告")));
}

void AssistantPanel::appendConversation(
    const QString& role, const QString& markdown) {
  conversation_markdown_ +=
      QStringLiteral("\n\n### %1\n\n%2").arg(role, markdown);
  ui_->assistantConversationView->setMarkdown(conversation_markdown_);
  auto* bar = ui_->assistantConversationView->verticalScrollBar();
  bar->setValue(bar->maximum());
}

void AssistantPanel::updateSources(const QList<SourceRecord>& sources) {
  ui_->assistantSourcesList->clear();
  int valid_count = 0;
  int expired_count = 0;
  int unknown_count = 0;
  const QString source_project_root =
      controller_ ? controller_->context().project_root
                  : current_context_ ? current_context_->project_root
                                     : QString();
  for (const SourceRecord& source : sources) {
    QString validity_detail;
    const SourceValidity validity =
        !source_project_root.isEmpty()
            ? sourceValidity(
                  source_project_root, source, validity_detail)
            : SourceValidity::kUnknown;
    if (validity_detail.isEmpty()) {
      validity_detail = QStringLiteral("无法校验来源");
    }
    switch (validity) {
      case SourceValidity::kValid:
        ++valid_count;
        break;
      case SourceValidity::kExpired:
        ++expired_count;
        break;
      case SourceValidity::kUnknown:
        ++unknown_count;
        break;
    }
    auto* item = new QListWidgetItem(
        QStringLiteral("[%1] %2 · %3%4")
            .arg(
                source.id, source.title,
                sourceValidityLabel(validity),
                source.truncated ? tr("（已截断）") : QString()),
        ui_->assistantSourcesList);
    const QString detail =
        QStringLiteral(
            "%1\n\n状态：%2\n位置：%3\n运行 ID：%4\n内容版本：%5\n\n%6")
            .arg(
                source.title, validity_detail, source.locator,
                source.run_id.isEmpty() ? tr("不适用") : source.run_id,
                source.content_version.isEmpty() ? tr("未知")
                                                 : source.content_version,
                source.excerpt);
    item->setData(Qt::UserRole, detail);
    item->setToolTip(source.locator);
  }
  ui_->assistantSourceStateLabel->setText(
      tr("有效 %1；已过期 %2；未知 %3")
          .arg(valid_count)
          .arg(expired_count)
          .arg(unknown_count));
  if (ui_->assistantSourcesList->count() > 0) {
    ui_->assistantSourcesList->setCurrentRow(0);
  } else {
    ui_->assistantSourceStateLabel->setText(tr("尚无来源"));
    ui_->assistantSourceDetail->setPlainText(tr("本轮没有登记资料来源。"));
  }
}

void AssistantPanel::updateExecutionTree(
    const QList<ExecutionEvent>& events) {
  ui_->assistantExecutionTree->clear();
  for (const ExecutionEvent& event : events) {
    auto* item = new QTreeWidgetItem(ui_->assistantExecutionTree);
    QString status = event.status;
    if (event.cache_state == QStringLiteral("hit")) {
      status = tr("缓存命中");
    } else if (event.cache_state == QStringLiteral("forced")) {
      status = tr("强制重算");
    } else if (event.cache_state == QStringLiteral("miss")) {
      status = tr("缓存未命中");
    } else if (status == QStringLiteral("success")) {
      status = tr("成功");
    } else if (status == QStringLiteral("failed")) {
      status = tr("失败");
    } else if (status == QStringLiteral("cancelled")) {
      status = tr("取消");
    } else if (status == QStringLiteral("started") ||
               status == QStringLiteral("running")) {
      status = tr("进行中");
    } else if (status == QStringLiteral("not_called")) {
      status = tr("未调用");
    }
    item->setText(
        0,
        QStringLiteral("%1  %2")
            .arg(
                event.timestamp.toLocalTime().toString(
                    QStringLiteral("HH:mm:ss")),
                event.summary));
    item->setText(1, status);
    const QString technical =
        QStringLiteral(
            "类别：%1\n状态：%2\nrequest_id：%3\ntool_call_id：%4\nrun_id：%5\n"
            "cache：%6\nprocess_executed：%7\n\n%8")
            .arg(
                event.category, event.status,
                event.request_id.isEmpty() ? tr("无") : event.request_id,
                event.tool_call_id.isEmpty() ? tr("无") : event.tool_call_id,
                event.run_id.isEmpty() ? tr("无") : event.run_id,
                event.cache_state.isEmpty() ? tr("不适用")
                                            : event.cache_state,
                event.process_executed ? tr("是") : tr("否"),
                event.technical_detail);
    item->setData(0, Qt::UserRole, technical);
    auto* detail = new QTreeWidgetItem(item);
    detail->setText(0, tr("技术细节"));
    detail->setText(1, tr("展开"));
    detail->setData(0, Qt::UserRole, technical);
  }
  if (events.isEmpty()) {
    auto* empty = new QTreeWidgetItem(ui_->assistantExecutionTree);
    empty->setText(0, tr("本轮未调用 API 或本地工具"));
    empty->setText(1, tr("无"));
    empty->setData(0, Qt::UserRole, tr("没有真实执行事件。"));
  }
  ui_->assistantExecutionDetail->setPlainText(
      events.isEmpty() ? tr("本轮没有真实工具或分析进程事件。")
                       : tr("选择事件可查看 request_id、tool_call_id、run_id 和技术细节。"));
}

void AssistantPanel::requestSave() {
  refreshContext();
  AssistantTurnView* turn = currentTurn();
  if (!controller_ || turn == nullptr || !turn->result.success ||
      !sessionMatchesCurrent() || controller_->isRunning()) {
    QMessageBox::warning(
        this, tr("不能保存"),
        tr("请等待回答完成，并确保当前项目、飞机与会话归属一致。"));
    return;
  }
  const QString draft = ui_->assistantDraftEdit->toPlainText();
  if (draft.trimmed().isEmpty()) {
    QMessageBox::warning(this, tr("草稿为空"), tr("请先填写草稿内容。"));
    return;
  }
  AssistantDraftRecord record =
      pending_draft_.value_or(AssistantDraftRecord{});
  if (record.record_id.isEmpty() ||
      record.result.message_id != turn->result.message_id) {
    record.record_id =
        QUuid::createUuid().toString(QUuid::WithoutBraces);
    record.created_at = QDateTime::currentDateTimeUtc();
  }
  record.context = controller_->context();
  record.result = turn->result;
  record.settings = settings_;
  record.user_prompt = turn->result.user_prompt;
  record.draft_markdown = draft;
  pending_draft_ = record;
  ui_->assistantSaveDraftButton->setEnabled(false);
  ui_->assistantStateLabel->setText(tr("正在保存助手分析记录..."));
  emit saveDraftRequested(record);
}

void AssistantPanel::saveSucceeded(const QString& output_directory) {
  pending_draft_.reset();
  draft_saved_ = true;
  if (AssistantTurnView* turn = currentTurn()) {
    turn->saved = true;
    turn->saved_output = output_directory;
    turn->draft = ui_->assistantDraftEdit->toPlainText();
  }
  updateTurnOptions();
  ui_->assistantStateLabel->setText(
      tr("AI 辅助分析已保存，待人工复核：%1").arg(output_directory));
  updateActionState();
}

void AssistantPanel::saveFailed(const QString& error) {
  draft_saved_ = false;
  if (AssistantTurnView* turn = currentTurn()) {
    turn->saved = false;
  }
  ui_->assistantStateLabel->setText(tr("保存失败；草稿仍保留在内存中"));
  updateActionState();
  QMessageBox::critical(this, tr("保存助手记录失败"), error);
}

void AssistantPanel::saveCancelled(const QString& reason) {
  draft_saved_ = false;
  ui_->assistantStateLabel->setText(
      reason.isEmpty() ? tr("保存已取消；草稿仍保留在内存中") : reason);
  updateActionState();
}

}  // namespace aircraft_knowledge::ai
