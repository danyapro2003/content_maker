#pragma once

#include <QWidget>
#include <QHash>
#include <QFutureWatcher>
#include <QPixmap>
#include <QQueue>
#include <QSet>
#include <QPair>
#include <QJsonArray>
#include <QJsonObject>

class QAudioOutput;
class QComboBox;
class QLabel;
class QListWidget;
class QMediaPlayer;
class QPlainTextEdit;
class QPushButton;
class QProcess;
class QSlider;
class QStackedWidget;
class QTabWidget;
class QVideoWidget;
class LlmClient;

class RunBrowser : public QWidget
{
    Q_OBJECT
public:
    explicit RunBrowser(QWidget* parent = nullptr);
    ~RunBrowser() override;
    void open(const QString& directory);
    void addCompletedRun(const QString& directory, bool hasOutput);
    void setPublicationJobs(const QJsonArray& jobs);
    QString logDirectory() const { return logs; }
    QJsonArray planCandidates(const QStringList& languages, bool requireLanguageFolder);
signals:
    void scheduleRequested(const QString& file, const QString& title, const QString& caption);
    void batchPlanRequested();

private:
    struct Clip {
        QString logs, runLabel, number, movieTitle;
        QJsonObject sourceText;
        QString translationKey(const QString& language) const;
        QString displayTitle(const QJsonObject& text, const QString& language) const;
        QHash<QString, QString> files;
        QHash<QString, QString> publicationKeys;
        QList<QPair<double, double>> segments;
        bool estimatedSourceRange = false;
        double duration = 0;
        static QString publicationText(const QJsonObject& text);
    };
    void chooseFolder();
    void chooseLibrary();
    void showProjects();
    void showCategories(const QString& project);
    void openCategory(const QString& categoryPath);
    void showRuns(const QString& filter);
    QJsonObject loadRun(const QString& directory, const QString& projectDirectory, QList<Clip>& output);
    void refreshHistory(const QString& selected);
    void selectClip(int row);
    void showClip(qint64 position = 0, bool playing = false);
    void chooseLanguage(const QString& code);
    void requestThumbnail(const QString& path);
    void loadThumbnail();
    void refreshCards(const QString& path);
    void refreshCard(int row);
    void updatePublicationDetails();
    void updateClipText();
    void requestClipTranslation(bool retry = false);
    QJsonObject clipText(const Clip& clip) const;
    QString publicationTitle(const Clip& clip, const QJsonObject& text, const QString& version) const;
    void updateLanguages();
    void openInExplorer() const;
    void resizeEvent(QResizeEvent* event) override;

    QList<Clip> clips;
    QStringList recent;
    QString projectPath, categoryPath;
    QListWidget *projects, *categories;
    QPushButton *libraryButton, *importButton, *backToLibrary;
    QFutureWatcher<QString> importWatcher;
    QString language = "ru";
    QString root, logs, runFilter;
    QHash<QString, QList<QJsonObject>> publicationJobs;
    LlmClient* textTranslator;
    QHash<QString, QJsonObject> translatedText;
    QSet<QString> translating, translationFailed;
    QList<QPushButton*> scheduleButtons, translationButtons;
    bool publicationHistoryLoaded = false, runsChangedDuringPlayback = false;
    int selected = -1;
    QProcess* thumbnailProcess = nullptr;
    QQueue<QString> thumbnails;
    QHash<QString, QPixmap> artwork;
    QHash<QString, double> lengths;
    QLabel *heading, *summary, *title, *playerTitle, *description, *playbackTime, *playerError;
    QLabel *publicationDetails, *playerPublicationDetails;
    QListWidget *cards, *segments, *playerSegments, *otherClips;
    QPlainTextEdit* playerText;
    QTabWidget* playerTabs;
    QComboBox* history;
    QPushButton* batchPlan;
    QPushButton *watch, *caption, *galleryRu, *galleryEn, *playerRu, *playerEn, *play, *locate;
    QStackedWidget* pages;
    QWidget* details;
    QMediaPlayer* player;
    QAudioOutput* audio;
    QVideoWidget* video;
    QSlider* seek;
    qint64 pendingPosition = 0;
    bool resumeAfterLoad = false;
};
