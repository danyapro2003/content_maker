#include "runbrowser.h"
#include "appsettings.h"
#include "llmclient.h"
#include "projectlibrary.h"
#include "publishpage.h"
#include <QtConcurrent/QtConcurrentRun>
#include <QMessageBox>

#include <QAudioOutput>
#include <QClipboard>
#include <QCryptographicHash>
#include <QFile>
#include <QTimer>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMediaPlayer>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QShortcut>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTabWidget>
#include <QVideoWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace {
QString timeLabel(qint64 seconds)
{
    seconds = qMax<qint64>(0, seconds);
    const auto tail = QString("%1:%2").arg(seconds / 60 % 60, 2, 10, QChar('0'))
                        .arg(seconds % 60, 2, 10, QChar('0'));
    return seconds >= 3600 ? QString::number(seconds / 3600) + ":" + tail : tail;
}

QJsonDocument readJson(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()) : QJsonDocument{};
}

QString fileIdentity(const QString& path)
{
    const QFileInfo file(path);
    return file.absoluteFilePath() + "|" + QString::number(file.size()) + "|"
        + QString::number(file.lastModified().toMSecsSinceEpoch());
}

QString detectedLanguage(const QString& path)
{
    const QString name = QFileInfo(path).dir().dirName().toLower();
    return name == "en" ? name : "ru";
}

QString defaultFile(const QHash<QString, QString>& files)
{
    return files.value("ru", files.value("en"));
}

QString publicationKey(QString path, qint64 size, qint64 modified)
{
    path = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef Q_OS_WIN
    path = path.toCaseFolded();
#endif
    return path + "|" + QString::number(size) + "|" + QString::number(modified);
}

double sourceTime(const QJsonValue& value)
{
    if (value.isDouble()) return value.toDouble();
    auto text = value.toString().trimmed().replace(',', '.');
    const auto fields = text.split(':');
    if (fields.size() == 3) {
        const auto time = QTime::fromString(text, "hh:mm:ss.zzz");
        if (time.isValid()) return time.msecsSinceStartOfDay() / 1000.0;
        const auto whole = QTime::fromString(text, "hh:mm:ss");
        return whole.isValid() ? whole.msecsSinceStartOfDay() / 1000.0 : -1.0;
    }
    bool ok;
    const auto seconds = text.toDouble(&ok);
    return ok ? seconds : -1.0;
}

QString movieTitleFromName(QString name)
{
    static const QRegularExpression releaseSuffix(
        R"((?:[. _-]+(?:\d{3,4}p|4k|uhd|fhd|hd|hdr10?|hdtv|web[. _-]?(?:dl|rip)|blu[. _-]?ray|remux|[hx][. ]?26[45]|clips))+$)",
        QRegularExpression::CaseInsensitiveOption);
    name.remove(releaseSuffix);
    return name.replace('.', ' ').replace('_', ' ').simplified();
}
}

QString RunBrowser::Clip::translationKey(const QString& language) const
{
    static const QRegularExpression cyrillic("\\p{Script=Cyrillic}");
    static const QRegularExpression latin("\\p{Script=Latin}");
    const bool hasBody = !sourceText["description"].toString().isEmpty() || !sourceText["caption"].toString().isEmpty();
    for (const auto* name : {"title", "description", "caption"}) {
        const auto field = sourceText[name].toString();
        if (field.isEmpty()) continue;
        const int ru = field.count(cyrillic), en = field.count(latin);
        const bool needsTranslation = language == "en" ? ru > en
            : en > 0 && ru == 0 && (!hasBody || QString(name) != "title");
        if (needsTranslation) {
            return language + "-" + QCryptographicHash::hash(
                QJsonDocument(sourceText).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex();
        }
    }
    return {};
}

QString RunBrowser::Clip::displayTitle(const QJsonObject& text, const QString& language) const
{
    const auto name = text["title"].toString();
    if (!name.isEmpty()) return name;
    return (language == "en" ? "Clip" : "Клип") + (number.isEmpty() ? QString{} : " " + number);
}

QString RunBrowser::Clip::publicationText(const QJsonObject& text)
{
    const auto caption = text["caption"].toString();
    const auto description = text["description"].toString();
    if (caption.isEmpty()) return description;
    if (description.isEmpty() || caption.contains(description)) return caption;
    if (description.contains(caption)) return description;
    return caption + "\n\n" + description;
}

RunBrowser::RunBrowser(QWidget* parent) : QWidget(parent)
{
    textTranslator = new LlmClient;
    textTranslator->setParent(this);
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 6, 0, 0);
    auto* header = new QHBoxLayout;
    auto* labels = new QVBoxLayout;
    heading = new QLabel;
    heading->setObjectName("runHeading");
    heading->setTextFormat(Qt::PlainText);
    summary = new QLabel;
    summary->setObjectName("muted");
    summary->setTextFormat(Qt::PlainText);
    labels->addWidget(heading);
    labels->addWidget(summary);
    header->addLayout(labels, 1);
    history = new QComboBox;
    history->setMaximumWidth(280);
    header->addWidget(history);
    batchPlan = new QPushButton("Распланировать загрузки…");
    header->addWidget(batchPlan);
    connect(batchPlan, &QPushButton::clicked, this, &RunBrowser::batchPlanRequested);
    backToLibrary = new QPushButton;
    header->addWidget(backToLibrary);
    libraryButton = new QPushButton("Папка проектов…");
    header->addWidget(libraryButton);
    importButton = new QPushButton("Импорт клипов…");
    header->addWidget(importButton);
    outer->addLayout(header);

    pages = new QStackedWidget;
    outer->addWidget(pages, 1);
    auto* gallery = new QWidget;
    auto* galleryLayout = new QHBoxLayout(gallery);
    galleryLayout->setContentsMargins(0, 8, 0, 0);
    cards = new QListWidget;
    cards->setObjectName("clipCards");
    cards->setViewMode(QListView::IconMode);
    cards->setMovement(QListView::Static);
    cards->setResizeMode(QListView::Adjust);
    cards->setWrapping(true);
    cards->setWordWrap(true);
    cards->setIconSize({180, 320});
    cards->setGridSize({215, 428});
    galleryLayout->addWidget(cards, 2);
    details = new QWidget;
    details->setMinimumWidth(235);
    details->setObjectName("clipDetails");
    auto* detailLayout = new QVBoxLayout(details);
    title = new QLabel;
    title->setObjectName("clipTitle");
    description = new QLabel;
    for (auto* label : {title, description}) {
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        detailLayout->addWidget(label);
    }
    auto addLanguages = [this](QVBoxLayout* layout, QPushButton*& ru, QPushButton*& en) {
        auto* row = new QHBoxLayout;
        ru = new QPushButton("RU");
        en = new QPushButton("EN");
        for (auto* button : {ru, en}) {
            button->setCheckable(true);
            row->addWidget(button);
        }
        row->addStretch();
        layout->addLayout(row);
        connect(ru, &QPushButton::clicked, this, [this] { chooseLanguage("ru"); });
        connect(en, &QPushButton::clicked, this, [this] { chooseLanguage("en"); });
    };
    addLanguages(detailLayout, galleryRu, galleryEn);
    publicationDetails = new QLabel;
    publicationDetails->setTextFormat(Qt::PlainText);
    publicationDetails->setWordWrap(true);
    detailLayout->addWidget(publicationDetails);
    segments = new QListWidget;
    segments->setWordWrap(true);
    segments->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    detailLayout->addWidget(segments, 1);
    watch = new QPushButton("Смотреть");
    watch->setObjectName("primary");
    detailLayout->addWidget(watch);
    auto addSchedule = [this](QVBoxLayout* layout) {
        auto* translate = new QPushButton("Повторить перевод текста");
        translate->hide();
        translationButtons.append(translate);
        layout->addWidget(translate);
        connect(translate, &QPushButton::clicked, this, [this] { requestClipTranslation(true); });
        auto* button = new QPushButton("Запланировать загрузку…");
        scheduleButtons.append(button);
        layout->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this] {
            if (selected < 0 || selected >= clips.size()) return;
            const auto& clip = clips.at(selected);
            const QString file = clip.files.value(language, defaultFile(clip.files));
            if (file.isEmpty()) return;
            player->pause();
            const auto text = clipText(clip);
            emit scheduleRequested(file, publicationTitle(clip, text, language), Clip::publicationText(text));
        });
    };
    addSchedule(detailLayout);
    galleryLayout->addWidget(details, 1);
    pages->addWidget(gallery);

    auto* viewer = new QWidget;
    auto* viewerLayout = new QVBoxLayout(viewer);
    auto* viewerHeader = new QHBoxLayout;
    auto* back = new QPushButton("‹  К клипам");
    viewerHeader->addWidget(back);
    playerTitle = new QLabel;
    playerTitle->setObjectName("clipTitle");
    playerTitle->setTextFormat(Qt::PlainText);
    viewerHeader->addWidget(playerTitle, 1);
    viewerLayout->addLayout(viewerHeader);
    auto* split = new QHBoxLayout;
    viewerLayout->addLayout(split, 1);
    auto* screen = new QVBoxLayout;
    split->addLayout(screen, 3);
    video = new QVideoWidget;
    video->setObjectName("previewVideo");
    video->setMinimumHeight(160);
    screen->addWidget(video, 1);
    playerError = new QLabel;
    playerError->setWordWrap(true);
    playerError->hide();
    screen->addWidget(playerError);
    auto* side = new QVBoxLayout;
    split->addLayout(side, 2);
    addLanguages(side, playerRu, playerEn);
    playerPublicationDetails = new QLabel;
    playerPublicationDetails->setTextFormat(Qt::PlainText);
    playerPublicationDetails->setWordWrap(true);
    side->addWidget(playerPublicationDetails);
    playerTabs = new QTabWidget;
    playerSegments = new QListWidget;
    playerSegments->setObjectName("playerSegments");
    playerSegments->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    playerSegments->setWordWrap(true);
    playerTabs->addTab(playerSegments, "Нарезки");
    playerText = new QPlainTextEdit;
    playerText->setObjectName("playerClipText");
    playerText->setReadOnly(true);
    playerTabs->addTab(playerText, "Текст");
    otherClips = new QListWidget;
    playerTabs->addTab(otherClips, "Клипы");
    side->addWidget(playerTabs, 1);
    otherClips->setIconSize({44, 70});
    locate = new QPushButton("Показать файл в папке");
    caption = new QPushButton("Скопировать подпись");
    side->addWidget(locate);
    side->addWidget(caption);
    addSchedule(side);

    auto* controls = new QHBoxLayout;
    viewerLayout->addLayout(controls);
    play = new QPushButton("Играть");
    seek = new QSlider(Qt::Horizontal);
    seek->setAccessibleName("Позиция в клипе");
    playbackTime = new QLabel("00:00 / 00:00");
    auto* volume = new QSlider(Qt::Horizontal);
    volume->setAccessibleName("Громкость");
    volume->setRange(0, 100);
    volume->setValue(75);
    volume->setMaximumWidth(90);
    auto* fullscreen = new QPushButton("На весь экран");
    controls->addWidget(play);
    controls->addWidget(seek, 1);
    controls->addWidget(playbackTime);
    controls->addWidget(new QLabel("Звук"));
    controls->addWidget(volume);
    controls->addWidget(fullscreen);
    pages->addWidget(viewer);
    projects = new QListWidget;
    projects->setObjectName("projectList");
    categories = new QListWidget;
    categories->setObjectName("categoryList");
    pages->addWidget(projects);
    pages->addWidget(categories);
    connect(projects, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        showCategories(item->data(Qt::UserRole).toString());
    });
    connect(categories, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        openCategory(item->data(Qt::UserRole).toString());
    });
    for (auto* list : {projects, categories}) {
        list->setSpacing(5);
        list->setMouseTracking(true);
        list->setAlternatingRowColors(false);
        connect(list, &QListWidget::itemEntered, list, [list] {
            list->viewport()->setCursor(Qt::PointingHandCursor);
        });
        connect(list, &QListWidget::viewportEntered, list, [list] {
            list->viewport()->unsetCursor();
        });
        auto* enter = new QShortcut(Qt::Key_Return, list);
        enter->setContext(Qt::WidgetShortcut);
        connect(enter, &QShortcut::activated, list, [list] {
            if (auto* item = list->currentItem()) emit list->itemClicked(item);
        });
    }
    connect(backToLibrary, &QPushButton::clicked, this, [this] {
        if (pages->currentIndex() < 2 && !projectPath.isEmpty()) showCategories(projectPath);
        else showProjects();
    });
    connect(libraryButton, &QPushButton::clicked, this, &RunBrowser::chooseLibrary);
    connect(&importWatcher, &QFutureWatcher<QString>::finished, this, [this] {
        importButton->setEnabled(true);
        libraryButton->setEnabled(true);
        showProjects();
        const auto error = importWatcher.result();
        if (!error.isEmpty()) QMessageBox::warning(this, "Импорт клипов", error);
    });

    player = new QMediaPlayer(this);
    audio = new QAudioOutput(this);
    player->setAudioOutput(audio);
    player->setVideoOutput(video);
    audio->setVolume(.75);
    connect(volume, &QSlider::valueChanged, this, [this](int value) { audio->setVolume(value / 100.0); });
    connect(fullscreen, &QPushButton::clicked, this, [this] { video->setFullScreen(!video->isFullScreen()); });
    fullscreen->setShortcut(Qt::Key_F11);




    auto* escape = new QShortcut(Qt::Key_Escape, video);
    connect(escape, &QShortcut::activated, this, [this] { video->setFullScreen(false); });

    connect(importButton, &QPushButton::clicked, this, &RunBrowser::chooseFolder);
    connect(history, &QComboBox::activated, this, [this](int i) {
        const auto path = history->itemData(i).toString();
        if (categoryPath.isEmpty()) open(path);
        else showRuns(path);
    });
    connect(cards, &QListWidget::currentRowChanged, this, &RunBrowser::selectClip);
    connect(cards, &QListWidget::itemActivated, this, [this] { showClip(0, true); });
    connect(watch, &QPushButton::clicked, this, [this] { showClip(0, true); });
    connect(segments, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        showClip(item->data(Qt::UserRole).toLongLong());
    });
    auto seekToCut = [this](QListWidgetItem* item) {
        if (!item->data(Qt::UserRole).isValid()) return;
        showClip(item->data(Qt::UserRole).toLongLong(),
                 player->playbackState() == QMediaPlayer::PlayingState);
    };
    connect(playerSegments, &QListWidget::itemClicked, this, seekToCut);
    auto* seekCutShortcut = new QShortcut(Qt::Key_Return, playerSegments);
    seekCutShortcut->setContext(Qt::WidgetShortcut);
    connect(seekCutShortcut, &QShortcut::activated, this, [this, seekToCut] {
        if (auto* item = playerSegments->currentItem()) seekToCut(item);
    });
    connect(otherClips, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        cards->setCurrentRow(otherClips->row(item));
        showClip(0, true);
    });
    connect(back, &QPushButton::clicked, this, [this] {
        player->pause();
        if (runsChangedDuringPlayback) showRuns({});
        else pages->setCurrentIndex(0);
        cards->setFocus();
    });
    connect(locate, &QPushButton::clicked, this, &RunBrowser::openInExplorer);
    connect(caption, &QPushButton::clicked, this, [this] {
        if (selected >= 0) QGuiApplication::clipboard()->setText(Clip::publicationText(clipText(clips[selected])));
    });
    connect(play, &QPushButton::clicked, this, [this] {
        player->playbackState() == QMediaPlayer::PlayingState ? player->pause() : player->play();
    });
    connect(seek, &QSlider::sliderMoved, player, &QMediaPlayer::setPosition);
    connect(player, &QMediaPlayer::positionChanged, this, [this](qint64 pos) {
        if (!seek->isSliderDown()) seek->setValue(int(pos));
        playbackTime->setText(timeLabel(pos / 1000) + " / " + timeLabel(qRound64(player->duration() / 1000.0)));
    });
    connect(player, &QMediaPlayer::durationChanged, this, [this](qint64 duration) {
        seek->setRange(0, int(duration));
        playbackTime->setText(timeLabel(player->position() / 1000) + " / " + timeLabel(qRound64(duration / 1000.0)));
    });
    connect(player, &QMediaPlayer::playbackStateChanged, this, [this](auto state) {
        play->setText(state == QMediaPlayer::PlayingState ? "Пауза" : "Играть");
    });
    connect(player, &QMediaPlayer::mediaStatusChanged, this, [this](auto status) {
        if (status != QMediaPlayer::LoadedMedia) return;
        player->setPosition(qMin(pendingPosition, player->duration()));
        if (resumeAfterLoad) player->play();
    });
    connect(player, &QMediaPlayer::errorOccurred, this, [this](auto, const QString& text) {
        playerError->setText("Не удалось открыть видео. " + text);
        playerError->show();
    });

    showProjects();
}


RunBrowser::~RunBrowser()
{
    importWatcher.waitForFinished();
    if (thumbnailProcess) {
        thumbnailProcess->disconnect(this);
        if (thumbnailProcess->state() != QProcess::NotRunning) {
            thumbnailProcess->kill();
            thumbnailProcess->waitForFinished(1000);
        }
    }
    player->disconnect(this);
    player->setSource({});
    player->setVideoOutput(nullptr);
    player->setAudioOutput(nullptr);
}

void RunBrowser::chooseFolder()
{
    const auto folder = QFileDialog::getExistingDirectory(this, "Выбери старую папку с клипами",
        root.isEmpty() ? QDir::homePath() : root);
    if (folder.isEmpty()) return;
    importButton->setEnabled(false);
    libraryButton->setEnabled(false);
    summary->setText("Копирую готовые клипы в библиотеку…");
    importWatcher.setFuture(QtConcurrent::run([library = ProjectLibrary::root(), folder] {
        return ProjectLibrary::importResults(library, folder);
    }));
}

void RunBrowser::chooseLibrary()
{
    const auto path = QFileDialog::getExistingDirectory(this, "Выбери общую папку проектов", ProjectLibrary::root());
    if (path.isEmpty()) return;
    ProjectLibrary::setRoot(path);
    showProjects();
}

void RunBrowser::showProjects()
{
    player->setSource({});
    projectPath.clear();
    categoryPath.clear();
    logs.clear();
    pages->setCurrentWidget(projects);
    history->hide();
    backToLibrary->hide();
    libraryButton->show();
    importButton->show();
    heading->setText("Проекты");
    heading->setToolTip(ProjectLibrary::root());
    projects->clear();
    const QDir library(ProjectLibrary::root());
    for (const auto& folder : library.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase)) {
        const QDir project(folder.absoluteFilePath());
        QStringList present;
        for (const bool story : {false, true}) {
            const auto category = ProjectLibrary::category(story);
            if (!ProjectLibrary::runs(project.filePath(category)).isEmpty()) present.append(category);
        }
        if (present.isEmpty()) continue;
        const auto meta = readJson(project.filePath("project.json")).object();
        const auto title = meta["title"].toString(folder.fileName());
        auto* item = new QListWidgetItem(title + "\n" + present.join("    ·    "), projects);
        item->setData(Qt::UserRole, folder.absoluteFilePath());
        item->setToolTip(folder.absoluteFilePath());
    }
    summary->setText(projects->count() ? library.absolutePath() : "Здесь появятся фильмы после обработки или импорта клипов.");
    batchPlan->setVisible(projects->count() > 0);
}

void RunBrowser::showCategories(const QString& path)
{
    player->setSource({});
    projectPath = path;
    categoryPath.clear();
    logs.clear();
    const QDir project(path);
    pages->setCurrentWidget(categories);
    history->hide();
    batchPlan->hide();
    backToLibrary->setText("‹  К проектам");
    backToLibrary->show();
    libraryButton->hide();
    importButton->hide();
    heading->setText(readJson(project.filePath("project.json")).object()["title"].toString(project.dirName()));
    heading->setToolTip(path);
    summary->setText("Категории");
    categories->clear();
    for (const bool story : {false, true}) {
        const auto category = ProjectLibrary::category(story);
        const auto path = project.filePath(category);
        const auto runs = ProjectLibrary::runs(path);
        if (runs.isEmpty()) continue;
        auto* item = new QListWidgetItem(category, categories);
        item->setData(Qt::UserRole, path);
    }
}

void RunBrowser::openCategory(const QString& path)
{
    recent = ProjectLibrary::runs(path);
    if (recent.isEmpty()) return;
    categoryPath = path;
    showRuns({});
}

void RunBrowser::refreshHistory(const QString& selectedPath)
{
    QSignalBlocker block(history);
    history->clear();
    if (!categoryPath.isEmpty()) history->addItem("Все прогоны", QString{});
    for (const auto& path : recent) {
        const QFileInfo dir(path);
        if (!dir.isDir()) continue;
        const auto manifest = readJson(QDir(path).filePath("result.json")).object();
        const auto finished = QDateTime::fromString(manifest["finished_utc"].toString(), Qt::ISODate);
        const auto name = QFileInfo(manifest["source"].toString()).completeBaseName();
        const auto label = finished.isValid()
            ? (categoryPath.isEmpty() ? name + " · " : QString()) + finished.toLocalTime().toString("dd.MM.yyyy HH:mm")
            : dir.fileName().startsWith("run_") ? dir.fileName() : dir.dir().dirName() + " / " + dir.fileName();
        const auto status = manifest["status"].toString();
        const auto suffix = status == "partial" ? " · Частично" : status == "failed" ? " · Ошибка" : "";
        history->addItem(label + suffix, path);
        history->setItemData(history->count() - 1, path, Qt::ToolTipRole);
    }
    history->setCurrentIndex(selectedPath.isEmpty() ? 0 : history->findData(selectedPath));
    history->setVisible(history->count() > (categoryPath.isEmpty() ? 0 : 1));
}

void RunBrowser::addCompletedRun(const QString& directory, bool hasOutput)
{
    if (!hasOutput) return;
    if (pages->currentWidget() == projects) showProjects();
    else if (pages->currentWidget() == categories) showCategories(projectPath);
    else if (!categoryPath.isEmpty() && QFileInfo(directory).absolutePath() == categoryPath) {
        recent = ProjectLibrary::runs(categoryPath);
        if (runFilter.isEmpty() && pages->currentIndex() == 0) showRuns({});
        else {
            runsChangedDuringPlayback = runFilter.isEmpty();
            refreshHistory(runFilter);
        }
    }
}

void RunBrowser::open(const QString& directory)
{
    if (directory.isEmpty() || !QFileInfo(directory).isDir()) return;
    QDir dir(directory);
    const auto runDirs = QDir(dir.filePath("runs")).entryInfoList({"run_*"}, QDir::Dirs, QDir::Name | QDir::Reversed);
    if (!runDirs.isEmpty()) {
        QString latest;
        for (const auto& item : runDirs) {
            const auto path = item.absoluteFilePath();
            const auto result = readJson(path + "/result.json").object();
            if (result.isEmpty()) continue;
            if (!recent.contains(path)) recent.append(path);
            if (latest.isEmpty() && !result["outputs"].toArray().isEmpty()) latest = path;
        }
        const bool hasLegacy = !QDir(dir.filePath("ru")).entryList({"*.mp4"}, QDir::Files).isEmpty()
            || !QDir(dir.filePath("en")).entryList({"*.mp4"}, QDir::Files).isEmpty();
        if (!latest.isEmpty() && !hasLegacy) {
            open(latest);
            return;
        }
    }

    showRuns(dir.absolutePath());
}

void RunBrowser::showRuns(const QString& filter)
{
    const QString selectedFile = cards->currentRow() >= 0 && selected >= 0 && selected < clips.size()
        ? defaultFile(clips[selected].files) : QString{};
    runFilter = filter;
    runsChangedDuringPlayback = false;
    root = filter.isEmpty() ? categoryPath : filter;
    backToLibrary->setText(projectPath.isEmpty() ? "‹  К проектам" : "‹  К категориям");
    backToLibrary->show();
    libraryButton->hide();
    importButton->hide();
    player->setSource({});
    pages->setCurrentIndex(0);
    clips.clear();
    selected = -1;
    thumbnails.clear();
    cards->clear();
    otherClips->clear();

    const auto paths = filter.isEmpty() ? recent : QStringList{filter};
    QJsonObject identity;
    for (const auto& path : paths) {
        const auto info = loadRun(path, projectPath, clips);
        if (identity.isEmpty()) identity = info;
    }
    logs = identity["log_directory"].toString();
    if (!QFileInfo(logs).isDir()) logs.clear();
    const bool inCategory = !categoryPath.isEmpty();
    auto source = inCategory ? readJson(QDir(projectPath).filePath("project.json")).object()["title"].toString()
        : QFileInfo(identity["source"].toString()).completeBaseName().replace('.', ' ');
    if (source.isEmpty()) source = identity["_title"].toString();
    heading->setText(source.isEmpty() ? QDir(root).dirName() : source);
    heading->setToolTip(root);
    const bool story = inCategory ? QDir(categoryPath).dirName() == ProjectLibrary::category(true)
        : identity["_story"].toBool();
    qsizetype videos = 0;
    for (const auto& clip : clips) videos += clip.files.size();
    QString info = QString("%1  ·  %2 клипов  ·  %3 видео")
        .arg(story ? "Пересказ V5" : "Хайлайты").arg(clips.size()).arg(videos);
    if (paths.size() > 1) info += QString("  ·  Прогонов: %1").arg(paths.size());
    else if (identity["status"] == "partial") info += "  ·  Частичный результат";
    else if (identity["status"] == "failed") info += "  ·  Ошибка";
    summary->setText(clips.isEmpty() ? "В этой папке нет готовых видео. " + identity["error"].toString() : info);
    summary->setToolTip(paths.size() > 1 ? QString{} : identity["error"].toString());
    details->setVisible(!clips.isEmpty());
    batchPlan->hide();
    QPixmap placeholder(180, 320);
    placeholder.fill(QColor("#282f34"));
    int initialRow = 0;
    for (int row = 0; row < clips.size(); ++row) {
        const auto& clip = clips[row];
        auto* card = new QListWidgetItem(QIcon(placeholder), QString{}, cards);
        card->setTextAlignment(Qt::AlignHCenter);
        otherClips->addItem(new QListWidgetItem(QIcon(placeholder), QString{}));
        const auto path = defaultFile(clip.files);
        if (path == selectedFile) initialRow = row;
        refreshCard(row);
        requestThumbnail(path);
    }
    if (!clips.isEmpty()) cards->setCurrentRow(initialRow);
    if (!inCategory && !recent.contains(root)) recent.prepend(root);
    refreshHistory(filter);
}

QJsonObject RunBrowser::loadRun(const QString& directory, const QString& projectDirectory, QList<Clip>& output)
{
    const QDir dir(directory);
    const auto manifest = readJson(dir.filePath("result.json")).object();
    auto fileList = manifest["outputs"].toArray();
    QDir metadataDir = dir;
    for (int i = 0; i < 3 && !metadataDir.exists("stories.json") && !metadataDir.exists("clips.json"); ++i)
        if (!metadataDir.cdUp()) break;
    const auto stories = readJson(metadataDir.filePath("stories.json")).array();
    const auto highlights = readJson(metadataDir.filePath("clips.json"));
    const auto highlightList = highlights.isArray() ? highlights.array() : highlights.object()["clips"].toArray();
    auto identity = manifest.isEmpty() ? readJson(metadataDir.filePath("result.json")).object() : manifest;
    const auto finished = QDateTime::fromString(identity["finished_utc"].toString(), Qt::ISODate);
    const auto runLabel = finished.isValid() ? finished.toLocalTime().toString("dd.MM.yyyy HH:mm") : dir.dirName();
    identity["_story"] = !stories.isEmpty();
    if (!highlightList.isEmpty()) identity["_title"] = highlightList.first().toObject()["media_info"].toObject()["title"];
    const auto project = projectDirectory.isEmpty() ? QJsonObject{}
        : readJson(QDir(projectDirectory).filePath("project.json")).object();
    QString sourcePath = identity["source"].toString();
    if (sourcePath.isEmpty()) sourcePath = project["source"].toString();
    QString movieTitle = identity["movie_title"].toString().simplified();
    if (!movieTitle.isEmpty() && movieTitle == QFileInfo(sourcePath).completeBaseName())
        movieTitle = movieTitleFromName(movieTitle);
    if (movieTitle.isEmpty() && !sourcePath.isEmpty()) {
        const QFileInfo source(sourcePath);
        const auto probe = readJson(source.dir().filePath(source.completeBaseName() + ".json")).object();
        const auto tags = probe["format"].toObject()["tags"].toObject();
        movieTitle = tags["title"].toString(tags["TITLE"].toString()).simplified();
    }
    if (movieTitle.isEmpty()) movieTitle = movieTitleFromName(identity["_title"].toString());
    if (movieTitle.isEmpty()) {
        const auto projectName = project["title"].toString();
        movieTitle = movieTitleFromName(projectName.isEmpty() ? QFileInfo(sourcePath).completeBaseName() : projectName);
    }

    if (manifest.isEmpty()) {
        auto append = [&fileList](const QDir& folder) {
            for (const auto& name : folder.entryList({"*.mp4", "*.m4v", "*.mkv", "*.webm"}, QDir::Files, QDir::Name))
                if (!name.endsWith(".part.mp4")) fileList.append(folder.absoluteFilePath(name));
        };
        append(dir);
        for (const auto* lang : {"ru", "en"}) {
            QDir languageDir(dir);
            if (languageDir.cd(lang)) append(languageDir);
        }
    }
    static const QRegularExpression numberPattern("^(story|clip)_(\\d+)");
    QHash<QString, int> byId;
    for (const auto& value : fileList) {
        QString path = value.toString();
        if (path.isEmpty()) continue;
        path = dir.absoluteFilePath(path);
        const QFileInfo original(path);
        if (!manifest.isEmpty()) {
            const auto local = dir.filePath(original.dir().dirName() + "/" + original.fileName());
            if (QFileInfo::exists(local)) path = local;
        }
        if (!QFileInfo(path).isFile()) continue;
        const auto id = QFileInfo(path).completeBaseName();
        const auto match = numberPattern.match(id);
        const auto index = match.hasMatch() ? match.captured(2).toInt() - 1 : -1;
        const bool story = match.hasMatch() && match.captured(1) == "story";
        if (story) identity["_story"] = true;
        if (!byId.contains(id)) {
            byId.insert(id, output.size());
            Clip clip;
            clip.movieTitle = movieTitle;
            clip.logs = identity["log_directory"].toString();
            clip.runLabel = runLabel;
            const auto list = story ? stories : highlightList;
            const auto item = index >= 0 && index < list.size() ? list.at(index).toObject() : QJsonObject{};
            clip.number = match.captured(2);
            auto name = item["title"].toString().trimmed();
            if (name == id) name.clear();
            auto post = item["caption"].toString().trimmed();
            if (post.isEmpty()) {
                QFile savedCaption(metadataDir.filePath(id + "_caption.txt"));
                if (savedCaption.open(QIODevice::ReadOnly))
                    post = QString::fromUtf8(savedCaption.readAll()).trimmed();
            }
            clip.sourceText = {{"title", name},{"description", item["description"].toString().trimmed()},{"caption",post}};
            for (const auto* code : {"ru","en"}) {
                const auto key = clip.translationKey(code);
                if (key.isEmpty() || translatedText.contains(key)) continue;
                const auto cached = readJson(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                    + "/clip-text/" + key + ".json").object();
                if (!cached.isEmpty()) translatedText.insert(key, cached);
            }
            clip.duration = item["duration_sec"].toDouble();
            for (const auto& segment : item["segments"].toArray()) {
                const auto obj = segment.toObject();
                const auto start = sourceTime(obj["start_time"]);
                const auto end = sourceTime(obj["end_time"]);
                if (start >= 0.0 && end > start) clip.segments.append({start, end});
            }
            if (!story && clip.segments.isEmpty()) {
                const auto start = sourceTime(item["start_time"]);
                const auto end = sourceTime(item["end_time"]);
                if (start >= 0.0 && end > start) {
                    clip.segments.append({start, end});
                    clip.estimatedSourceRange = true;
                }
            }
            output.append(clip);
        }
        auto& clip = output[byId[id]];
        const auto code = detectedLanguage(path);
        if (!clip.files.contains(code)) {
            clip.files.insert(code, path);
            const QFileInfo media(path);
            clip.publicationKeys.insert(code, publicationKey(media.canonicalFilePath(), media.size(),
                                                            media.lastModified().toMSecsSinceEpoch()));
        }
    }
    return identity;
}

void RunBrowser::selectClip(int row)
{
    selected = row;
    if (row < 0 || row >= clips.size()) return;
    const auto& clip = clips[row];
    logs = QFileInfo(clip.logs).isDir() ? clip.logs : QString{};
    for (auto* list : {segments, playerSegments}) list->clear();
    double offset = 0;
    for (const auto& [start, end] : clip.segments) {
        const auto duration = end - start;
        const auto range = QString("%1В фильме %2 – %3  ·  В клипе %4 – %5")
            .arg(clip.estimatedSourceRange ? "≈ " : "", timeLabel(qRound64(start)), timeLabel(qRound64(end)),
                 timeLabel(qRound64(offset)), timeLabel(qRound64(offset + duration)));
        for (auto* list : {segments, playerSegments}) {
            auto* item = new QListWidgetItem(range, list);
            item->setData(Qt::UserRole, qRound64(offset * 1000));
            item->setToolTip("Перейти к началу фрагмента");
        }
        offset += duration;
    }
    segments->setVisible(!clip.segments.isEmpty());
    if (clip.segments.isEmpty()) {
        auto* empty = new QListWidgetItem("Тайминги для этого клипа не сохранились.", playerSegments);
        empty->setFlags(Qt::NoItemFlags);
    }
    otherClips->setCurrentRow(row);
    const auto previousLanguage = language;
    updateLanguages();
    if (language != previousLanguage)
        for (int i = 0; i < clips.size(); ++i) refreshCard(i);
    requestClipTranslation();
    updatePublicationDetails();
}

void RunBrowser::updateLanguages()
{
    if (selected < 0) return;
    const auto& files = clips[selected].files;
    if (!files.contains(language)) language = files.contains("ru") ? "ru" : "en";
    for (auto* button : {galleryRu, playerRu}) {
        button->setEnabled(files.contains("ru"));
        button->setChecked(language == "ru");
        button->setToolTip(files.contains("ru") ? "Русская версия" : "Русская версия недоступна");
    }
    for (auto* button : {galleryEn, playerEn}) {
        button->setEnabled(files.contains("en"));
        button->setChecked(language == "en");
        button->setToolTip(files.contains("en") ? "Английская версия" : "Английская версия недоступна");
    }
}

QJsonObject RunBrowser::clipText(const Clip& clip) const
{
    const auto key = clip.translationKey(language);
    return key.isEmpty() ? clip.sourceText : translatedText.value(key);
}

QString RunBrowser::publicationTitle(const Clip& clip, const QJsonObject& text, const QString& version) const
{
    const auto title = clip.displayTitle(text, version);
    if (clip.movieTitle.isEmpty() || title.compare(clip.movieTitle, Qt::CaseInsensitive) == 0
        || title.endsWith(" | " + clip.movieTitle, Qt::CaseInsensitive)) return title;
    return title + " | " + clip.movieTitle;
}

QJsonArray RunBrowser::planCandidates(const QStringList& languages, bool requireLanguageFolder)
{
    QJsonArray candidates;
    const QDir library(ProjectLibrary::root());
    for (const auto& project : library.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QDir folder(project.absoluteFilePath());
        QList<Clip> projectClips;
        for (bool story : {true, false}) {
            for (const auto& run : ProjectLibrary::runs(folder.filePath(ProjectLibrary::category(story))))
                loadRun(run, folder.absolutePath(), projectClips);
        }
        for (const auto& clip : projectClips) {
            for (const auto& version : languages) {
                const auto path = clip.files.value(version);
                if (path.isEmpty() || (requireLanguageFolder && QFileInfo(path).dir().dirName().toLower() != version))
                    continue;
                const auto key = clip.translationKey(version);
                const auto text = key.isEmpty() ? clip.sourceText : translatedText.value(key);
                QJsonObject item{{"file",path},{"title",publicationTitle(clip,text,version)},{"language",version},
                                 {"caption",Clip::publicationText(text)},{"project",folder.absolutePath()},
                                 {"movie_title",clip.movieTitle.isEmpty() ? folder.dirName() : clip.movieTitle}};
                if (text.isEmpty() && !key.isEmpty()) {
                    item["translation_key"] = key;
                    item["source_text"] = clip.sourceText;
                }
                candidates.append(item);
            }
        }
    }
    return candidates;
}

void RunBrowser::updateClipText()
{
    if (selected < 0 || selected >= clips.size()) return;
    const auto& clip = clips.at(selected);
    const auto text = clipText(clip);
    const auto key = clip.translationKey(language);
    const bool missing = !key.isEmpty() && text.isEmpty();
    const bool failed = missing && translationFailed.contains(key);
    const auto name = clip.displayTitle(text, language);
    title->setText(name);
    playerTitle->setText(name);
    const auto synopsis = text["description"].toString();
    const auto post = text["caption"].toString();
    const QString status = failed ? "Перевод не получен. Повтори запрос или заполни текст перед загрузкой."
        : "Перевожу название, описание и подпись…";
    description->setText(missing ? status : synopsis.size() > 245 ? synopsis.left(242) + "…" : synopsis);
    description->setToolTip(missing ? QString{} : synopsis);
    description->setVisible(missing || !synopsis.isEmpty());
    QStringList sections{"Название\n" + publicationTitle(clip, text, language)};
    if (missing) sections << status;
    if (!synopsis.isEmpty()) sections << "Описание\n" + synopsis;
    if (!post.isEmpty() && post != synopsis) sections << "Подпись к посту\n" + post;
    playerText->setPlainText(sections.join("\n\n"));
    caption->setEnabled(!Clip::publicationText(text).isEmpty());
    for (auto* button : translationButtons) button->setVisible(failed);
    for (auto* button : scheduleButtons) button->setEnabled(!missing || failed);
}

void RunBrowser::requestClipTranslation(bool retry)
{
    if (selected < 0 || selected >= clips.size()) return;
    const auto& clip = clips.at(selected);
    const auto key = clip.translationKey(language);
    if (retry) translationFailed.remove(key);
    if (!key.isEmpty() && !translatedText.contains(key) && !translationFailed.contains(key) && translating.isEmpty()) {
        translating.insert(key);
        textTranslator->translateClipText(clip.sourceText, language, [this, key, target = language](const QJsonObject& result, const QString&) {
            translating.remove(key);
            Clip candidate;
            candidate.sourceText = result;
            if (result.isEmpty() || !candidate.translationKey(target).isEmpty()) translationFailed.insert(key);
            else {
                translatedText.insert(key, result);
                const QDir directory(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/clip-text");
                if (QDir().mkpath(directory.absolutePath())) {
                    QSaveFile file(directory.filePath(key + ".json"));
                    if (file.open(QIODevice::WriteOnly)) {
                        file.write(QJsonDocument(result).toJson(QJsonDocument::Compact));
                        file.commit();
                    }
                }
                for (int i = 0; i < clips.size(); ++i)
                    if (clips.at(i).translationKey(language) == key) refreshCard(i);
            }
            if (pages->currentIndex() < 2) requestClipTranslation();
        });
    }
    updateClipText();
}

void RunBrowser::chooseLanguage(const QString& code)
{
    if (selected < 0 || !clips[selected].files.contains(code)) return;
    const bool changed = language != code;
    language = code;
    updateLanguages();
    if (changed)
        for (int i = 0; i < clips.size(); ++i) refreshCard(i);
    requestClipTranslation();
    if (changed && pages->currentIndex() == 1)
        showClip(player->position(), player->playbackState() == QMediaPlayer::PlayingState);
}

void RunBrowser::showClip(qint64 position, bool playing)
{
    if (selected < 0) return;
    const QUrl url = QUrl::fromLocalFile(clips[selected].files.value(language));
    pendingPosition = position;
    resumeAfterLoad = playing;
    playerError->hide();
    if (pages->currentIndex() != 1) playerTabs->setCurrentWidget(playerSegments);
    pages->setCurrentIndex(1);
    if (player->source() != url) player->setSource(url);
    else {
        player->setPosition(position);
        if (playing) player->play();
        else player->pause();
    }
}

void RunBrowser::openInExplorer() const
{
    if (selected < 0) return;
    const auto path = clips[selected].files.value(language);
#ifdef Q_OS_WIN
    QProcess::startDetached("explorer.exe", {"/select," + QDir::toNativeSeparators(path)});
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
}

void RunBrowser::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (auto* layout = qobject_cast<QBoxLayout*>(details->parentWidget()->layout()))
        layout->setDirection(event->size().width() >= 720 ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    segments->setMaximumHeight(event->size().width() >= 720 ? QWIDGETSIZE_MAX : 90);
}

void RunBrowser::requestThumbnail(const QString& path)
{
    if (artwork.contains(path) && lengths.contains(path)) return;
    thumbnails.enqueue(path);
    loadThumbnail();
}

void RunBrowser::loadThumbnail()
{
    if (thumbnailProcess || thumbnails.isEmpty()) return;
    const auto path = thumbnails.dequeue();
    const auto cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/clip-thumbnails";
    QDir().mkpath(cache);
    const auto key = QCryptographicHash::hash(fileIdentity(path).toUtf8(), QCryptographicHash::Sha256).toHex();
    const auto imagePath = cache + "/" + QString::fromLatin1(key) + ".jpg";

    auto* probe = new QProcess(this);
    thumbnailProcess = probe;
    auto probeDone = [this, probe, path, imagePath](bool ok) {
        bool valid = false;
        const double duration = QString::fromUtf8(probe->readAllStandardOutput()).trimmed().toDouble(&valid);
        if (ok && valid) lengths.insert(path, duration);
        probe->deleteLater();
        auto done = [this, path, imagePath] {
            QPixmap image(imagePath);
            if (!image.isNull()) artwork.insert(path, image);
            refreshCards(path);
            thumbnailProcess = nullptr;
            QTimer::singleShot(0, this, &RunBrowser::loadThumbnail);
        };
        if (QFileInfo::exists(imagePath)) {
            done();
            return;
        }
        auto* extract = new QProcess(this);
        thumbnailProcess = extract;
        connect(extract, &QProcess::finished, this, [extract, done](int, auto) { extract->deleteLater(); done(); });
        connect(extract, &QProcess::errorOccurred, this, [extract, done](auto error) {
            if (error == QProcess::FailedToStart) { extract->deleteLater(); done(); }
        });
        const double frame = qMin(5.0, lengths.value(path, 1.0) / 5);
        extract->start(AppSettings::instance().ffmpegPath, {"-nostdin", "-v", "error", "-y", "-ss",
            QString::number(frame), "-i", path, "-frames:v", "1", "-vf", "scale=180:320:force_original_aspect_ratio=decrease", imagePath});
    };
    connect(probe, &QProcess::finished, this, [probeDone](int code, auto) { probeDone(code == 0); });
    connect(probe, &QProcess::errorOccurred, this, [probeDone](auto error) {
        if (error == QProcess::FailedToStart) probeDone(false);
    });
    probe->start(AppSettings::instance().ffprobePath, {"-v", "error", "-select_streams", "v:0",
        "-show_entries", "stream=duration", "-of", "default=nw=1:nk=1", path});
}

void RunBrowser::refreshCards(const QString& path)
{
    for (int i = 0; i < clips.size() && i < cards->count(); ++i) {
        if (defaultFile(clips[i].files) == path) refreshCard(i);
    }
}

void RunBrowser::setPublicationJobs(const QJsonArray& jobs)
{
    publicationHistoryLoaded = true;
    publicationJobs.clear();
    for (const auto value : jobs) {
        const auto job = value.toObject();
        const auto key = publicationKey(job["file"].toString(), job["size"].toInteger(), job["modified_ms"].toInteger());
        publicationJobs[key].append(job);
    }
    for (int i = 0; i < clips.size() && i < cards->count(); ++i) refreshCard(i);
    updatePublicationDetails();
}

void RunBrowser::updatePublicationDetails()
{
    if (selected < 0 || selected >= clips.size()) return;
    const auto& clip = clips[selected];
    QStringList lines;
    for (const auto code : {"ru", "en"}) {
        if (!clip.publicationKeys.contains(code)) continue;
        const auto found = publicationJobs.constFind(clip.publicationKeys.value(code));
        if (found == publicationJobs.cend()) continue;
        for (const auto& job : found.value())
            lines.append(QString("%1 · %2 / %3 — %4").arg(QString(code).toUpper(),
                job["platform"].toString(), job["name"].toString(), PublishPage::stateName(job)));
    }
    const auto empty = publicationHistoryLoaded ? "В очереди загрузок записей нет" : "Загрузка истории публикаций…";
    auto shown = lines.mid(0, 4);
    if (lines.size() > shown.size()) shown.append(QString("Ещё %1 · наведи, чтобы увидеть все").arg(lines.size()-shown.size()));
    for (auto* label : {publicationDetails, playerPublicationDetails}) {
        label->setText(shown.isEmpty() ? empty : shown.join("\n"));
        label->setToolTip(lines.join("\n").toHtmlEscaped().replace("\n", "<br>"));
    }
}

void RunBrowser::refreshCard(int row)
{
    const auto& clip = clips[row];
    auto* card = cards->item(row);
    auto* other = otherClips->item(row);
    const auto path = defaultFile(clip.files);
    const auto image = artwork.value(path);
    if (!image.isNull()) {
        card->setIcon(QIcon(image));
        other->setIcon(QIcon(image));
    }
    const auto clipLanguage = clip.files.contains(language) ? language : (clip.files.contains("ru") ? "ru" : "en");
    const auto key = clip.translationKey(clipLanguage);
    const auto clipName = clip.displayTitle(key.isEmpty() ? clip.sourceText : translatedText.value(key), clipLanguage);
    QString label = clipName;
    const double duration = lengths.value(path, clip.duration);
    if (duration > 0) label += "\n" + timeLabel(qRound64(duration));
    label += clip.files.contains("ru") ? "  ·  RU" : "";
    label += clip.files.contains("en") ? "  ·  EN" : "";
    if (runFilter.isEmpty() && recent.size() > 1) label += "\n" + clip.runLabel;

    QStringList states;
    for (const auto& key : clip.publicationKeys) {
        const auto found = publicationJobs.constFind(key);
        if (found == publicationJobs.cend()) continue;
        for (const auto& job : found.value()) states.append(job["state"].toString());
    }
    QStringList badges;
    if (states.contains("waiting") || states.contains("running") || states.contains("processing"))
        badges.append("В очереди");
    if (states.contains("accepted")) badges.append("Отправлен");
    if (states.contains("manual") || states.contains("unknown") || states.contains("failed"))
        badges.append("Проверь");
    if (badges.isEmpty() && publicationHistoryLoaded)
        badges.append(states.contains("cancelled") ? "Отменён" : "Без загрузок");
    if (!badges.isEmpty()) label += "\n" + badges.join(" · ");
    card->setText(label);
    other->setText(label);
    const auto tooltip = clipName + "\nПрогон · " + clip.runLabel;
    card->setToolTip(tooltip);
    other->setToolTip(tooltip);
}
