#pragma once

#include <QJsonObject>
#include <QJsonArray>
#include <QWidget>
#include <functional>

class QComboBox;
class QDateTimeEdit;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class RunBrowser;

class PublishPage : public QWidget {
    Q_OBJECT
public:
    explicit PublishPage(QWidget* parent = nullptr);
    ~PublishPage() override;
    void useClip(const QString& path, const QString& title, const QString& caption);
    void planBatch(RunBrowser* library);
    static QString stateName(const QJsonObject& job);

signals:
    void publicationJobsChanged(const QJsonArray& jobs);

private:
    void connectAccount();
    void editAccountLanguage();
    void networkDialog();
    void schedule();
    void confirmTikTokPosts(QJsonObject request);
    void command(QJsonObject request, std::function<void(const QJsonObject&)> replyHandler = {});
    void reviewBatch(const QJsonObject& reply, const QJsonObject& zoneIds);
    void refresh(const QJsonObject& data);
    void updateControls();
    void moveSelected();
    QJsonObject selectedJob() const;

    QLineEdit *file, *title, *sourceUrl;
    QPlainTextEdit* caption;
    QDateTimeEdit* due;
    QComboBox* privacy;
    QListWidget* accounts;
    QTableWidget* jobs;
    QLabel *status, *destinationHint;
    QPushButton *add, *accountLanguage, *remove, *plan, *move, *cancel, *studio, *confirm, *copy, *cancelSignIn;
    bool editing = false, dispatching = false, reading = false, refreshAgain = false;
    qint64 nextDue = -1, lastRead = 0;
    QJsonArray availableAccounts;
    QJsonObject networkSettings;
};
