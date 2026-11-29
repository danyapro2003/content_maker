#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include "pipelinemanager.h"

class RunBrowser;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QLineEdit;
class QComboBox;
class QCheckBox;
class QSpinBox;
class QDoubleSpinBox;

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;
    void openResult(const QString& path);
protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;


private slots:
    void on_browse_file_pb_clicked();
    void on_browse_folder_pb_clicked();
    void on_start_pb_clicked();

private:
    void buildStoryOptions();
    void startQueue(PipelineManager::Mode mode, const QString& path);
    void buildSettingsTab();
    void loadSettingsToUi();
    void saveSettingsFromUi();
    void appendLog(const QString& msg);
    RunBrowser* browser = nullptr;
    QLabel* stageLabel = nullptr;
    QPlainTextEdit* logView = nullptr;
    QPushButton* logToggle = nullptr;
    QPushButton* logFolder = nullptr;
    QString logPath;
    QString activeSource;
    bool queueRunning = false;
    QWidget* runOptions = nullptr;
    QPushButton* runOptionsToggle = nullptr;
    QCheckBox* runRu = nullptr;
    QCheckBox* runEn = nullptr;
    QSpinBox* runMin = nullptr;
    QSpinBox* runMax = nullptr;

    Ui::MainWindow *ui;
    PipelineManager* Manager;

    // виджеты вкладки настроек
    QLineEdit* leFfprobe = nullptr;
    QLineEdit* leFfmpeg = nullptr;
    QLineEdit* leWhisperCli = nullptr;
    QLineEdit* leWhisperModel = nullptr;
    QLineEdit* leWhisperVadModel = nullptr;
    QLineEdit* leLlmBaseUrl = nullptr;
    QLineEdit* leLlmKey = nullptr;
    QLineEdit* leLlmModel = nullptr;
    QSpinBox* spLlmTimeout = nullptr;
    QSpinBox* spLlmMaxOutput = nullptr;
    QComboBox* cbSubsForLlm = nullptr;
    QCheckBox* chkRenderRu = nullptr;
    QCheckBox* chkRenderEn = nullptr;
    QSpinBox* spMinClips = nullptr;
    QSpinBox* spMaxClips = nullptr;
    QSpinBox* spMinSec = nullptr;
    QSpinBox* spMaxSec = nullptr;
    QSpinBox* spChunkChars = nullptr;
    QLineEdit* leSubtitleStyle = nullptr;

    QDoubleSpinBox* spPadStart = nullptr;
    QDoubleSpinBox* spPadEnd = nullptr;
    QCheckBox* chkDtw = nullptr;
    QCheckBox* chkSendFrames = nullptr;
    QDoubleSpinBox* spFrameInterval = nullptr;
    QSpinBox* spAgentTurns = nullptr;
    QSpinBox* spAgentMaxFrames = nullptr;
    QSpinBox* spMinCuesPerHour = nullptr;

    QDoubleSpinBox* spEditPause = nullptr;
    QDoubleSpinBox* spEditMaxPhrase = nullptr;
    QSpinBox* spEditPadding = nullptr;
    QSpinBox* spEditFade = nullptr;
    QLineEdit* lePythonPath = nullptr;
    QLineEdit* leHfToken = nullptr;
    QLineEdit* lePyannoteModel = nullptr;

    // ---- настройки «Пересказ 3.0» ----
    QComboBox* cbS3Asr = nullptr;
    QComboBox* cbS3AudioMap = nullptr;
    QComboBox* cbS3Diar = nullptr;
    QLineEdit* leS3Python = nullptr;
    QLineEdit* leS3ScriptsDir = nullptr;
    QLineEdit* leS3ModelDir = nullptr;
    QDoubleSpinBox* spS3Chunk = nullptr;
    QCheckBox* chkS3Review = nullptr;
    QComboBox* cbS3ReviewEngine = nullptr;
    QDoubleSpinBox* spS3ReviewChunk = nullptr;
    QDoubleSpinBox* spS3ReviewAgree = nullptr;
    QDoubleSpinBox* spS3DiarThreshold = nullptr;
    QComboBox* cbSherpaDevice = nullptr;
    QSpinBox* spS3DiarThreads = nullptr;
    QCheckBox* chkS3DropMusicLowConf = nullptr;
    QDoubleSpinBox* spS3MinLogprob = nullptr;
    QCheckBox* chkS3DropMusicHard = nullptr;
    QCheckBox* chkS3QuoteCheck = nullptr;
    QSpinBox* spS3MinScore = nullptr;
    QSpinBox* spS3MinClip = nullptr;
    QSpinBox* spS3MaxClip = nullptr;
    QSpinBox* spS3MaxSpan = nullptr;
    QSpinBox* spS3MaxSegments = nullptr;
    QSpinBox* spS3MaxSegmentSec = nullptr;
    QSpinBox* spS3SubtitleFontSize = nullptr;
    QComboBox* cbS3RunMode = nullptr;
    QSpinBox* spS3Requests = nullptr;
    QCheckBox* chkS3Partial = nullptr;
    QCheckBox* chkS3UnknownRetry = nullptr;
    QWidget* m_settingsContent = nullptr;
};
#endif // MAINWINDOW_H
