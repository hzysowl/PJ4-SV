// SPDX-License-Identifier: MPL-2.0

#include "analysis_runner.h"

#include <QCoreApplication>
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

namespace aircraft_knowledge {
namespace {

constexpr qsizetype kMaxStdoutBytes = 16 * 1024 * 1024;
constexpr qsizetype kMaxStderrBytes = 512 * 1024;
constexpr auto kWorkerResource = ":/aircraft_knowledge/analysis/analysis_worker.py";

QString workerCachePath(const QByteArray& bytes) {
  const QString digest = QString::fromLatin1(
      QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex().left(16));
  return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
      .filePath(QStringLiteral("aircraft-knowledge/analysis-worker/%1/analysis_worker.py").arg(digest));
}

QString materializeWorker(QString& error) {
  QFile resource(QString::fromLatin1(kWorkerResource));
  if (!resource.open(QIODevice::ReadOnly)) {
    error = QStringLiteral("插件内缺少分析 worker 资源");
    return {};
  }
  const QByteArray bytes = resource.readAll();
  const QString target = workerCachePath(bytes);
  QFileInfo existing(target);
  if (existing.isFile() && existing.size() == bytes.size()) {
    QFile current(target);
    if (current.open(QIODevice::ReadOnly) && current.readAll() == bytes) {
      return target;
    }
  }
  if (!QDir().mkpath(QFileInfo(target).absolutePath())) {
    error = QStringLiteral("无法创建分析 worker 缓存目录");
    return {};
  }
  QSaveFile output(target);
  if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
    error = QStringLiteral("无法写入分析 worker：%1").arg(output.errorString());
    return {};
  }
  return target;
}

QString findVendoredSmartTune() {
  const QString env = qEnvironmentVariable("PJ_AIRCRAFT_KNOWLEDGE_SMARTTUNE_PATH");
  if (!env.isEmpty() && QFileInfo::exists(QDir(env).filePath(QStringLiteral("smarttune/__init__.py")))) {
    return QDir(env).absolutePath();
  }

  QStringList roots = {QCoreApplication::applicationDirPath(), QDir::currentPath()};
  for (const QString& seed : roots) {
    QDir current(seed);
    for (int depth = 0; depth < 8; ++depth) {
      const QString candidate =
          current.filePath(QStringLiteral("extensions/aircraft_knowledge/vendor/smarttune"));
      if (QFileInfo::exists(QDir(candidate).filePath(QStringLiteral("smarttune/__init__.py")))) {
        return QDir(candidate).absolutePath();
      }
      if (!current.cdUp()) {
        break;
      }
    }
  }
  return {};
}

QString packagedRuntimeRoot() {
  const QString app_dir = QCoreApplication::applicationDirPath();
  const QStringList candidates = {
      QDir(app_dir).filePath(QStringLiteral("../share/aircraft-knowledge/analysis/python")),
      QDir(app_dir).filePath(QStringLiteral("../analysis/python")),
  };
  for (const QString& candidate : candidates) {
    if (QFileInfo(QDir(candidate).filePath(QStringLiteral("python.exe"))).isFile()) {
      return QDir(candidate).absolutePath();
    }
  }
  return {};
}

QString pyLauncherPython() {
  const QString launcher = QStandardPaths::findExecutable(QStringLiteral("py"));
  if (launcher.isEmpty()) {
    return {};
  }
  QProcess process;
  process.setProgram(launcher);
  process.setArguments(
      {QStringLiteral("-3.10"), QStringLiteral("-c"),
       QStringLiteral("import sys;sys.stdout.buffer.write(sys.executable.encode('utf-8'))")});
  process.start();
  if (!process.waitForStarted(2000) || !process.waitForFinished(3000) ||
      process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
    if (process.state() != QProcess::NotRunning) {
      process.kill();
      process.waitForFinished(1000);
    }
    return {};
  }
  const QString program =
      QString::fromUtf8(process.readAllStandardOutput()).trimmed();
  return QFileInfo(program).isFile() ? QFileInfo(program).absoluteFilePath() : QString();
}

bool hasAnalysisDependencies(const QString& python_program) {
  QProcess process;
  QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
  environment.insert(QStringLiteral("PYTHONUTF8"), QStringLiteral("1"));
  environment.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
  process.setProcessEnvironment(environment);
  process.setProgram(python_program);
  process.setArguments(
      {QStringLiteral("-I"), QStringLiteral("-B"), QStringLiteral("-c"),
       QStringLiteral("import rich,numpy,scipy,pymavlink,pyulog")});
  process.start();
  if (!process.waitForStarted(2000) || !process.waitForFinished(5000)) {
    if (process.state() != QProcess::NotRunning) {
      process.kill();
      process.waitForFinished(1000);
    }
    return false;
  }
  return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

QStringList developmentPythonCandidates() {
  QStringList candidates;
  auto append_candidate = [&candidates](const QString& path) {
    if (path.isEmpty()) {
      return;
    }
    const QString absolute = QFileInfo(path).absoluteFilePath();
    if (QFileInfo(absolute).isFile() &&
        !candidates.contains(absolute, Qt::CaseInsensitive)) {
      candidates.append(absolute);
    }
  };

  append_candidate(pyLauncherPython());
  append_candidate(qEnvironmentVariable("VIRTUAL_ENV") + QStringLiteral("/Scripts/python.exe"));
  append_candidate(qEnvironmentVariable("CONDA_PREFIX") + QStringLiteral("/python.exe"));
  append_candidate(QStandardPaths::findExecutable(QStringLiteral("python3.10.exe")));
  append_candidate(QStandardPaths::findExecutable(QStringLiteral("python")));
#ifdef Q_OS_WIN
  append_candidate(QDir::rootPath() + QStringLiteral("Python310/python.exe"));
  append_candidate(
      QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
      QStringLiteral("/Programs/Python/Python310/python.exe"));
#endif
  return candidates;
}

void appendLimited(QByteArray& target, const QByteArray& addition, qsizetype limit) {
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

}  // namespace

QString analysisActionId(AnalysisAction action) {
  return action == AnalysisAction::kQuality ? QStringLiteral("quality") : QStringLiteral("fft");
}

QString analysisActionDisplayName(AnalysisAction action) {
  return action == AnalysisAction::kQuality ? QStringLiteral("日志质量检查")
                                           : QStringLiteral("FFT 频谱分析");
}

bool AnalysisRuntime::available() const {
  return error.isEmpty() && QFileInfo(python_program).isFile() && QFileInfo(worker_script).isFile();
}

AnalysisRunner::AnalysisRunner(QObject* parent) : QObject(parent) {
  timeout_timer_ = new QTimer(this);
  timeout_timer_->setSingleShot(true);
  connect(timeout_timer_, &QTimer::timeout, this, &AnalysisRunner::onTimeout);
  cancel_timer_ = new QTimer(this);
  cancel_timer_->setSingleShot(true);
  cancel_timer_->setInterval(2000);
}

AnalysisRunner::~AnalysisRunner() {
  if (process_ && process_->state() != QProcess::NotRunning) {
    process_->kill();
    process_->waitForFinished(1000);
  }
}

AnalysisTaskContext AnalysisRunner::makeContext(
    const QString& project_root, const QString& project_id, const QString& project_name, const QString& aircraft_id,
    const QString& aircraft_name, const QString& log_id, const QString& log_title,
    const QString& log_path, AnalysisAction action) {
  AnalysisTaskContext context;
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
  context.log_modified_at = QFileInfo(log_path).lastModified();
  context.action = action;
  context.started_at = QDateTime::currentDateTimeUtc();
  return context;
}

AnalysisRuntime AnalysisRunner::discoverRuntime() {
  AnalysisRuntime runtime;
  QString worker_error;
  runtime.worker_script = materializeWorker(worker_error);
  if (runtime.worker_script.isEmpty()) {
    runtime.error = worker_error;
  }
  runtime.smarttune_path = findVendoredSmartTune();
  auto keep_error = [&runtime](const QString& error) {
    if (runtime.error.isEmpty()) {
      runtime.error = error;
    }
  };

  const QString explicit_python = qEnvironmentVariable("PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON");
  if (!explicit_python.isEmpty()) {
    runtime.python_program = QFileInfo(explicit_python).absoluteFilePath();
    runtime.source_description = QStringLiteral("环境变量指定的 Python");
    if (!QFileInfo(runtime.python_program).isFile()) {
      keep_error(QStringLiteral("环境变量指定的分析 Python 不存在：%1")
                     .arg(runtime.python_program));
    } else if (!hasAnalysisDependencies(runtime.python_program)) {
      keep_error(
          QStringLiteral("环境变量指定的 Python 缺少分析依赖，需要 "
                         "rich、NumPy、SciPy、pymavlink 和 pyulog：%1")
              .arg(runtime.python_program));
    }
    return runtime;
  }

  const QString packaged_root = packagedRuntimeRoot();
  if (!packaged_root.isEmpty()) {
    runtime.python_program = QDir(packaged_root).filePath(QStringLiteral("python.exe"));
    runtime.python_home = packaged_root;
    runtime.source_description = QStringLiteral("随包分析运行时");
    return runtime;
  }

  const QStringList candidates = developmentPythonCandidates();
  for (const QString& candidate : candidates) {
    if (hasAnalysisDependencies(candidate)) {
      runtime.python_program = candidate;
      runtime.source_description =
          QStringLiteral("开发环境 Python（已校验分析依赖）");
      return runtime;
    }
  }
  if (candidates.isEmpty()) {
    keep_error(
        QStringLiteral("找不到 Python 3.10 分析运行时；可安装 Python 3.10 "
                       "并配置分析依赖，或设置 PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON"));
  } else {
    runtime.python_program = candidates.front();
    runtime.source_description = QStringLiteral("开发环境 Python（依赖不完整）");
    keep_error(
        QStringLiteral("找到 %1，但缺少 rich、NumPy、SciPy、pymavlink 或 pyulog；"
                       "请安装依赖或设置 PJ_AIRCRAFT_KNOWLEDGE_ANALYSIS_PYTHON")
            .arg(candidates.front()));
  }
  return runtime;
}

bool AnalysisRunner::isRunning() const {
  return process_ && process_->state() != QProcess::NotRunning;
}

bool AnalysisRunner::start(
    const AnalysisTaskContext& context, const AnalysisRuntime& runtime, int timeout_ms) {
  if (isRunning()) {
    return false;
  }
  if (!runtime.available()) {
    AnalysisOutcome outcome;
    outcome.context = context;
    outcome.status = AnalysisOutcomeStatus::kFailed;
    outcome.error = runtime.error.isEmpty() ? QStringLiteral("分析运行时不可用") : runtime.error;
    emit finished(outcome);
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

  if (!writeRequestFile(request_path_, request_json_, process_error_)) {
    AnalysisOutcome outcome;
    outcome.context = context_;
    outcome.status = AnalysisOutcomeStatus::kFailed;
    outcome.error = process_error_;
    emit finished(outcome);
    return false;
  }

  process_ = std::make_unique<QProcess>();
  process_->setProgram(runtime_.python_program);
  process_->setArguments(
      {QStringLiteral("-I"), QStringLiteral("-B"), QStringLiteral("-u"), runtime_.worker_script,
       QStringLiteral("--request"), request_path_});
  process_->setProcessChannelMode(QProcess::SeparateChannels);
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert(QStringLiteral("PYTHONUTF8"), QStringLiteral("1"));
  env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
  env.insert(QStringLiteral("PYTHONNOUSERSITE"), QStringLiteral("1"));
  env.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
  if (!runtime_.python_home.isEmpty()) {
    env.insert(QStringLiteral("PYTHONHOME"), runtime_.python_home);
  }
  if (!runtime_.smarttune_path.isEmpty()) {
    env.insert(QStringLiteral("PJ_AIRCRAFT_KNOWLEDGE_SMARTTUNE_PATH"), runtime_.smarttune_path);
  }
  process_->setProcessEnvironment(env);
  process_->setWorkingDirectory(QFileInfo(runtime_.python_program).absolutePath());
  connect(process_.get(), &QProcess::readyReadStandardOutput, this, &AnalysisRunner::onReadyOutput);
  connect(process_.get(), &QProcess::readyReadStandardError, this, &AnalysisRunner::onReadyError);
  connect(process_.get(), &QProcess::errorOccurred, this, &AnalysisRunner::onProcessError);
  connect(
      process_.get(), qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
      &AnalysisRunner::onFinished);
  connect(cancel_timer_, &QTimer::timeout, this, [this]() {
    if (process_ && process_->state() != QProcess::NotRunning) {
      process_->kill();
    }
  });

  emit stateChanged(QStringLiteral("正在启动本地 SmartTune"));
  process_->start();
  timeout_timer_->start(timeout_ms);
  emit stateChanged(QStringLiteral("正在分析整份日志"));
  return true;
}

void AnalysisRunner::cancel() {
  if (!isRunning() || cancel_requested_) {
    return;
  }
  cancel_requested_ = true;
  emit stateChanged(QStringLiteral("正在取消分析"));
  process_->terminate();
  cancel_timer_->start();
}

bool AnalysisRunner::writeRequestFile(
    QString& path, QByteArray& request_json, QString& error) const {
  const QJsonObject request{
      {QStringLiteral("schema_version"), 1},
      {QStringLiteral("run_id"), context_.run_id},
      {QStringLiteral("action"), analysisActionId(context_.action)},
      {QStringLiteral("project"),
       QJsonObject{
           {QStringLiteral("id"), context_.project_id},
           {QStringLiteral("name"), context_.project_name},
           {QStringLiteral("root_path"), context_.project_root},
       }},
      {QStringLiteral("aircraft"),
       QJsonObject{
           {QStringLiteral("id"), context_.aircraft_id},
           {QStringLiteral("name"), context_.aircraft_name},
       }},
      {QStringLiteral("log"),
       QJsonObject{
           {QStringLiteral("id"), context_.log_id},
           {QStringLiteral("title"), context_.log_title},
           {QStringLiteral("path"), context_.log_path},
           {QStringLiteral("size_bytes"), context_.log_size_bytes},
           {QStringLiteral("modified_at"), context_.log_modified_at.toUTC().toString(Qt::ISODateWithMs)},
       }},
      {QStringLiteral("platform"), QStringLiteral("auto")},
      {QStringLiteral("analysis_scope"),
       QJsonObject{
           {QStringLiteral("kind"), QStringLiteral("whole_log")},
           {QStringLiteral("manual_log_interval_applied"), false},
       }},
  };
  request_json = QJsonDocument(request).toJson(QJsonDocument::Compact);
  const QString directory = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                                .filePath(QStringLiteral("aircraft-knowledge/analysis-requests"));
  if (!QDir().mkpath(directory)) {
    error = QStringLiteral("无法创建分析请求目录");
    return false;
  }
  path = QDir(directory).filePath(context_.run_id + QStringLiteral(".json"));
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly) || file.write(request_json) != request_json.size() ||
      !file.commit()) {
    error = QStringLiteral("无法写入分析请求：%1").arg(file.errorString());
    return false;
  }
  return true;
}

void AnalysisRunner::onReadyOutput() {
  if (process_) {
    appendLimited(stdout_bytes_, process_->readAllStandardOutput(), kMaxStdoutBytes);
  }
}

void AnalysisRunner::onReadyError() {
  if (process_) {
    appendLimited(stderr_bytes_, process_->readAllStandardError(), kMaxStderrBytes);
  }
}

void AnalysisRunner::onProcessError() {
  if (!process_) {
    return;
  }
  if (process_->error() == QProcess::FailedToStart && !finish_emitted_) {
    process_error_ = QStringLiteral("分析进程启动失败：%1").arg(process_->errorString());
    timeout_timer_->stop();
    cancel_timer_->stop();
    finish(AnalysisOutcomeStatus::kFailed, process_error_);
  }
}

void AnalysisRunner::onTimeout() {
  if (!isRunning() || finish_emitted_) {
    return;
  }
  timeout_requested_ = true;
  process_->kill();
}

void AnalysisRunner::onFinished(int exit_code, int exit_status) {
  if (!process_ || finish_emitted_) {
    return;
  }
  timeout_timer_->stop();
  cancel_timer_->stop();
  onReadyOutput();
  onReadyError();

  if (cancel_requested_) {
    finish(AnalysisOutcomeStatus::kCancelled, QStringLiteral("分析已由用户取消"));
    return;
  }
  if (timeout_requested_) {
    finish(AnalysisOutcomeStatus::kFailed, QStringLiteral("分析超时，进程已终止"));
    return;
  }
  if (process_->error() != QProcess::UnknownError && !process_error_.isEmpty()) {
    finish(AnalysisOutcomeStatus::kFailed, process_error_);
    return;
  }
  if (exit_status == QProcess::CrashExit && stdout_bytes_.isEmpty()) {
    finish(
        AnalysisOutcomeStatus::kFailed,
        QStringLiteral("分析进程异常退出（代码 %1）").arg(exit_code));
    return;
  }
  if (exit_code == 0 && stdout_bytes_.isEmpty()) {
    finish(AnalysisOutcomeStatus::kFailed, QStringLiteral("分析进程没有返回 JSON"));
    return;
  }

  QJsonParseError parse_error;
  const QJsonDocument json = QJsonDocument::fromJson(stdout_bytes_, &parse_error);
  if (parse_error.error != QJsonParseError::NoError || !json.isObject()) {
    finish(
        AnalysisOutcomeStatus::kFailed,
        QStringLiteral("分析进程 stdout 不是合法 UTF-8 JSON：%1").arg(parse_error.errorString()));
    return;
  }
  const QJsonObject response = json.object();
  if (response.value(QStringLiteral("run_id")).toString() != context_.run_id) {
    finish(AnalysisOutcomeStatus::kFailed, QStringLiteral("分析结果 run_id 与当前任务不匹配"));
    return;
  }
  const QString status = response.value(QStringLiteral("status")).toString();
  if (exit_code != 0 || status != QStringLiteral("ok")) {
    const QString message = responseError(response);
    finish(
        AnalysisOutcomeStatus::kFailed,
        message.isEmpty() ? QStringLiteral("分析进程异常退出（代码 %1）").arg(exit_code)
                          : message);
    return;
  }
  const QJsonObject log = response.value(QStringLiteral("log")).toObject();
  if (log.value(QStringLiteral("sha256")).toString().isEmpty()) {
    finish(AnalysisOutcomeStatus::kFailed, QStringLiteral("分析结果缺少日志 SHA-256 指纹"));
    return;
  }
  if (QFileInfo(context_.log_path).size() != context_.log_size_bytes) {
    finish(AnalysisOutcomeStatus::kFailed, QStringLiteral("日志文件在分析期间发生变化"));
    return;
  }
  finish(AnalysisOutcomeStatus::kSuccess);
}

void AnalysisRunner::finish(AnalysisOutcomeStatus status, const QString& error) {
  if (finish_emitted_) {
    return;
  }
  finish_emitted_ = true;
  timeout_timer_->stop();
  cancel_timer_->stop();
  AnalysisOutcome outcome;
  outcome.status = status;
  outcome.context = context_;
  outcome.response_json = stdout_bytes_;
  outcome.request_json = request_json_;
  if (!stdout_bytes_.isEmpty()) {
    const QJsonDocument response = QJsonDocument::fromJson(stdout_bytes_);
    if (response.isObject()) {
      outcome.response = response.object();
    }
  }
  outcome.error = error;
  outcome.diagnostics = QString::fromUtf8(stderr_bytes_);
  if (status == AnalysisOutcomeStatus::kSuccess) {
    emit stateChanged(QStringLiteral("分析完成"));
  } else if (status == AnalysisOutcomeStatus::kCancelled) {
    emit stateChanged(QStringLiteral("分析已取消"));
  } else {
    emit stateChanged(QStringLiteral("分析失败"));
  }
  releaseProcess();
  emit finished(outcome);
}

void AnalysisRunner::releaseProcess() {
  if (process_) {
    process_->disconnect(this);
    process_.reset();
  }
}

}  // namespace aircraft_knowledge
