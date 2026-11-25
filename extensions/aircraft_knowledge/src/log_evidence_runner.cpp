// SPDX-License-Identifier: MPL-2.0

#include "log_evidence_runner.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>

#include <algorithm>

#include "project_store.h"

namespace aircraft_knowledge {
namespace {

constexpr qsizetype kMaxStdoutBytes = 16 * 1024 * 1024;
constexpr qsizetype kMaxStderrBytes = 512 * 1024;
constexpr auto kWorkerResource =
    ":/aircraft_knowledge/analysis/evidence_worker.py";
constexpr char kParserVersion[] =
    "pymavlink.DFReader/evidence-worker-1";
constexpr char kAlgorithmVersion[] = "bounded-evidence-1";

QString sha256File(const QString& path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    return {};
  }
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!hash.addData(&file)) {
    return {};
  }
  return QString::fromLatin1(hash.result().toHex());
}

QString workerCachePath(const QByteArray& bytes) {
  const QString digest = QString::fromLatin1(
      QCryptographicHash::hash(bytes, QCryptographicHash::Sha256)
          .toHex()
          .left(16));
  return QDir(QStandardPaths::writableLocation(
                  QStandardPaths::AppLocalDataLocation))
      .filePath(
          QStringLiteral(
              "aircraft-knowledge/evidence-worker/%1/evidence_worker.py")
              .arg(digest));
}

QString materializeWorker(QString& error) {
  QFile resource(QString::fromLatin1(kWorkerResource));
  if (!resource.open(QIODevice::ReadOnly)) {
    error = QStringLiteral("插件内缺少日志证据 worker 资源");
    return {};
  }
  const QByteArray bytes = resource.readAll();
  const QString target = workerCachePath(bytes);
  QFile current(target);
  if (current.open(QIODevice::ReadOnly) && current.readAll() == bytes) {
    return target;
  }
  if (!QDir().mkpath(QFileInfo(target).absolutePath())) {
    error = QStringLiteral("无法创建日志证据 worker 缓存目录");
    return {};
  }
  QSaveFile output(target);
  if (!output.open(QIODevice::WriteOnly) ||
      output.write(bytes) != bytes.size() || !output.commit()) {
    error = QStringLiteral("无法写入日志证据 worker：%1")
                .arg(output.errorString());
    return {};
  }
  return target;
}

void appendLimited(
    QByteArray& target, const QByteArray& addition, qsizetype limit) {
  const qsizetype room = std::max<qsizetype>(0, limit - target.size());
  if (room > 0) {
    target.append(addition.constData(), std::min(room, addition.size()));
  }
}

QString responseError(const QJsonObject& response) {
  const QJsonObject error = response.value(QStringLiteral("error")).toObject();
  QString message = error.value(QStringLiteral("message")).toString();
  const QString hint = error.value(QStringLiteral("hint")).toString();
  if (!hint.isEmpty()) {
    message += QStringLiteral("\n").append(hint);
  }
  return message;
}

QJsonObject requestObject(const EvidenceTaskContext& context) {
  QJsonArray signal_array;
  for (const QString& signal_id : context.signal_ids) {
    signal_array.append(signal_id);
  }
  QJsonObject request{
      {QStringLiteral("schema_version"), 2},
      {QStringLiteral("run_id"), context.run_id},
      {QStringLiteral("action"), evidenceActionId(context.action)},
      {QStringLiteral("project"),
       QJsonObject{
           {QStringLiteral("id"), context.project_id},
           {QStringLiteral("name"), context.project_name},
       }},
      {QStringLiteral("aircraft"),
       QJsonObject{
           {QStringLiteral("id"), context.aircraft_id},
           {QStringLiteral("name"), context.aircraft_name},
       }},
      {QStringLiteral("log"),
       QJsonObject{
           {QStringLiteral("id"), context.log_id},
           {QStringLiteral("title"), context.log_title},
           {QStringLiteral("path"), context.log_path},
           {QStringLiteral("size_bytes"), context.log_size_bytes},
       }},
      {QStringLiteral("signal_ids"), signal_array},
      {QStringLiteral("operations"), context.operations},
      {QStringLiteral("workflow"), context.workflow},
  };
  if (context.has_t0) {
    request.insert(QStringLiteral("t0"), context.t0);
  }
  if (context.has_t1) {
    request.insert(QStringLiteral("t1"), context.t1);
  }
  return request;
}

QJsonArray seriesFromResponse(const QJsonObject& response) {
  return response.value(QStringLiteral("series")).toArray();
}

}  // namespace

QString evidenceActionId(EvidenceAction action) {
  switch (action) {
    case EvidenceAction::kSignals:
      return QStringLiteral("signals");
    case EvidenceAction::kWindow:
      return QStringLiteral("window");
    case EvidenceAction::kAnalyze:
      return QStringLiteral("analyze");
    case EvidenceAction::kWorkflow:
      return QStringLiteral("workflow");
  }
  return QStringLiteral("signals");
}

LogEvidenceRunner::LogEvidenceRunner(QObject* parent) : QObject(parent) {
  timeout_timer_ = new QTimer(this);
  timeout_timer_->setSingleShot(true);
  connect(timeout_timer_, &QTimer::timeout, this, &LogEvidenceRunner::onTimeout);
  cancel_timer_ = new QTimer(this);
  cancel_timer_->setSingleShot(true);
  cancel_timer_->setInterval(2000);
}

LogEvidenceRunner::~LogEvidenceRunner() {
  if (process_ && process_->state() != QProcess::NotRunning) {
    process_->kill();
    process_->waitForFinished(1000);
  }
}

AnalysisRuntime LogEvidenceRunner::discoverRuntime() {
  AnalysisRuntime runtime = AnalysisRunner::discoverRuntime();
  QString worker_error;
  const QString worker = materializeWorker(worker_error);
  if (worker.isEmpty()) {
    runtime.error = worker_error;
  } else {
    runtime.worker_script = worker;
  }
  return runtime;
}

EvidenceTaskContext LogEvidenceRunner::makeContext(
    const QString& project_root, const QString& project_id,
    const QString& project_name, const QString& aircraft_id,
    const QString& aircraft_name, const QString& log_id,
    const QString& log_title, const QString& log_path,
    EvidenceAction action) {
  EvidenceTaskContext context;
  context.run_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  context.project_id = project_id;
  context.project_name = project_name;
  context.project_root = QFileInfo(project_root).absoluteFilePath();
  context.aircraft_id = aircraft_id;
  context.aircraft_name = aircraft_name;
  context.log_id = log_id;
  context.log_title = log_title;
  context.log_path = QFileInfo(log_path).absoluteFilePath();
  context.log_size_bytes = QFileInfo(log_path).size();
  context.action = action;
  return context;
}

bool LogEvidenceRunner::isRunning() const {
  return process_ && process_->state() != QProcess::NotRunning;
}

QString LogEvidenceRunner::cacheKey() const {
  const QString file_hash = sha256File(context_.log_path);
  if (file_hash.isEmpty()) {
    return {};
  }
  QCryptographicHash hash(QCryptographicHash::Sha256);
  hash.addData(file_hash.toLatin1());
  hash.addData(context_.action == EvidenceAction::kSignals
                   ? QByteArray("signals")
                   : evidenceActionId(context_.action).toUtf8());
  QJsonObject query = requestObject(context_);
  query.remove(QStringLiteral("run_id"));
  hash.addData(
      QJsonDocument(query).toJson(QJsonDocument::Compact));
  hash.addData(QByteArray(kParserVersion));
  hash.addData(QByteArray(kAlgorithmVersion));
  return QString::fromLatin1(hash.result().toHex());
}

QString LogEvidenceRunner::cachePath(const QString& key) const {
  return QDir(context_.project_root)
      .filePath(
          QStringLiteral(".aircraft-knowledge/evidence-cache/%1.json")
              .arg(key));
}

bool LogEvidenceRunner::loadCached(
    const QString& key, QJsonObject& response) const {
  if (key.isEmpty()) {
    return false;
  }
  QFile file(cachePath(key));
  if (!file.open(QIODevice::ReadOnly)) {
    return false;
  }
  const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
  if (!document.isObject()) {
    return false;
  }
  QJsonObject cached = document.object();
  if (cached.value(QStringLiteral("status")).toString() !=
          QStringLiteral("ok") ||
      cached.value(QStringLiteral("evidence_semantics_version")).toInt() != 1) {
    return false;
  }
  response = std::move(cached);
  return true;
}

void LogEvidenceRunner::saveCached(
    const QString& key, const QJsonObject& response) const {
  if (key.isEmpty()) {
    return;
  }
  const QString path = cachePath(key);
  if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
    return;
  }
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    return;
  }
  const QByteArray bytes =
      QJsonDocument(response).toJson(QJsonDocument::Indented);
  if (file.write(bytes) == bytes.size()) {
    (void)file.commit();
  }
}

bool LogEvidenceRunner::start(
    const EvidenceTaskContext& context, const AnalysisRuntime& runtime,
    int timeout_ms, bool force_refresh) {
  if (isRunning()) {
    return false;
  }
  context_ = context;
  runtime_ = runtime;
  stdout_bytes_.clear();
  stderr_bytes_.clear();
  process_error_.clear();
  cancel_requested_ = false;
  timeout_requested_ = false;
  finish_emitted_ = false;
  process_executed_ = false;
  cache_state_ = QStringLiteral("miss");
  cache_key_ = cacheKey();

  if (!force_refresh) {
    QJsonObject cached;
    if (loadCached(cache_key_, cached)) {
      context_.run_id = cached.value(QStringLiteral("run_id")).toString();
      EvidenceOutcome outcome;
      outcome.status = AnalysisOutcomeStatus::kSuccess;
      outcome.context = context_;
      outcome.response = std::move(cached);
      outcome.cache_key = cache_key_;
      outcome.cache_state = QStringLiteral("hit");
      outcome.process_executed = false;
      emit stateChanged(QStringLiteral("命中日志证据缓存"));
      QTimer::singleShot(0, this, [this, outcome]() { emit finished(outcome); });
      return true;
    }
  }
  if (!runtime_.available()) {
    EvidenceOutcome outcome;
    outcome.status = AnalysisOutcomeStatus::kFailed;
    outcome.context = context_;
    outcome.error =
        runtime_.error.isEmpty() ? QStringLiteral("日志证据运行时不可用")
                                 : runtime_.error;
    emit finished(outcome);
    return false;
  }

  request_path_ = writeRequestFile(request_json_, process_error_);
  if (request_path_.isEmpty()) {
    EvidenceOutcome outcome;
    outcome.status = AnalysisOutcomeStatus::kFailed;
    outcome.context = context_;
    outcome.error = process_error_;
    emit finished(outcome);
    return false;
  }
  process_ = std::make_unique<QProcess>();
  process_->setProgram(runtime_.python_program);
  process_->setArguments(
      {QStringLiteral("-I"), QStringLiteral("-B"), QStringLiteral("-u"),
       runtime_.worker_script, QStringLiteral("--request"), request_path_});
  process_->setProcessChannelMode(QProcess::SeparateChannels);
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert(QStringLiteral("PYTHONUTF8"), QStringLiteral("1"));
  env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
  env.insert(QStringLiteral("PYTHONNOUSERSITE"), QStringLiteral("1"));
  env.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
  if (!runtime_.python_home.isEmpty()) {
    env.insert(QStringLiteral("PYTHONHOME"), runtime_.python_home);
  }
  process_->setProcessEnvironment(env);
  process_->setWorkingDirectory(
      QFileInfo(runtime_.python_program).absolutePath());
  connect(
      process_.get(), &QProcess::readyReadStandardOutput, this,
      &LogEvidenceRunner::onReadyOutput);
  connect(
      process_.get(), &QProcess::readyReadStandardError, this,
      &LogEvidenceRunner::onReadyError);
  connect(
      process_.get(), &QProcess::errorOccurred, this,
      &LogEvidenceRunner::onProcessError);
  connect(
      process_.get(),
      qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
      &LogEvidenceRunner::onFinished);
  connect(cancel_timer_, &QTimer::timeout, this, [this]() {
    if (process_ && process_->state() != QProcess::NotRunning) {
      process_->kill();
    }
  });
  emit stateChanged(
      force_refresh ? QStringLiteral("正在重新计算日志证据")
                    : QStringLiteral("正在解析 ArduPilot BIN 证据"));
  process_executed_ = true;
  process_->start();
  timeout_timer_->start(timeout_ms);
  return true;
}

QString LogEvidenceRunner::writeRequestFile(
    QByteArray& request_json, QString& error) const {
  request_json =
      QJsonDocument(requestObject(context_)).toJson(QJsonDocument::Compact);
  const QString directory =
      QDir(QStandardPaths::writableLocation(
               QStandardPaths::AppLocalDataLocation))
          .filePath(QStringLiteral("aircraft-knowledge/evidence-requests"));
  if (!QDir().mkpath(directory)) {
    error = QStringLiteral("无法创建日志证据请求目录");
    return {};
  }
  const QString path =
      QDir(directory).filePath(context_.run_id + QStringLiteral(".json"));
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly) ||
      file.write(request_json) != request_json.size() || !file.commit()) {
    error = QStringLiteral("无法写入日志证据请求：%1")
                .arg(file.errorString());
    return {};
  }
  return path;
}

void LogEvidenceRunner::cancel() {
  if (!isRunning() || cancel_requested_) {
    return;
  }
  cancel_requested_ = true;
  emit stateChanged(QStringLiteral("正在取消日志证据任务"));
  process_->terminate();
  cancel_timer_->start();
}

void LogEvidenceRunner::onReadyOutput() {
  if (process_) {
    appendLimited(
        stdout_bytes_, process_->readAllStandardOutput(), kMaxStdoutBytes);
  }
}

void LogEvidenceRunner::onReadyError() {
  if (process_) {
    appendLimited(
        stderr_bytes_, process_->readAllStandardError(), kMaxStderrBytes);
  }
}

void LogEvidenceRunner::onProcessError() {
  if (process_ && process_->error() == QProcess::FailedToStart &&
      !finish_emitted_) {
    process_error_ =
        QStringLiteral("日志证据进程启动失败：%1").arg(process_->errorString());
    finish(AnalysisOutcomeStatus::kFailed, process_error_, QStringLiteral("miss"));
  }
}

void LogEvidenceRunner::onTimeout() {
  if (!isRunning() || finish_emitted_) {
    return;
  }
  timeout_requested_ = true;
  process_->kill();
}

void LogEvidenceRunner::onFinished(
    int exit_code, QProcess::ExitStatus exit_status) {
  if (!process_ || finish_emitted_) {
    return;
  }
  timeout_timer_->stop();
  cancel_timer_->stop();
  onReadyOutput();
  onReadyError();
  if (cancel_requested_) {
    finish(AnalysisOutcomeStatus::kCancelled, QStringLiteral("日志证据任务已取消"));
    return;
  }
  if (timeout_requested_) {
    finish(AnalysisOutcomeStatus::kFailed, QStringLiteral("日志证据任务超时"));
    return;
  }
  if (exit_status == QProcess::CrashExit && stdout_bytes_.isEmpty()) {
    finish(
        AnalysisOutcomeStatus::kFailed,
        QStringLiteral("日志证据进程异常退出（代码 %1）").arg(exit_code));
    return;
  }
  QJsonParseError parse_error;
  const QJsonDocument document =
      QJsonDocument::fromJson(stdout_bytes_, &parse_error);
  if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
    finish(
        AnalysisOutcomeStatus::kFailed,
        QStringLiteral("日志证据 stdout 不是合法 JSON：%1")
            .arg(parse_error.errorString()));
    return;
  }
  const QJsonObject response = document.object();
  if (response.value(QStringLiteral("run_id")).toString() !=
      context_.run_id) {
    finish(AnalysisOutcomeStatus::kFailed, QStringLiteral("证据结果 run_id 不匹配"));
    return;
  }
  if (response.value(QStringLiteral("status")).toString() !=
          QStringLiteral("ok") ||
      exit_code != 0) {
    const QString message = responseError(response);
    finish(
        AnalysisOutcomeStatus::kFailed,
        message.isEmpty() ? QStringLiteral("日志证据任务失败") : message);
    return;
  }
  if (response.value(QStringLiteral("log"))
          .toObject()
          .value(QStringLiteral("sha256"))
          .toString()
          .isEmpty()) {
    finish(AnalysisOutcomeStatus::kFailed, QStringLiteral("证据结果缺少日志指纹"));
    return;
  }
  saveCached(cache_key_, response);
  finish(AnalysisOutcomeStatus::kSuccess);
}

void LogEvidenceRunner::finish(
    AnalysisOutcomeStatus status, const QString& error,
    const QString& cache_state) {
  if (finish_emitted_) {
    return;
  }
  finish_emitted_ = true;
  timeout_timer_->stop();
  cancel_timer_->stop();
  EvidenceOutcome outcome;
  outcome.status = status;
  outcome.context = context_;
  outcome.request_json = request_json_;
  outcome.error = error;
  outcome.diagnostics = QString::fromUtf8(stderr_bytes_);
  outcome.cache_key = cache_key_;
  outcome.cache_state =
      cache_state.isEmpty() ? cache_state_ : cache_state;
  outcome.process_executed = process_executed_;
  const QJsonDocument response = QJsonDocument::fromJson(stdout_bytes_);
  if (response.isObject()) {
    outcome.response = response.object();
  }
  emit stateChanged(
      status == AnalysisOutcomeStatus::kSuccess
          ? QStringLiteral("日志证据任务完成")
          : status == AnalysisOutcomeStatus::kCancelled
                ? QStringLiteral("日志证据任务已取消")
                : QStringLiteral("日志证据任务失败"));
  releaseProcess();
  emit finished(outcome);
}

void LogEvidenceRunner::releaseProcess() {
  if (process_) {
    process_->disconnect(this);
    process_.reset();
  }
}

QString LogEvidenceRunner::reportMarkdown(const EvidenceOutcome& outcome) {
  const QJsonObject response = outcome.response;
  const QJsonObject result = response.value(QStringLiteral("result")).toObject();
  const QJsonObject workflow = result.value(QStringLiteral("workflow")).toObject();
  QString markdown = QStringLiteral(
                         "# 日志证据（自动生成，待人工复核）\n\n"
                         "- 运行 ID：`%1`\n"
                         "- 飞机：%2\n"
                         "- 日志：%3\n"
                         "- 动作：%4\n"
                         "- 日志 SHA-256：`%5`\n"
                         "- 解析器：`%6`\n"
                         "- 算法：`%7`\n"
                         "- 时间基准：%8\n\n")
                         .arg(
                             outcome.context.run_id,
                             outcome.context.aircraft_name,
                             outcome.context.log_title,
                             evidenceActionId(outcome.context.action),
                             response.value(QStringLiteral("log"))
                                 .toObject()
                                 .value(QStringLiteral("sha256"))
                                 .toString(),
                             response.value(QStringLiteral("parser_version"))
                                 .toString(),
                             response.value(QStringLiteral("algorithm_version"))
                                 .toString(),
                             response.value(QStringLiteral("time_basis"))
                                 .toString());
  if (!workflow.isEmpty()) {
    markdown += QStringLiteral(
                    "## 流程\n\n- ID：`%1`\n- 版本：`%2`\n- 标题：%3\n\n")
                    .arg(
                        workflow.value(QStringLiteral("id")).toString(),
                        workflow.value(QStringLiteral("version")).toString(),
                        workflow.value(QStringLiteral("title")).toString());
  }
  markdown += QStringLiteral("## 客观结果 JSON 摘要\n\n```json\n");
  const QByteArray compact =
      QJsonDocument(result).toJson(QJsonDocument::Indented);
  markdown += QString::fromUtf8(compact.left(32000));
  if (compact.size() > 32000) {
    markdown += QStringLiteral("\n... 报告正文已截断，完整结果见 result.json");
  }
  markdown += QStringLiteral(
      "\n```\n\n> 统计只对应声明的字段、实例和时间窗；缺失或未知不等同于 0。\n");
  return markdown;
}

bool LogEvidenceRunner::saveOutcome(
    const EvidenceOutcome& outcome, QString& output_directory,
    QString& error) {
  if (outcome.status != AnalysisOutcomeStatus::kSuccess) {
    error = QStringLiteral("只有成功的日志证据任务可以保存");
    return false;
  }
  const QString run_id =
      outcome.response.value(QStringLiteral("run_id")).toString();
  if (run_id.isEmpty() || run_id.contains(QStringLiteral("..")) ||
      run_id.contains(QChar('/')) || run_id.contains(QChar('\\'))) {
    error = QStringLiteral("证据运行 ID 非法");
    return false;
  }
  output_directory = QDir(outcome.context.project_root)
                         .filePath(QStringLiteral("evidence/%1").arg(run_id));
  const QString result_path =
      QDir(output_directory).filePath(QStringLiteral("result.json"));
  const QString report_path =
      QDir(output_directory).filePath(QStringLiteral("report.md"));
  const QByteArray result_bytes =
      QJsonDocument(outcome.response).toJson(QJsonDocument::Indented);
  const QByteArray report_bytes = reportMarkdown(outcome).toUtf8();
  QFileInfo output_info(output_directory);
  if (output_info.exists()) {
    QFile result(result_path);
    QFile report(report_path);
    if (!result.open(QIODevice::ReadOnly) ||
        !report.open(QIODevice::ReadOnly) ||
        result.readAll() != result_bytes || report.readAll() != report_bytes) {
      error = QStringLiteral("证据目录已存在但内容不同，拒绝覆盖历史证据");
      return false;
    }
    return true;
  }
  if (!QDir().mkpath(output_directory)) {
    error = QStringLiteral("无法创建证据目录：%1").arg(output_directory);
    return false;
  }
  if (!ProjectStore::atomicWriteUtf8(result_path, result_bytes, error) ||
      !ProjectStore::atomicWriteUtf8(report_path, report_bytes, error)) {
    return false;
  }
  return true;
}

}  // namespace aircraft_knowledge
