/* mainwindow.cpp */

#include "mainwindow.h"
#include "./ui_mainwindow.h"
#include "appsettings.h"
#include "runbrowser.h"
#include "publishpage.h"
#include "projectlibrary.h"
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QClipboard>
#include <QApplication>
#include <QMenu>
#include <QSplitter>
#include <QToolButton>
#include <QLabel>
#include <QRegularExpression>
#include <QPainter>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QDirIterator>
#include <QSettings>
#include <QFormLayout>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QLineEdit>
#include <QComboBox>
#include <QCheckBox>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QDateTime>
#include <QDesktopServices>
#include <QUrl>
#include <QPlainTextEdit>

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
    ui->setupUi(this);

    setAcceptDrops(true);
    ui->centralwidget->setStyleSheet(R"(
        QWidget { background: #171b1e; color: #e7edee; font: 14px "Segoe UI"; }
        QTabWidget::pane { border: 0; border-top: 1px solid #353e42; }
        QTabBar::tab { padding: 12px 23px; color: #b6c0c4; border-bottom: 3px solid transparent; }
        QTabBar::tab:selected { color: #eff6f3; border-bottom-color: #9de7c6; }
        QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, QPlainTextEdit, QListWidget {
            background: #1f2529; border: 1px solid #3a454a; border-radius: 6px; padding: 5px;
        }
        QPushButton, QToolButton {
            background: #293237; border: 1px solid #434d52; border-radius: 6px;
            padding: 7px 11px;
        }
        QPushButton:hover, QToolButton:hover { background: #344148; }
        QPushButton:checked { border-color: #8cdbb7; color: #a5e7c8; }
        QPushButton:disabled { color: #899296; }
        QPushButton#primary, QPushButton#start_pb {
            background: #9de7c6; border-color: #9de7c6; color: #12251d; font-weight: 600;
        }
        QPushButton#start_pb:disabled { background: #5f8375; border-color: #5f8375; color: #15251f; }
        QLabel#runHeading { font-size: 26px; font-weight: 650; }
        QLabel#clipTitle { font-size: 21px; font-weight: 600; }
        QLabel#muted { color: #aeb9bf; }
        QListWidget { outline: none; }
        QListWidget::item { padding: 5px; border: 1px solid transparent; border-radius: 6px; }
        QListWidget::item:selected { background: #293933; border-color: #86c7a9; color: #f2f7f5; }
        QListWidget#clipCards { background: transparent; border: 0; }
        QListWidget#projectList, QListWidget#categoryList {
            background: transparent; border: 0; padding: 0;
        }
        QListWidget#projectList::item, QListWidget#categoryList::item {
            background: #232b30; border: 1px solid #36434a; border-radius: 8px;
            padding: 12px 16px;
        }
        QListWidget#projectList::item:selected, QListWidget#categoryList::item:selected {
            background: #293b34; border-color: #75ab93;
        }
        QListWidget#projectList::item:hover, QListWidget#categoryList::item:hover {
            background: #303c43; border-color: #53676f;
        }
        QWidget#clipDetails { border-left: 1px solid #353e42; }
        QGroupBox { border: 1px solid #3a454a; border-radius: 6px; margin-top: 12px; padding-top: 12px; }
        QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; }
        QSplitter::handle { background: #353e42; }
        QVideoWidget { background: #0c0e10; }
    )");

    AppSettings::instance().load();
    Manager = new PipelineManager(this);
    auto* openSource = new QToolButton;
    openSource->setText("Выбрать…");
    openSource->setPopupMode(QToolButton::InstantPopup);
    auto* sourceMenu = new QMenu(openSource);
    sourceMenu->addAction("Фильм…", this, &MainWindow::on_browse_file_pb_clicked);
    sourceMenu->addAction("Папка…", this, &MainWindow::on_browse_folder_pb_clicked);
    openSource->setMenu(sourceMenu);
    ui->browse_file_pb->hide();
    ui->browse_folder_pb->hide();
    ui->browseLayout->addWidget(openSource);
    ui->browseLayout->addWidget(ui->mode_cb);
    ui->browseLayout->addWidget(ui->start_pb);
    ui->pipelineLayout->removeItem(ui->startLayout);
    delete ui->startLayout;
    ui->pipelineLayout->setContentsMargins(22, 12, 22, 10);
    ui->pipelineLayout->setSpacing(10);

    auto* split = new QSplitter(Qt::Vertical);
    browser = new RunBrowser;
    auto* publishing = new PublishPage;
    connect(publishing, &PublishPage::publicationJobsChanged, browser, &RunBrowser::setPublicationJobs);
    connect(browser, &RunBrowser::batchPlanRequested, this, [this, publishing] {
        publishing->planBatch(browser);
    });
    ui->tabWidget->insertTab(1, publishing, "Отложенная загрузка");
    connect(browser, &RunBrowser::scheduleRequested, this, [this, publishing](const QString& file,
            const QString& title, const QString& caption) {
        publishing->useClip(file, title, caption);
        ui->tabWidget->setCurrentWidget(publishing);
    });
    logView = new QPlainTextEdit;
    logView->setObjectName("runLog");
    logView->setReadOnly(true);
    logView->setMaximumBlockCount(12000);
    split->addWidget(browser);
    split->addWidget(logView);
    split->setStretchFactor(0, 4);
    split->setStretchFactor(1, 1);
    logView->hide();
    ui->pipelineLayout->addWidget(split, 1);
    auto* footer = new QHBoxLayout;
    stageLabel = new QLabel("Готово к запуску");
    stageLabel->setTextFormat(Qt::PlainText);
    stageLabel->setMinimumWidth(0);
    stageLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    footer->addWidget(stageLabel, 1);
    auto* copyLog = new QPushButton("Скопировать");
    logFolder = new QPushButton("Папка логов");
    logToggle = new QPushButton("Показать лог");
    logToggle->setCheckable(true);
    copyLog->hide();
    footer->addWidget(copyLog);
    footer->addWidget(logFolder);
    footer->addWidget(logToggle);
    ui->pipelineLayout->addLayout(footer);
    connect(logToggle, &QPushButton::toggled, this, [this, copyLog](bool visible) {
        logView->setVisible(visible);
        copyLog->setVisible(visible);
        logToggle->setText(visible ? "Свернуть лог" : "Показать лог");
    });
    connect(copyLog, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(logView->toPlainText()); });
    connect(logFolder, &QPushButton::clicked, this, [this] {
        const auto path = queueRunning || browser->logDirectory().isEmpty() ? logPath : browser->logDirectory();
        if (QFileInfo(path).isDir()) QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        else appendLog("Открой сохранённый прогон или запусти обработку, чтобы появились логи.");
    });
    connect(Manager, &PipelineManager::logMessage, this, &MainWindow::appendLog);
    connect(Manager, &PipelineManager::fileResultReady, this, [this](const FileRunResult& file) {
        browser->addCompletedRun(file.outputDirectory, !file.outputs.isEmpty());
    });
    connect(Manager, &PipelineManager::queueSummaryReady, this, [this](const QueueRunSummary& result) {
        stageLabel->setText(result.text());
        stageLabel->setToolTip(result.text());
    });
    connect(Manager, &PipelineManager::queueFinished, this, [this, openSource] {
        queueRunning = false;
        ui->start_pb->setEnabled(true);
        ui->mode_cb->setEnabled(true);
        ui->browse_le->setEnabled(true);
        openSource->setEnabled(true);
        runOptions->setEnabled(true);
        m_settingsContent->setEnabled(true);
        if (chkS3UnknownRetry) chkS3UnknownRetry->setChecked(false);
        auto& settings = AppSettings::instance();
        settings.load();
        settings.s3AllowUnknownRetry = false;
    });
    connect(ui->start_pb, &QPushButton::clicked, openSource, [this, openSource] {
        openSource->setEnabled(!queueRunning);
    });

    buildStoryOptions();
    buildSettingsTab();
    loadSettingsToUi();
    QSettings preferences("ContentCreator", "ContentMachine");
    ui->mode_cb->setCurrentIndex(qBound(0, preferences.value("ui/mode").toInt(), 1));
    ui->browse_le->setText(preferences.value("ui/source").toString());
    ui->browse_le->setToolTip(ui->browse_le->text());
    connect(ui->mode_cb, &QComboBox::currentIndexChanged, this, [](int index) {
        QSettings("ContentCreator", "ContentMachine").setValue("ui/mode", index);
    });
    connect(ui->browse_le, &QLineEdit::textChanged, this, [this](const QString& path) {
        ui->browse_le->setToolTip(path);
        QSettings("ContentCreator", "ContentMachine").setValue("ui/source", path);
    });
}

MainWindow::~MainWindow()
{
    delete ui;
}

static QString timedLog(const QString& msg)
{
    return QString("[%1] %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss"), msg);
}

void MainWindow::appendLog(const QString& msg)
{
    logView->appendPlainText(timedLog(msg));
    if (msg.startsWith("Логи текущего прогона: ")) logPath = msg.mid(QString("Логи текущего прогона: ").size());
    const bool error = msg.startsWith("[ОШИБКА");
    if (error) logToggle->setChecked(true);
    if (msg.contains("OUTCOME_UNKNOWN") && runOptionsToggle) runOptionsToggle->setChecked(true);
    if (!queueRunning && !error) return;
    static const QRegularExpression stage("^(Шаг |LLM |Пересказ |V5: |Рендер |Клип готов)");
    if (msg.startsWith("=== Файл: ")) activeSource = msg.mid(10).section(" ===", 0, 0).trimmed();
    if (stage.match(msg).hasMatch() || error) {
        const QString text = activeSource.isEmpty() ? msg : activeSource + " · " + msg;
        stageLabel->setText(text);
        stageLabel->setToolTip(text);
    }
}

void MainWindow::openResult(const QString& path)
{
    browser->open(path);
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    if (!queueRunning && event->mimeData()->hasUrls() && event->mimeData()->urls().first().isLocalFile())
        event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* event)
{
    if (queueRunning || !event->mimeData()->hasUrls()) return;
    const auto path = event->mimeData()->urls().first().toLocalFile();
    if (!path.isEmpty()) {
        ui->browse_le->setText(path);
        event->acceptProposedAction();
    }
}

// ---------- выбор входных данных ----------

void MainWindow::on_browse_file_pb_clicked()
{
    QSettings settings("ContentCreator", "ContentMachine");
    QString lastPath = settings.value("LastVideoPath", QDir::homePath()).toString();

    QString filePath = QFileDialog::getOpenFileName(
        this, "Выбрать видеофайл", lastPath,
        "Видео (*.mkv *.mp4 *.m4v *.avi *.webm);;Все файлы (*.*)");

    if (!filePath.isEmpty()) {
        ui->browse_le->setText(filePath);
        settings.setValue("LastVideoPath", QFileInfo(filePath).absolutePath());
    }
}

void MainWindow::on_browse_folder_pb_clicked()
{
    QSettings settings("ContentCreator", "ContentMachine");
    QString lastPath = settings.value("LastVideoPath", QDir::homePath()).toString();

    QString dirPath = QFileDialog::getExistingDirectory(
        this, "Выбрать папку", lastPath,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);

    if (!dirPath.isEmpty()) {
        ui->browse_le->setText(dirPath);
        settings.setValue("LastVideoPath", dirPath);
    }
}

void MainWindow::buildStoryOptions()
{
    auto* toggle = new QPushButton("Параметры запуска");
    runOptionsToggle = toggle;
    toggle->setCheckable(true);
    ui->browseLayout->insertWidget(ui->browseLayout->count() - 1, toggle);
    runOptions = new QWidget;
    auto* layout = new QVBoxLayout(runOptions);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* row = new QHBoxLayout;
    layout->addLayout(row);
    row->setContentsMargins(0, 3, 0, 3);
    runRu = new QCheckBox("RU");
    runEn = new QCheckBox("EN");
    runMin = new QSpinBox;
    runMax = new QSpinBox;
    for (auto* spin : {runMin, runMax}) {
        spin->setRange(5, 1200);
        spin->setSuffix(" с");
    }
    row->addWidget(new QLabel("Языки"));
    row->addWidget(runRu);
    row->addWidget(runEn);
    row->addSpacing(12);
    row->addWidget(new QLabel("Длительность"));
    row->addWidget(runMin);
    row->addWidget(runMax);
    auto* background = new QCheckBox("Фоновая музыка");
    row->addWidget(background);
    connect(background, &QCheckBox::toggled, Manager, &PipelineManager::setV5Background);
    auto* library = new QPushButton("Библиотека музыки…");
    row->addWidget(library);
    auto* window = new QProcess(runOptions);
    connect(library, &QPushButton::clicked, this, [window, library] {
        const QDir dir(QCoreApplication::applicationDirPath());
        library->setEnabled(false);
        window->start(dir.absoluteFilePath("../v5_edit_env/Scripts/pythonw.exe"),
                      {dir.filePath("scripts/v5_music_window.py"), AppSettings::instance().settingsFilePath()});
    });
    connect(window, &QProcess::finished, this, [this, library, window](int code, auto) {
        library->setEnabled(true);
        if (code) appendLog("[ОШИБКА] Библиотека музыки: " + QString::fromUtf8(window->readAllStandardError()).right(800));
    });
    connect(window, &QProcess::errorOccurred, this, [this, library, window](auto) {
        library->setEnabled(true);
        appendLog("[ОШИБКА] " + window->errorString());
    });
    row->addStretch();
    chkS3UnknownRetry = new QCheckBox("Разрешить повтор запросов LLM с неизвестным результатом");
    chkS3UnknownRetry->setToolTip("Предыдущий запрос мог уже быть оплачен. Разрешение действует только на следующий запуск.");
    layout->addWidget(chkS3UnknownRetry);
    chkS3UnknownRetry->hide();
    ui->pipelineLayout->insertWidget(1, runOptions);
    runOptions->hide();
    connect(toggle, &QPushButton::toggled, runOptions, &QWidget::setVisible);
    connect(ui->mode_cb, &QComboBox::currentIndexChanged, this, [this, background, library](int index) {
        chkS3UnknownRetry->setVisible(index == 1);
        background->setVisible(index == 1);
        library->setVisible(index == 1);
        const auto& settings = AppSettings::instance();
        runMin->setValue(index == 1 ? settings.s3MinClipSec : settings.minClipSec);
        runMax->setValue(index == 1 ? settings.s3MaxClipSec : settings.maxClipSec);
    });
    background->hide();
    library->hide();
}

void MainWindow::on_start_pb_clicked()
{
    startQueue(ui->mode_cb->currentIndex() == 1 ? PipelineManager::Mode::Stories5 : PipelineManager::Mode::Highlights,
               ui->browse_le->text().trimmed());
}

void MainWindow::startQueue(PipelineManager::Mode mode, const QString& path)
{
    if (!ui->start_pb->isEnabled()) return;
    if (path.isEmpty()) {
        appendLog("[ОШИБКА] Сначала выбери фильм или папку.");
        return;
    }
    saveSettingsFromUi();
    Manager->setMode(mode);
    QFileInfo fi(path);

    QStringList filesToProcess;
    if (fi.isFile()) {
        filesToProcess << fi.absoluteFilePath();
    } else if (fi.isDir()) {
        QStringList filters{"*.mkv", "*.mp4", "*.m4v", "*.avi", "*.webm"};
        QDirIterator it(path, filters, QDir::Files | QDir::NoSymLinks);
        while (it.hasNext())
            filesToProcess.append(it.next());
    }

    if (filesToProcess.isEmpty()) {
        appendLog("[ОШИБКА] Не найдено видеофайлов по пути: " + path);
        return;
    }

    auto& settings = AppSettings::instance();
    if (!runRu->isChecked() && !runEn->isChecked()) {
        appendLog("[ОШИБКА] Выбери хотя бы один язык результата.");
        return;
    }
    if (runMin->value() > runMax->value()) {
        appendLog("[ОШИБКА] Минимальная длительность больше максимальной.");
        return;
    }
    settings.renderRu = runRu->isChecked();
    settings.renderEn = runEn->isChecked();
    settings.s3AllowUnknownRetry = mode == PipelineManager::Mode::Stories5 && chkS3UnknownRetry->isChecked();
    if (mode == PipelineManager::Mode::Stories5) {
        settings.s3MinClipSec = runMin->value();
        settings.s3MaxClipSec = runMax->value();
    } else {
        settings.minClipSec = runMin->value();
        settings.maxClipSec = runMax->value();
    }
    queueRunning = true;
    activeSource.clear();
    logView->clear();
    stageLabel->setText("Подготовка очереди…");
    appendLog(QString("В очередь добавлено файлов: %1").arg(filesToProcess.size()));
    ui->start_pb->setEnabled(false);
    ui->mode_cb->setEnabled(false);
    ui->browse_le->setEnabled(false);
    runOptions->setEnabled(false);
    m_settingsContent->setEnabled(false);
    Manager->setProjectLibrary(ProjectLibrary::root());
    Manager->addFilesToQueue(filesToProcess);
}

// ---------- вкладка настроек ----------
void MainWindow::buildSettingsTab()
{
    auto* resultBox = new QWidget;
    auto* form = new QFormLayout(resultBox);
    auto* modelsBox = new QWidget;
    auto* models = new QFormLayout(modelsBox);
    auto* highlightsBox = new QWidget;
    auto* highlights = new QFormLayout(highlightsBox);
    auto* storyBox = new QWidget;
    auto* story = new QFormLayout(storyBox);
    auto* advancedBox = new QWidget;
    auto* advanced = new QFormLayout(advancedBox);

    auto pathRow = [this, advanced](const QString& label, QLineEdit*& le, bool isFile, const QString& filter = QString()) {
        le = new QLineEdit(this);
        QPushButton* btn = new QPushButton("...", this);
        btn->setFixedWidth(30);
        QHBoxLayout* row = new QHBoxLayout;
        row->addWidget(le);
        row->addWidget(btn);
        connect(btn, &QPushButton::clicked, this, [this, le, isFile, filter]() {
            QString p = isFile
                ? QFileDialog::getOpenFileName(this, "Выбрать файл", QString(), filter)
                : QFileDialog::getExistingDirectory(this, "Выбрать папку");
            if (!p.isEmpty())
                le->setText(p);
        });
        advanced->addRow(label, row);
    };

    pathRow("ffprobe:", leFfprobe, true, "ffprobe (ffprobe.exe);;Все файлы (*.*)");
    pathRow("ffmpeg:", leFfmpeg, true, "ffmpeg (ffmpeg.exe);;Все файлы (*.*)");
    pathRow("whisper-cli:", leWhisperCli, true, "whisper-cli (*.exe);;Все файлы (*.*)");
    pathRow("Модель whisper:", leWhisperModel, true, "ggml модель (*.bin);;Все файлы (*.*)");
    pathRow("VAD-модель (silero):", leWhisperVadModel, true, "ggml silero (*.bin);;Все файлы (*.*)");

    leLlmBaseUrl = new QLineEdit(this);
    models->addRow("LLM base URL:", leLlmBaseUrl);
    leLlmKey = new QLineEdit(this);
    leLlmKey->setEchoMode(QLineEdit::Password);
    models->addRow("LLM API key:", leLlmKey);
    leLlmModel = new QLineEdit(this);
    models->addRow("LLM модель:", leLlmModel);
    spLlmMaxOutput = new QSpinBox(this);
    spLlmMaxOutput->setRange(1, 1000000);
    spLlmMaxOutput->setToolTip("Верхний предел генерации (max_completion_tokens), включая рассуждения. "
                              "Допустимое значение зависит от модели и API-провайдера.");
    advanced->addRow("Максимум выходных токенов:", spLlmMaxOutput);
    spLlmTimeout = new QSpinBox(this);
    spLlmTimeout->setRange(1, 60);
    spLlmTimeout->setSuffix(" мин");
    spLlmTimeout->setToolTip("Сколько ждать один ответ. После тайм-аута запрос автоматически не повторяется: "
                            "сервер мог продолжить генерацию и учесть её расход.");
    advanced->addRow("Ожидание ответа LLM:", spLlmTimeout);

    cbSubsForLlm = new QComboBox(this);
    cbSubsForLlm->addItem("Русские + Английские", "both");
    cbSubsForLlm->addItem("Только русские", "ru");
    cbSubsForLlm->addItem("Только английские", "en");
    highlights->addRow("Субтитры для LLM:", cbSubsForLlm);

    chkRenderRu = new QCheckBox("Рендерить русские версии", this);
    form->addRow(chkRenderRu);
    chkRenderEn = new QCheckBox("Рендерить английские версии", this);
    form->addRow(chkRenderEn);

    spMinClips = new QSpinBox(this); spMinClips->setRange(1, 20);
    form->addRow("Мин. роликов:", spMinClips);
    spMaxClips = new QSpinBox(this); spMaxClips->setRange(1, 20);
    form->addRow("Макс. роликов:", spMaxClips);
    spMinSec = new QSpinBox(this); spMinSec->setRange(5, 600); spMinSec->setSuffix(" сек");
    highlights->addRow("Мин. длина клипа:", spMinSec);
    spMaxSec = new QSpinBox(this); spMaxSec->setRange(10, 1200); spMaxSec->setSuffix(" сек");
    highlights->addRow("Макс. длина клипа:", spMaxSec);
    spChunkChars = new QSpinBox(this); spChunkChars->setRange(5000, 500000); spChunkChars->setSingleStep(5000);
    spChunkChars->setSuffix(" симв.");
    advanced->addRow("Размер чанка Скаута:", spChunkChars);

    leSubtitleStyle = new QLineEdit(this);
    leSubtitleStyle->setToolTip("ASS force_style. Пример: FontName=Segoe UI,FontSize=14,Bold=0,"
                                "PrimaryColour=&H00FFFFFF,Outline=0,Shadow=0,Alignment=2,MarginV=80");
    advanced->addRow("Стиль субтитров:", leSubtitleStyle);

    spPadStart = new QDoubleSpinBox(this); spPadStart->setRange(0.0, 2.0); spPadStart->setSingleStep(0.05); spPadStart->setSuffix(" с");
    advanced->addRow("Паддинг начала сегмента:", spPadStart);
    spPadEnd = new QDoubleSpinBox(this); spPadEnd->setRange(0.0, 2.0); spPadEnd->setSingleStep(0.05); spPadEnd->setSuffix(" с");
    advanced->addRow("Паддинг конца сегмента:", spPadEnd);

    chkDtw = new QCheckBox("Точное выравнивание сабов (whisper DTW)", this);
    chkDtw->setToolTip("Более точные word-таймкоды, чуть медленнее");
    advanced->addRow(chkDtw);
    chkSendFrames = new QCheckBox("LLM сама запрашивает кадры фрагментов (агент)", this);
    chkSendFrames->setToolTip("Вместо нарезки всего фильма модель читает транскрипт, намечает\n"
                              "кандидатов и просит показать кадры именно этих фрагментов.\n"
                              "Требует мультимодальной LLM (Kimi, GPT-4o, Qwen-VL и т.п.).");
    advanced->addRow(chkSendFrames);
    spFrameInterval = new QDoubleSpinBox(this); spFrameInterval->setRange(0.5, 10.0);
    spFrameInterval->setSingleStep(0.5); spFrameInterval->setSuffix(" с");
    spFrameInterval->setToolTip("Плотность кадров в запрошенном агентом фрагменте");
    advanced->addRow("Кадр каждые:", spFrameInterval);
    spAgentTurns = new QSpinBox(this); spAgentTurns->setRange(1, 12);
    advanced->addRow("Запросов кадров:", spAgentTurns);
    spAgentMaxFrames = new QSpinBox(this); spAgentMaxFrames->setRange(5, 200);
    spAgentMaxFrames->setToolTip("Лимит кадров на один запрос (больше — плотнее интервал)");
    advanced->addRow("Кадров на запрос:", spAgentMaxFrames);

    spMinCuesPerHour = new QSpinBox(this); spMinCuesPerHour->setRange(0, 1000); spMinCuesPerHour->setSuffix(" /час");
    spMinCuesPerHour->setToolTip("Дорожка сабов с меньшей плотностью считается forced и отбраковывается.\n"
                                 "Полные сабы: 500–1500/час, forced: < 50/час. 0 — проверка выкл.");
    advanced->addRow("Мин. плотность сабов:", spMinCuesPerHour);

    spEditPause = new QDoubleSpinBox(this); spEditPause->setRange(0.1, 2.0); spEditPause->setSingleStep(0.1); spEditPause->setSuffix(" с");
    advanced->addRow("Разрыв фразы от паузы:", spEditPause);
    spEditMaxPhrase = new QDoubleSpinBox(this); spEditMaxPhrase->setRange(4.0, 40.0);
    spEditMaxPhrase->setSingleStep(1.0); spEditMaxPhrase->setSuffix(" с");
    spEditMaxPhrase->setToolTip("В плотных диалогах пауз почти нет, поэтому фразы режутся ещё и по длине.\n"
                                "Рвём на границе предложения, как только фраза набрала 40% этой длины.");
    advanced->addRow("Макс. длина фразы:", spEditMaxPhrase);
    spEditPadding = new QSpinBox(this); spEditPadding->setRange(0, 500); spEditPadding->setSuffix(" мс");
    advanced->addRow("Паддинг склеек (whisper):", spEditPadding);
    spEditFade = new QSpinBox(this); spEditFade->setRange(0, 100); spEditFade->setSuffix(" мс");
    spEditFade->setToolTip("Аудио-фейды на границах склеек, убирают щелчки. 0 — выкл.");
    advanced->addRow("Фейд на склейках:", spEditFade);

    lePythonPath = new QLineEdit(this);
    advanced->addRow("Python (venv):", lePythonPath);
    leHfToken = new QLineEdit(this); leHfToken->setEchoMode(QLineEdit::Password);
    advanced->addRow("Hugging Face токен:", leHfToken);
    lePyannoteModel = new QLineEdit(this);
    advanced->addRow("Модель pyannote:", lePyannoteModel);

    // ---------- Пересказ 3.0 ----------
    auto* s3Box = new QWidget;
    QFormLayout* s3 = new QFormLayout(s3Box);

    cbS3Asr = new QComboBox(this);
    cbS3Asr->addItem("GigaAM v3 CTC (быстро, GPU)", int(AppSettings::AsrEngine::GigaAmV3Ctc));
    cbS3Asr->addItem("GigaAM v3 e2e (точнее, медленно)", int(AppSettings::AsrEngine::GigaAmV3E2e));
    cbS3Asr->addItem("Parakeet v3 (быстро, GPU)", int(AppSettings::AsrEngine::ParakeetV3));
    cbS3Asr->addItem("whisper.cpp (CUDA)", int(AppSettings::AsrEngine::WhisperCpp));
    cbS3Asr->addItem("faster-whisper (CPU, медленно)", int(AppSettings::AsrEngine::FasterWhisper));
    models->addRow("Движок ASR:", cbS3Asr);

    cbS3AudioMap = new QComboBox(this);
    cbS3AudioMap->addItem("inaSpeechSegmenter (точнее)", int(AppSettings::AudioMapEngine::InaSpeechSegmenter));
    cbS3AudioMap->addItem("zipformer audio-tagging", int(AppSettings::AudioMapEngine::Zipformer));
    cbS3AudioMap->addItem("выкл", int(AppSettings::AudioMapEngine::Off));
    models->addRow("Карта музыки:", cbS3AudioMap);

    cbS3Diar = new QComboBox(this);
    cbS3Diar->addItem("sherpa-onnx (без токена)", int(AppSettings::DiarEngine::SherpaOnnx));
    cbS3Diar->addItem("pyannote (нужен HF токен)", int(AppSettings::DiarEngine::Pyannote));
    cbS3Diar->addItem("выкл", int(AppSettings::DiarEngine::Off));
    models->addRow("Диаризация:", cbS3Diar);

    // локальный pathRow: строки v3 кладём в форму группы, а не в общую
    auto pathRowLocal = [this, s3](const QString& label, QLineEdit*& le, bool isFile,
                                   const QString& filter = QString()) {
        le = new QLineEdit(this);
        QPushButton* btn = new QPushButton("...", this);
        btn->setFixedWidth(30);
        QHBoxLayout* row = new QHBoxLayout;
        row->addWidget(le);
        row->addWidget(btn);
        connect(btn, &QPushButton::clicked, this, [this, le, isFile, filter]() {
            const QString p = isFile
                ? QFileDialog::getOpenFileName(this, "Выбрать файл", QString(), filter)
                : QFileDialog::getExistingDirectory(this, "Выбрать папку");
            if (!p.isEmpty())
                le->setText(p);
        });
        s3->addRow(label, row);
    };

    pathRowLocal("Python (.venv-asr):", leS3Python, true, "python (python.exe);;Все файлы (*.*)");
    pathRowLocal("Папка скриптов:", leS3ScriptsDir, false);
    pathRowLocal("Папка моделей:", leS3ModelDir, false);

    spS3Chunk = new QDoubleSpinBox(this);
    spS3Chunk->setRange(5.0, 25.0);
    spS3Chunk->setSingleStep(1.0);
    spS3Chunk->setSuffix(" с");
    spS3Chunk->setToolTip("Длина чанка ASR. Больше 25 с GigaAM не принимает (падает по форме входа).");
    s3->addRow("Чанк ASR:", spS3Chunk);

    chkS3Review = new QCheckBox("Ревизор: второй движок проверяет весь фильм", this);
    chkS3Review->setToolTip("Перекрёстная проверка транскрипта другим движком — ловит галлюцинации.");
    s3->addRow(chkS3Review);

    cbS3ReviewEngine = new QComboBox(this);
    cbS3ReviewEngine->addItem("Parakeet v3", int(AppSettings::AsrEngine::ParakeetV3));
    cbS3ReviewEngine->addItem("GigaAM v3 CTC", int(AppSettings::AsrEngine::GigaAmV3Ctc));
    cbS3ReviewEngine->addItem("whisper.cpp", int(AppSettings::AsrEngine::WhisperCpp));
    cbS3ReviewEngine->addItem("faster-whisper", int(AppSettings::AsrEngine::FasterWhisper));
    s3->addRow("Движок ревизора:", cbS3ReviewEngine);

    spS3ReviewChunk = new QDoubleSpinBox(this);
    spS3ReviewChunk->setRange(10.0, 120.0);
    spS3ReviewChunk->setSingleStep(5.0);
    spS3ReviewChunk->setSuffix(" с");
    s3->addRow("Чанк ревизора:", spS3ReviewChunk);

    spS3ReviewAgree = new QDoubleSpinBox(this);
    spS3ReviewAgree->setRange(0.0, 1.0);
    spS3ReviewAgree->setSingleStep(0.05);
    spS3ReviewAgree->setToolTip("Ниже этого согласия чанк считается подозрительным.");
    s3->addRow("Мин. согласие ревизора:", spS3ReviewAgree);

    spS3DiarThreshold = new QDoubleSpinBox(this);
    spS3DiarThreshold->setRange(0.1, 2.0);
    spS3DiarThreshold->setSingleStep(0.1);
    spS3DiarThreshold->setToolTip("Порог кластеризации sherpa-onnx. Работает наоборот ожиданиям:\n"
                                  "1.2 → ~3 спикера, 1.0 → ~14, 0.7 → ~33. Рабочее значение — 1.2.");
    s3->addRow("Порог диаризации:", spS3DiarThreshold);

    cbSherpaDevice = new QComboBox(this);
    cbSherpaDevice->addItem("CPU", "cpu");
    cbSherpaDevice->addItem("NVIDIA GPU (CUDA)", "cuda");
    s3->addRow("Устройство sherpa-onnx:", cbSherpaDevice);
    spS3DiarThreads = new QSpinBox(this);
    spS3DiarThreads->setRange(1, 32);
    spS3DiarThreads->setToolTip("Число потоков для операций на CPU.");
    s3->addRow("Потоки диаризации:", spS3DiarThreads);

    chkS3DropMusicLowConf = new QCheckBox("Выбрасывать неуверенные слова в музыке", this);
    chkS3DropMusicLowConf->setToolTip("music + logprob ниже порога → выбросить.\n"
                                      "music + нормальный logprob → оставить: под музыкой часто идёт диалог.");
    s3->addRow(chkS3DropMusicLowConf);

    spS3MinLogprob = new QDoubleSpinBox(this);
    spS3MinLogprob->setRange(-3.0, 0.0);
    spS3MinLogprob->setSingleStep(0.05);
    s3->addRow("Порог logprob:", spS3MinLogprob);

    chkS3DropMusicHard = new QCheckBox("Вырезать всю музыку (осторожно: режет диалог)", this);
    s3->addRow(chkS3DropMusicHard);

    chkS3QuoteCheck = new QCheckBox("Проверять цитаты по транскрипту", this);
    chkS3QuoteCheck->setToolTip("Ловит случай «LLM выдумала реплику» — такой цитаты в транскрипте не будет.");
    s3->addRow(chkS3QuoteCheck);

    spS3MinScore = new QSpinBox(this);
    spS3MinScore->setRange(0, 100);
    spS3MinScore->setToolTip("Клипы ниже порога рубрики отбрасываются. 0 — выкл.");
    s3->addRow("Мин. score:", spS3MinScore);

    spS3MinClip = new QSpinBox(this);
    spS3MinClip->setRange(5, 300);
    spS3MinClip->setSuffix(" с");
    story->addRow("Мин. длина клипа:", spS3MinClip);

    spS3MaxClip = new QSpinBox(this);
    spS3MaxClip->setRange(10, 600);
    spS3MaxClip->setSuffix(" с");
    story->addRow("Макс. длина клипа:", spS3MaxClip);

    spS3MaxSpan = new QSpinBox(this);
    spS3MaxSpan->setRange(0, 86400);
    spS3MaxSpan->setSpecialValueText("Весь фильм");
    spS3MaxSpan->setSuffix(" с");
    spS3MaxSpan->setToolTip("Охват исходного фильма между первым и последним фрагментом ветки.\n"
                            "0 — без ограничения. Длина готового пересказа задаётся отдельно.");
    s3->addRow("Охват исходного фильма:", spS3MaxSpan);

    spS3MaxSegments = new QSpinBox(this);
    spS3MaxSegments->setRange(1, 30);
    s3->addRow("Макс. склеек в клипе:", spS3MaxSegments);
    spS3MaxSegmentSec = new QSpinBox(this);
    spS3MaxSegmentSec->setRange(8, 90); spS3MaxSegmentSec->setSuffix(" с");
    s3->addRow("Ориентир длины блока:", spS3MaxSegmentSec);
    spS3SubtitleFontSize = new QSpinBox(this);
    spS3SubtitleFontSize->setRange(32, 90); spS3SubtitleFontSize->setSuffix(" px");
    story->addRow("Размер субтитров", spS3SubtitleFontSize);
    auto* subtitlePreview = new QLabel;
    subtitlePreview->setAccessibleName("Пример размера субтитров в вертикальном кадре");
    story->addRow("Пример размера", subtitlePreview);
    const auto drawPreview = [subtitlePreview](int size) {
        QPixmap image(162, 288);
        image.fill(QColor("#253239"));
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        QFont font("Segoe UI");
        font.setPixelSize(qMax(1, qRound(size * image.width() / 1080.0)));
        font.setBold(true);
        painter.setFont(font);
        painter.setPen(Qt::white);
        painter.drawText(image.rect().adjusted(8, 0, -8, -46), Qt::AlignHCenter | Qt::AlignBottom, "Посмотрим");
        subtitlePreview->setPixmap(image);
    };
    connect(spS3SubtitleFontSize, &QSpinBox::valueChanged, this, drawPreview);
    drawPreview(spS3SubtitleFontSize->value());
    cbS3RunMode = new QComboBox(this);
    cbS3RunMode->addItems({"Продолжить анализ", "Пересобрать истории по готовой карте", "Полный анализ LLM"});
    story->addRow("Режим запуска:", cbS3RunMode);
    spS3Requests = new QSpinBox(this); spS3Requests->setRange(1, 500);
    s3->addRow("Лимит API-запросов на файл:", spS3Requests);
    chkS3Partial = new QCheckBox("Сохранять годные истории при недоборе количества", this);
    s3->addRow(chkS3Partial);
    auto* importMap = new QPushButton("Использовать карту из старых логов…", this);
    s3->addRow(importMap);
    connect(importMap, &QPushButton::clicked, this, [this]() {
        const auto directory = QFileDialog::getExistingDirectory(this, "Папка запуска с event_map.json и run.json");
        if (directory.isEmpty()) return;
        Manager->setImportLogDirectory(directory);
        cbS3RunMode->setCurrentIndex(1);
        appendLog("При следующем запуске V5 проверю и импортирую карту: " + directory);
    });
    auto* checkModel = new QPushButton("Проверить формат LLM (до 2 API-запросов)", this);
    s3->addRow(checkModel);
    connect(checkModel, &QPushButton::clicked, this, [this, checkModel]() {
        saveSettingsFromUi(); checkModel->setEnabled(false);
        auto* checker = new LlmClient; checker->setParent(this);
        connect(checker, &LlmClient::logMessage, this, &MainWindow::appendLog);
        connect(checker, &LlmClient::modelFormatChecked, this, [this, checker, checkModel](bool ok, const QString& message) {
            appendLog((ok ? "[ФОРМАТ LLM] " : "[ОШИБКА ФОРМАТА LLM] ") + message);
            checkModel->setEnabled(true); checker->deleteLater();
        });
        const auto directory = QFileInfo(AppSettings::instance().settingsFilePath()).absolutePath()
            + "/diagnostics/format_" + QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss_zzz");
        checker->checkModelFormat(directory);
    });

    QPushButton* saveBtn = new QPushButton("Сохранить настройки", this);
    connect(saveBtn, &QPushButton::clicked, this, [this]() {
        saveSettingsFromUi();
        loadSettingsToUi();
        appendLog("Настройки сохранены в " + AppSettings::instance().settingsFilePath());
    });


    // настроек много — общий контейнер с прокруткой
    QWidget* content = new QWidget(this);
    m_settingsContent = content;
    QVBoxLayout* outer = new QVBoxLayout(content);
    auto addSection = [](QVBoxLayout* layout, const QString& name, QWidget* body, bool expanded = false) {
        auto* toggle = new QToolButton;
        toggle->setText(name);
        toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        toggle->setCheckable(true);
        toggle->setChecked(expanded);
        toggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
        layout->addWidget(toggle, 0, Qt::AlignLeft);
        layout->addWidget(body);
        body->setVisible(expanded);
        QObject::connect(toggle, &QToolButton::toggled, body, [toggle, body](bool visible) {
            toggle->setArrowType(visible ? Qt::DownArrow : Qt::RightArrow);
            body->setVisible(visible);
        });
    };
    auto* modelSections = new QWidget;
    auto* modelLayout = new QVBoxLayout(modelSections);
    modelLayout->addWidget(modelsBox);
    addSection(modelLayout, "Дополнительные параметры", advancedBox);
    addSection(modelLayout, "Обработка пересказа и диагностика", s3Box);
    addSection(outer, "Результат", resultBox, true);
    addSection(outer, "Хайлайты", highlightsBox);
    addSection(outer, "Пересказ V5", storyBox);
    addSection(outer, "Модели и обработка", modelSections);
    auto updateDiarization = [this, advanced, s3] {
        const auto engine = AppSettings::DiarEngine(cbS3Diar->currentData().toInt());
        const bool pyannote = engine == AppSettings::DiarEngine::Pyannote;
        const bool sherpa = engine == AppSettings::DiarEngine::SherpaOnnx;
        for (auto* field : {lePythonPath, leHfToken, lePyannoteModel}) advanced->setRowVisible(field, pyannote);
        s3->setRowVisible(cbSherpaDevice, sherpa);
        s3->setRowVisible(spS3DiarThreads, sherpa);
        s3->setRowVisible(spS3DiarThreshold, sherpa);
    };
    connect(cbS3Diar, &QComboBox::currentIndexChanged, this, updateDiarization);
    updateDiarization();

    outer->addWidget(saveBtn);
    outer->addStretch();

    QScrollArea* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    scroll->setFrameShape(QFrame::NoFrame);
    ui->settingsLayout->addWidget(scroll);
}

void MainWindow::loadSettingsToUi()
{
    const AppSettings& s = AppSettings::instance();
    runRu->setChecked(s.renderRu);
    runEn->setChecked(s.renderEn);
    runMin->setValue(ui->mode_cb->currentIndex() == 1 ? s.s3MinClipSec : s.minClipSec);
    runMax->setValue(ui->mode_cb->currentIndex() == 1 ? s.s3MaxClipSec : s.maxClipSec);
    leFfprobe->setText(s.ffprobePath);
    leFfmpeg->setText(s.ffmpegPath);
    leWhisperCli->setText(s.whisperCliPath);
    leWhisperModel->setText(s.whisperModelPath);
    leWhisperVadModel->setText(s.whisperVadModelPath);
    leLlmBaseUrl->setText(s.llmBaseUrl);
    leLlmKey->setText(s.llmApiKey);
    leLlmModel->setText(s.llmModel);
    spLlmTimeout->setValue(s.llmTimeoutMinutes);
    spLlmMaxOutput->setValue(s.llmMaxOutputTokens);

    QString subs = s.subsForLlm == AppSettings::SubsForLlm::RuOnly ? "ru"
                 : s.subsForLlm == AppSettings::SubsForLlm::EnOnly ? "en" : "both";
    cbSubsForLlm->setCurrentIndex(cbSubsForLlm->findData(subs));

    chkRenderRu->setChecked(s.renderRu);
    chkRenderEn->setChecked(s.renderEn);
    spMinClips->setValue(s.minClips);
    spMaxClips->setValue(s.maxClips);
    spMinSec->setValue(s.minClipSec);
    spMaxSec->setValue(s.maxClipSec);
    spChunkChars->setValue(s.scoutChunkChars);
    leSubtitleStyle->setText(s.subtitleStyle);
    spPadStart->setValue(s.padStartSec);
    spPadEnd->setValue(s.padEndSec);
    chkDtw->setChecked(s.whisperDtw);
    chkSendFrames->setChecked(s.agentFramesEnabled);
    spFrameInterval->setValue(s.agentFrameIntervalSec);
    spAgentTurns->setValue(s.agentMaxTurns);
    spAgentMaxFrames->setValue(s.agentMaxFramesPerTurn);
    spMinCuesPerHour->setValue(s.minSubsCuesPerHour);
    spEditPause->setValue(s.editPauseSec);
    spEditMaxPhrase->setValue(s.editMaxPhraseSec);
    spEditPadding->setValue(s.editPaddingMs);
    spEditFade->setValue(s.editAudioFadeMs);
    lePythonPath->setText(s.pythonPath);
    leHfToken->setText(s.hfToken);
    lePyannoteModel->setText(s.pyannoteModel);

    // ---- Пересказ 3.0 ----
    cbS3Asr->setCurrentIndex(qMax(0, cbS3Asr->findData(int(s.s3AsrEngine))));
    cbS3AudioMap->setCurrentIndex(qMax(0, cbS3AudioMap->findData(int(s.s3AudioMapEngine))));
    cbS3Diar->setCurrentIndex(qMax(0, cbS3Diar->findData(int(s.s3DiarEngine))));
    leS3Python->setText(s.s3PythonPath);
    leS3ScriptsDir->setText(s.s3ScriptsDir);
    leS3ModelDir->setText(s.s3ModelDir);
    spS3Chunk->setValue(s.s3ChunkSec);
    chkS3Review->setChecked(s.s3ReviewEnabled);
    cbS3ReviewEngine->setCurrentIndex(qMax(0, cbS3ReviewEngine->findData(int(s.s3ReviewEngine))));
    spS3ReviewChunk->setValue(s.s3ReviewChunkSec);
    spS3ReviewAgree->setValue(s.s3ReviewMinAgree);
    spS3DiarThreshold->setValue(s.s3DiarThreshold);
    cbSherpaDevice->setCurrentIndex(cbSherpaDevice->findData(s.s3SherpaDevice));
    spS3DiarThreads->setValue(s.s3DiarThreads);
    chkS3DropMusicLowConf->setChecked(s.s3DropMusicLowConf);
    spS3MinLogprob->setValue(s.s3MinLogprob);
    chkS3DropMusicHard->setChecked(s.s3DropMusicHard);
    chkS3QuoteCheck->setChecked(s.s3QuoteCheck);
    spS3MinScore->setValue(int(s.s3MinScore));
    spS3MinClip->setValue(int(s.s3MinClipSec));
    cbS3RunMode->setCurrentIndex(int(s.s3RunMode));
    spS3Requests->setValue(s.s3RequestLimit);
    chkS3Partial->setChecked(s.s3AllowPartial);
    spS3MaxClip->setValue(int(s.s3MaxClipSec));
    spS3MaxSpan->setValue(int(s.s3MaxSpanSec));
    spS3MaxSegments->setValue(s.s3MaxSegments);
    spS3MaxSegmentSec->setValue(int(s.s3MaxSegmentSec));
    spS3SubtitleFontSize->setValue(s.s3SubtitleFontSize);
}

void MainWindow::saveSettingsFromUi()
{
    AppSettings& s = AppSettings::instance();
    s.ffprobePath = leFfprobe->text().trimmed();
    s.ffmpegPath = leFfmpeg->text().trimmed();
    s.whisperCliPath = leWhisperCli->text().trimmed();
    s.whisperModelPath = leWhisperModel->text().trimmed();
    s.whisperVadModelPath = leWhisperVadModel->text().trimmed();
    s.llmBaseUrl = leLlmBaseUrl->text().trimmed();
    s.llmApiKey = leLlmKey->text().trimmed();
    s.llmModel = leLlmModel->text().trimmed();
    s.llmTimeoutMinutes = spLlmTimeout->value();
    s.llmMaxOutputTokens = spLlmMaxOutput->value();

    QString subs = cbSubsForLlm->currentData().toString();
    s.subsForLlm = subs == "ru" ? AppSettings::SubsForLlm::RuOnly
                 : subs == "en" ? AppSettings::SubsForLlm::EnOnly
                                : AppSettings::SubsForLlm::Both;

    s.renderRu = chkRenderRu->isChecked();
    s.renderEn = chkRenderEn->isChecked();
    s.minClips = spMinClips->value();
    s.maxClips = spMaxClips->value();
    s.minClipSec = spMinSec->value();
    s.maxClipSec = spMaxSec->value();
    s.scoutChunkChars = spChunkChars->value();
    s.subtitleStyle = leSubtitleStyle->text().trimmed();
    s.padStartSec = spPadStart->value();
    s.padEndSec = spPadEnd->value();
    s.whisperDtw = chkDtw->isChecked();
    s.agentFramesEnabled = chkSendFrames->isChecked();
    s.agentFrameIntervalSec = spFrameInterval->value();
    s.agentMaxTurns = spAgentTurns->value();
    s.agentMaxFramesPerTurn = spAgentMaxFrames->value();
    s.minSubsCuesPerHour = spMinCuesPerHour->value();
    s.editPauseSec = spEditPause->value();
    s.editMaxPhraseSec = spEditMaxPhrase->value();
    s.editPaddingMs = spEditPadding->value();
    s.editAudioFadeMs = spEditFade->value();
    s.pythonPath = lePythonPath->text().trimmed();
    s.hfToken = leHfToken->text().trimmed();
    s.pyannoteModel = lePyannoteModel->text().trimmed();

    // ---- Пересказ 3.0 ----
    s.s3AsrEngine = AppSettings::AsrEngine(
        cbS3Asr->currentData().isValid() ? cbS3Asr->currentData().toInt()
                                         : int(s.s3AsrEngine));
    s.s3AudioMapEngine = AppSettings::AudioMapEngine(
        cbS3AudioMap->currentData().isValid() ? cbS3AudioMap->currentData().toInt()
                                              : int(s.s3AudioMapEngine));
    s.s3DiarEngine = AppSettings::DiarEngine(
        cbS3Diar->currentData().isValid() ? cbS3Diar->currentData().toInt()
                                          : int(s.s3DiarEngine));
    s.s3PythonPath = leS3Python->text().trimmed();
    s.s3ScriptsDir = leS3ScriptsDir->text().trimmed();
    s.s3ModelDir = leS3ModelDir->text().trimmed();
    s.s3ChunkSec = spS3Chunk->value();
    s.s3ReviewEnabled = chkS3Review->isChecked();
    s.s3ReviewEngine = AppSettings::AsrEngine(
        cbS3ReviewEngine->currentData().isValid() ? cbS3ReviewEngine->currentData().toInt()
                                                  : int(s.s3ReviewEngine));
    s.s3ReviewChunkSec = spS3ReviewChunk->value();
    s.s3ReviewMinAgree = spS3ReviewAgree->value();
    s.s3DiarThreshold = spS3DiarThreshold->value();
    s.s3SherpaDevice = cbSherpaDevice->currentData().toString();
    s.s3DiarThreads = spS3DiarThreads->value();
    s.s3DropMusicLowConf = chkS3DropMusicLowConf->isChecked();
    s.s3MinLogprob = spS3MinLogprob->value();
    s.s3DropMusicHard = chkS3DropMusicHard->isChecked();
    s.s3QuoteCheck = chkS3QuoteCheck->isChecked();
    s.s3MinScore = spS3MinScore->value();
    s.s3MinClipSec = spS3MinClip->value();
    s.s3RunMode = AppSettings::StoryRunMode(cbS3RunMode->currentIndex());
    s.s3RequestLimit = spS3Requests->value();
    s.s3AllowPartial = chkS3Partial->isChecked();
    s.s3MaxClipSec = spS3MaxClip->value();
    s.s3MaxSpanSec = spS3MaxSpan->value();
    s.s3MaxSegments = spS3MaxSegments->value();
    s.s3MaxSegmentSec = spS3MaxSegmentSec->value();
    s.s3SubtitleFontSize = spS3SubtitleFontSize->value();
    s.save();
}
