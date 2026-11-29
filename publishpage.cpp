#include "publishpage.h"
#include "projectlibrary.h"
#include "runbrowser.h"
#include "llmclient.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QCheckBox>
#include <QDateTimeEdit>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QMessageBox>
#include <QMediaPlayer>
#include <QAudioOutput>
#include <QVideoWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QSaveFile>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTimeZone>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace {
const QString instagramLogin = QStringLiteral("instagram_login");
const QString tiktokDirect = QStringLiteral("tiktok_direct");

QDateTimeEdit* dateField(QDateTime value)
{
    value.setTime(QTime(value.time().hour(), value.time().minute()));
    auto* field = new QDateTimeEdit(value);
    field->setDisplayFormat("dd.MM.yyyy  HH:mm");
    field->setCalendarPopup(true);
    return field;
}

void fillAccounts(QListWidget* list, const QJsonArray& entries, bool batch,
                  const QSet<qint64>& checked = {}, qint64 current = -1)
{
    list->clear();
    QString previous;
    for (const auto& entry : entries) {
        const auto account = entry.toObject();
        const auto platform = account["platform"].toString();
        const bool rutube = platform.startsWith("RUTUBE");
        const bool directInstagram = account["auth_method"].toString() == instagramLogin;
        if (batch && (rutube || directInstagram)) continue;
        const auto group = rutube ? QString("RUTUBE") : platform;
        if (group != previous) {
            auto* header = new QListWidgetItem(group, list);
            auto font = header->font();
            font.setBold(true);
            header->setFont(font);
            header->setFlags(Qt::ItemIsEnabled);
            previous = group;
        }
        QString name = account["name"].toString();
        const auto language = account["language"].toString();
        if (!language.isEmpty()) name += " · " + language.toUpper();
        if (rutube) name += platform == "RUTUBE API" ? " · API" : " · Студия";
        if (platform == "Instagram Reels") name += directInstagram ? " · Instagram Login" : " · Facebook";
        if (platform == "TikTok") name += account["auth_method"].toString() == tiktokDirect ? " · Direct Post" : " · во входящие";
        auto* item = new QListWidgetItem(name, list);
        const auto id = account["id"].toInteger();
        item->setData(Qt::UserRole, id);
        item->setData(Qt::UserRole+1, platform);
        item->setData(Qt::UserRole+2, directInstagram);
        item->setData(Qt::UserRole+3, language);
        item->setData(Qt::UserRole+4, account["auth_method"].toString());
        item->setCheckState(checked.contains(id) ? Qt::Checked : Qt::Unchecked);
        if (id == current) list->setCurrentItem(item);
    }
}
}

QString PublishPage::stateName(const QJsonObject& job)
{
    const auto state = job["state"].toString();
    if ((state == "waiting" || state == "processing") && job["detail"].toString().startsWith("Ожидаю локальный HTTP-прокси"))
        return "Ожидает прокси";
    if (state == "waiting") return "В очереди";
    if (state == "running") return "Отправляется";
    if (state == "processing") return "Обработка · " + job["platform"].toString();
    if (state == "manual") return "Ожидает в Студии";
    if (state == "unknown") return "Проверь аккаунт";
    if (state == "failed") return "Ошибка";
    if (state == "cancelled") return "Отменено";
    return job["detail"].toString();
}

PublishPage::PublishPage(QWidget* parent) : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 12, 22, 12);
    auto* heading = new QLabel("Расписание загрузок");
    heading->setObjectName("runHeading");
    auto* header = new QHBoxLayout;
    header->addWidget(heading, 1);
    auto* network = new QPushButton("Прокси площадок…");
    header->addWidget(network);
    connect(network, &QPushButton::clicked, this, &PublishPage::networkDialog);
    layout->addLayout(header);
    auto* explanation = new QLabel("Загрузки идут по очереди, пока приложение открыто. Если компьютер был выключен, просроченные задания отправятся при следующем запуске Content Clipper.");
    explanation->setWordWrap(true);
    explanation->setObjectName("muted");
    layout->addWidget(explanation);

    auto* compose = new QHBoxLayout;
    layout->addLayout(compose);
    auto* clipBox = new QGroupBox("Клип");
    compose->addWidget(clipBox, 3);
    auto* fields = new QFormLayout(clipBox);
    auto* fileRow = new QHBoxLayout;
    file = new QLineEdit;
    file->setReadOnly(true);
    file->setPlaceholderText("Готовый MP4 из проекта или с диска");
    auto* browse = new QPushButton("Выбрать…");
    fileRow->addWidget(file, 1);
    fileRow->addWidget(browse);
    fields->addRow("Файл", fileRow);
    title = new QLineEdit;
    fields->addRow("Название", title);
    caption = new QPlainTextEdit;
    caption->setMaximumHeight(74);
    fields->addRow("Описание", caption);
    due = dateField(QDateTime::currentDateTime().addSecs(3600));
    fields->addRow("Начало (" + due->dateTime().timeZoneAbbreviation() + ")", due);
    sourceUrl = new QLineEdit;
    sourceUrl->setEchoMode(QLineEdit::PasswordEchoOnEdit);
    sourceUrl->setPlaceholderText("Прямая ссылка на этот MP4");
    fields->addRow("Ссылка на MP4", sourceUrl);
    fields->setRowVisible(sourceUrl, false);

    auto* targetBox = new QGroupBox("Куда загрузить");
    compose->addWidget(targetBox, 2);
    auto* targets = new QVBoxLayout(targetBox);
    accounts = new QListWidget;
    accounts->setMinimumHeight(64);
    targets->addWidget(accounts, 1);
    auto* manage = new QHBoxLayout;
    add = new QPushButton("Подключить аккаунт…");
    accountLanguage = new QPushButton("Язык аккаунта…");
    remove = new QPushButton("Отключить");
    manage->addWidget(add);
    manage->addWidget(accountLanguage);
    manage->addWidget(remove);
    manage->addStretch();
    targets->addLayout(manage);
    privacy = new QComboBox;
    privacy->addItem("YouTube · приватное видео", "private");
    privacy->addItem("YouTube · доступ по ссылке", "unlisted");
    privacy->addItem("YouTube · публичное видео", "public");
    targets->addWidget(privacy);
    destinationHint = new QLabel;
    destinationHint->setWordWrap(true);
    destinationHint->setObjectName("muted");
    targets->addWidget(destinationHint);

    auto* action = new QHBoxLayout;
    status = new QLabel;
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    action->addWidget(status, 1);
    cancelSignIn = new QPushButton("Отменить вход");
    cancelSignIn->hide();
    action->addWidget(cancelSignIn);
    plan = new QPushButton("Запланировать");
    plan->setObjectName("primary");
    action->addWidget(plan);
    layout->addLayout(action);

    auto* queueHeading = new QLabel("Очередь и история");
    queueHeading->setObjectName("clipTitle");
    layout->addWidget(queueHeading);
    jobs = new QTableWidget(0, 4);
    jobs->setHorizontalHeaderLabels({"Время", "Клип", "Аккаунт", "Состояние"});
    jobs->verticalHeader()->hide();
    jobs->setShowGrid(false);
    jobs->setWordWrap(false);
    jobs->setSelectionMode(QAbstractItemView::SingleSelection);
    jobs->setSelectionBehavior(QAbstractItemView::SelectRows);
    jobs->setEditTriggers(QAbstractItemView::NoEditTriggers);
    jobs->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    jobs->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    jobs->setStyleSheet("QTableWidget {background:#1f2529; border:1px solid #394448; border-radius:6px; selection-background-color:#32483d;} QHeaderView::section {background:#252e32; padding:6px; border:0; color:#c6d2d4;}");
    layout->addWidget(jobs, 1);
    auto* tools = new QHBoxLayout;
    move = new QPushButton("Перенести…");
    cancel = new QPushButton("Отменить задание");
    copy = new QPushButton("Скопировать подпись");
    studio = new QPushButton("Открыть Студию");
    confirm = new QPushButton("Отметить загруженным");
    for (auto* button : {move, cancel, copy, studio, confirm}) tools->addWidget(button);
    tools->addStretch();
    layout->addLayout(tools);
    connect(browse, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, "Выбери клип", ProjectLibrary::root(), "Видео (*.mp4)");
        if (!path.isEmpty()) useClip(path, {}, {});
    });
    connect(add, &QPushButton::clicked, this, &PublishPage::connectAccount);
    connect(accountLanguage, &QPushButton::clicked, this, &PublishPage::editAccountLanguage);
    connect(remove, &QPushButton::clicked, this, [this] {
        const auto* item = accounts->currentItem();
        if (!item || !item->data(Qt::UserRole).isValid()) return;
        if (QMessageBox::question(this, "Отключить аккаунт", "Убрать сохранённый доступ к «" + item->text() + "» с этого компьютера?") == QMessageBox::Yes)
            command({{"action","disconnect"},{"id",item->data(Qt::UserRole).toInt()}});
    });
    connect(plan, &QPushButton::clicked, this, &PublishPage::schedule);
    connect(accounts, &QListWidget::itemChanged, this, &PublishPage::updateControls);
    connect(accounts, &QListWidget::currentRowChanged, this, &PublishPage::updateControls);
    connect(jobs, &QTableWidget::itemSelectionChanged, this, &PublishPage::updateControls);
    connect(title, &QLineEdit::textChanged, this, &PublishPage::updateControls);
    connect(move, &QPushButton::clicked, this, &PublishPage::moveSelected);
    connect(cancel, &QPushButton::clicked, this, [this] {
        command({{"action","cancel"},{"id",selectedJob()["id"]}});
    });
    connect(copy, &QPushButton::clicked, this, [this] {
        auto job = selectedJob();
        QApplication::clipboard()->setText((job["title"].toString() + "\n" + job["caption"].toString()).trimmed());
        status->setText("Подпись скопирована.");
    });
    connect(studio, &QPushButton::clicked, this, [this] {
        const auto job = selectedJob();
        QApplication::clipboard()->setText(QDir::toNativeSeparators(job["file"].toString()));
        if (QDesktopServices::openUrl(QUrl("https://studio.rutube.ru/uploader/")))
            status->setText("Путь к MP4 скопирован. В Студии выбери «" + job["name"].toString() + "» и вставь путь в окно выбора файла.");
        else status->setText("Открой studio.rutube.ru/uploader/ в браузере. Путь к MP4 скопирован.");
    });
    connect(confirm, &QPushButton::clicked, this, [this] {
        command({{"action","confirm_manual"},{"id",selectedJob()["id"]}});
    });
    updateControls();
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        const auto now = QDateTime::currentSecsSinceEpoch();
        if (!dispatching && nextDue >= 0 && nextDue <= now) command({{"action","tick"}});
        if (!reading && now-lastRead >= (dispatching ? 3 : 30)) command({{"action","list"}});
    });
    timer->start(1000);
    QTimer::singleShot(0, this, [this] { command({{"action","list"}}); });
}

PublishPage::~PublishPage()
{
    for (auto* process : findChildren<QProcess*>(Qt::FindDirectChildrenOnly)) {
        process->disconnect(this);
        if (process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(1000);
        }
    }
}

void PublishPage::useClip(const QString& path, const QString& name, const QString& description)
{
    file->setText(QDir::toNativeSeparators(path));
    file->setToolTip(file->text());
    title->setText(name);
    caption->setPlainText(description);
    sourceUrl->clear();
    updateControls();
}

QJsonObject PublishPage::selectedJob() const
{
    auto* item = jobs->item(jobs->currentRow(), 0);
    return item ? item->data(Qt::UserRole).toJsonObject() : QJsonObject{};
}

void PublishPage::updateControls()
{
    QSet<QString> selected;
    bool directInstagram = false;
    bool inboxTikTok = false;
    for (int i=0; i<accounts->count(); ++i) {
        auto* item = accounts->item(i);
        if (item->checkState() != Qt::Checked) continue;
        selected.insert(item->data(Qt::UserRole+1).toString());
        directInstagram |= item->data(Qt::UserRole+2).toBool();
        inboxTikTok |= item->data(Qt::UserRole+1).toString()=="TikTok" && item->data(Qt::UserRole+4).toString()!=tiktokDirect;
    }
    privacy->setVisible(selected.contains("YouTube"));
    auto* form = qobject_cast<QFormLayout*>(sourceUrl->parentWidget()->layout());
    form->setRowVisible(sourceUrl, selected.contains("RUTUBE API") || directInstagram);
    QStringList hints;
    if (inboxTikTok) hints << "Для аккаунта с режимом «во входящие» заверши публикацию в TikTok.";
    if (selected.contains("RUTUBE Студия")) hints << "Для ручной загрузки в срок появится кнопка «Открыть Студию».";
    if (selected.contains("RUTUBE API")) hints << "RUTUBE сам скачает файл по указанному URL.";
    if (directInstagram) hints << "Meta скачает MP4 по HTTPS-ссылке. Ссылка должна быть доступна без входа в момент публикации.";
    if (selected.isEmpty()) hints << "Отметь аккаунты, в которые нужно отправить этот клип.";
    destinationHint->setText(hints.join(" "));
    destinationHint->setVisible(!hints.isEmpty());
    add->setEnabled(!editing);
    const bool canEditAccount = !editing && accounts->currentItem()
        && accounts->currentItem()->data(Qt::UserRole).isValid();
    remove->setEnabled(canEditAccount);
    accountLanguage->setEnabled(canEditAccount);
    plan->setEnabled(!editing && !file->text().isEmpty() && !title->text().trimmed().isEmpty() && !selected.isEmpty());
    const auto job = selectedJob();
    const auto state = job["state"].toString();
    move->setEnabled(!editing && state=="waiting");
    cancel->setEnabled(!editing && (state=="waiting" || state=="manual"));
    copy->setEnabled(!job.isEmpty());
    studio->setVisible(state=="manual");
    confirm->setVisible(state=="manual");
    confirm->setEnabled(!editing);
}

void PublishPage::connectAccount()
{
    QDialog dialog(this);
    dialog.setWindowTitle("Подключить аккаунт");
    dialog.setMinimumWidth(470);
    auto* form = new QFormLayout(&dialog);
    auto* platform = new QComboBox;
    platform->addItems({"YouTube","TikTok","ВКонтакте","Instagram Reels","Telegram","RUTUBE Студия","RUTUBE API"});
    form->addRow("Площадка", platform);
    auto* instagramMethod = new QComboBox;
    instagramMethod->addItem("Через Instagram Login", instagramLogin);
    instagramMethod->addItem("Через страницу Facebook", QString());
    form->addRow("Способ подключения", instagramMethod);
    auto* tikMode = new QComboBox;
    tikMode->addItem("Черновик во входящие", QString());
    tikMode->addItem("Прямая публикация (Direct Post)", tiktokDirect);
    form->addRow("Режим TikTok", tikMode);
    auto* tikClient = new QComboBox;
    for (const auto& entry : availableAccounts) {
        const auto account = entry.toObject();
        if (account["platform"].toString()=="TikTok")
            tikClient->addItem("Приложение аккаунта " + account["name"].toString(), account["id"].toInteger());
    }
    tikClient->addItem("Ввести Client key и Client secret", 0);
    form->addRow("Приложение TikTok", tikClient);
    auto* guide = new QLabel;
    guide->setWordWrap(true);
    guide->setTextFormat(Qt::RichText);
    guide->setOpenExternalLinks(true);
    form->addRow(guide);
    auto* importClient = new QPushButton("Выбрать JSON из Google Cloud…");
    form->addRow(importClient);
    auto* firstLabel = new QLabel;
    auto* secondLabel = new QLabel;
    auto* first = new QLineEdit;
    auto* second = new QLineEdit;
    second->setEchoMode(QLineEdit::Password);
    form->addRow(firstLabel, first);
    form->addRow(secondLabel, second);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto* ok = buttons->button(QDialogButtonBox::Ok);
    ok->setText("Подключить");
    buttons->button(QDialogButtonBox::Cancel)->setText("Назад");
    form->addRow(buttons);
    auto populate = [&] {
        const auto site = platform->currentText();
        first->clear();
        second->clear();
        firstLabel->setText("Client ID");
        secondLabel->setText("Client secret");
        form->setRowVisible(importClient, site == "YouTube");
        form->setRowVisible(instagramMethod, site == "Instagram Reels");
        const bool directPost = site == "TikTok" && tikMode->currentData().toString()==tiktokDirect;
        form->setRowVisible(tikMode, site == "TikTok");
        form->setRowVisible(tikClient, directPost);
        form->setRowVisible(first, site != "ВКонтакте" && site != "Instagram Reels");
        form->setRowVisible(second, site != "RUTUBE Студия");
        if (site == "YouTube") {
            guide->setText("Включи YouTube Data API v3 в <a href='https://console.cloud.google.com/apis/credentials'>Google Cloud</a>, создай OAuth-клиент типа Desktop app и скачай его JSON. Можно также ввести данные ниже. При подключении выбери канал в браузере.");
        } else if (site == "TikTok") {
            firstLabel->setText("Client key");
            const bool manualKeys = !directPost || !tikClient->currentData().toLongLong();
            form->setRowVisible(first, manualKeys);
            form->setRowVisible(second, manualKeys);
            guide->setText(directPost
                ? "Включи Direct Post и право video.publish в приложении TikTok for Developers. Подтверди доступ в браузере. До аудита доступна приватная публикация."
                : "Для черновиков нужны Login Kit для Desktop и право video.upload. Заверши публикацию во входящих TikTok.");
            guide->setText(guide->text() + " Redirect URI: <b>http://127.0.0.1:48765/callback/</b>.");
        } else if (site == "ВКонтакте") {
            secondLabel->setText("Токен пользователя");
            guide->setText("Введи токен пользователя VK с правами video и wall. Видео будет отправлено в VK Видео с записью на стене профиля.");
        } else if (site == "Telegram") {
            firstLabel->setText("Канал");
            secondLabel->setText("Токен бота");
            guide->setText("Введи @имя или числовой ID канала и токен от <a href='https://t.me/BotFather'>BotFather</a>. Добавь бота в администраторы канала с правом публикации.");
        } else if (site == "Instagram Reels") {
            if (instagramMethod->currentData().toString() == instagramLogin) {
                secondLabel->setText("Токен Instagram");
                guide->setText("Для профессионального профиля открой <a href='https://developers.facebook.com/apps/'>Meta App Dashboard</a> → Instagram → API setup with Instagram login → Generate token. Нужны instagram_business_basic и instagram_business_content_publish. При планировании укажи прямую HTTPS-ссылку на MP4.");
            } else {
                secondLabel->setText("Токен страницы");
                guide->setText("Нужен Facebook Page access token приложения с Facebook Login for Business. Свяжи профессиональный Instagram-аккаунт со страницей и выдай права instagram_basic, instagram_content_publish и pages_read_engagement. <a href='https://developers.facebook.com/documentation/instagram-platform/content-publishing'>Инструкция Meta</a>.");
            }
        } else if (site == "RUTUBE API") {
            firstLabel->setText("Название канала");
            secondLabel->setText("Refresh token");
            guide->setText("Введи refresh_token канала, выданный через партнёрский API. Для каждого задания потребуется доступный RUTUBE URL клипа. <a href='https://r2be.ru/'>Документация</a>.");
        } else {
            firstLabel->setText("ID канала");
            guide->setText("Введи число из ссылки rutube.ru/channel/… . В назначенное время появится задание для ручной загрузки. Аккаунт выберешь в Студии.");
        }
    };
    auto validate = [&] {
        ok->setEnabled((!form->isRowVisible(first) || !first->text().trimmed().isEmpty())
                       && (!form->isRowVisible(second) || !second->text().trimmed().isEmpty()));
    };
    connect(platform, &QComboBox::currentIndexChanged, &dialog, [&] { populate(); validate(); });
    connect(instagramMethod, &QComboBox::currentIndexChanged, &dialog, [&] { populate(); validate(); });
    connect(tikMode, &QComboBox::currentIndexChanged, &dialog, [&] { populate(); validate(); });
    connect(tikClient, &QComboBox::currentIndexChanged, &dialog, [&] { populate(); validate(); });
    connect(importClient, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getOpenFileName(&dialog, "OAuth-клиент Google", {}, "JSON (*.json)");
        if (path.isEmpty()) return;
        QFile config(path);
        if (!config.open(QIODevice::ReadOnly)) {
            QMessageBox::warning(&dialog, "Google Cloud", "Не удалось открыть файл.");
            return;
        }
        const auto installed = QJsonDocument::fromJson(config.readAll()).object().value("installed").toObject();
        const auto clientId = installed.value("client_id").toString().trimmed();
        const auto secret = installed.value("client_secret").toString().trimmed();
        if (clientId.isEmpty() || secret.isEmpty()) {
            QMessageBox::warning(&dialog, "Google Cloud", "Выбери JSON для OAuth-клиента типа Desktop app с полями client_id и client_secret.");
            return;
        }
        first->setText(clientId);
        second->setText(secret);
    });
    connect(first, &QLineEdit::textChanged, &dialog, validate);
    connect(second, &QLineEdit::textChanged, &dialog, validate);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    populate();
    validate();
    if (dialog.exec() != QDialog::Accepted) return;
    const auto site = platform->currentText();
    const auto value = first->text().trimmed();
    const auto secret = second->text().trimmed();
    QJsonObject creds;
    if (site=="YouTube" || site=="TikTok") creds = {{"client",value},{"secret",secret}};
    else if (site=="RUTUBE API") creds = {{"name",value},{"refresh_token",secret}};
    else if (site=="RUTUBE Студия") creds = {{"channel",value}};
    else if (site=="Telegram") creds = {{"channel",value},{"token",secret}};
    else if (site=="Instagram Reels") creds = {{"token",secret},{"auth_method",instagramMethod->currentData().toString()}};
    else creds = {{"token",secret}};
    if (site=="TikTok" && tikMode->currentData().toString()==tiktokDirect) {
        creds["auth_method"] = tiktokDirect;
        creds["client_account"] = tikClient->currentData().toLongLong();
    }
    status->setText(site=="YouTube" || site=="TikTok"
        ? "Ожидаю вход в браузере до 3 минут. Если площадка показала ошибку, нажми «Отменить вход»."
        : "Подключение аккаунта…");
    command({{"action","connect"},{"platform",site},{"credentials",creds}});
}

void PublishPage::editAccountLanguage()
{
    const auto* selected = accounts->currentItem();
    if (editing || !selected || !selected->data(Qt::UserRole).isValid()) return;
    const auto id = selected->data(Qt::UserRole).toLongLong();
    const auto current = selected->data(Qt::UserRole+3).toString();
    QDialog dialog(this);
    dialog.setWindowTitle("Язык аккаунта");
    auto* form = new QFormLayout(&dialog);
    form->addRow(new QLabel(selected->text()));
    auto* language = new QComboBox;
    language->addItem("Без метки", QString());
    language->addItem("RU · русский", "ru");
    language->addItem("EN · английский", "en");
    language->setCurrentIndex(language->findData(current));
    form->addRow("Метка", language);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Save)->setText("Сохранить");
    buttons->button(QDialogButtonBox::Cancel)->setText("Отмена");
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted || language->currentData().toString() == current) return;
    command({{"action","set_account_language"},{"id",id},{"language",language->currentData().toString()}});
}

void PublishPage::schedule()
{
    QJsonArray targets;
    for (int i=0; i<accounts->count(); ++i) {
        auto* item = accounts->item(i);
        if (item->checkState() == Qt::Checked) targets.append(item->data(Qt::UserRole).toInt());
    }
    confirmTikTokPosts({{"action","schedule"},{"file",file->text()},{"title",title->text()},{"caption",caption->toPlainText()},
             {"due",due->dateTime().toSecsSinceEpoch()},{"accounts",targets},{"privacy",privacy->currentData().toString()},
             {"source_url",sourceUrl->text()}});
}

void PublishPage::networkDialog()
{
    if (editing) return;
    QDialog dialog(this);
    dialog.setWindowTitle("Прокси площадок");
    dialog.setMinimumWidth(525);
    auto* layout = new QFormLayout(&dialog);
    auto* enabled = new QCheckBox("Использовать локальный HTTP-прокси");
    enabled->setChecked(networkSettings["enabled"].toBool());
    layout->addRow(enabled);
    auto* port = new QSpinBox;
    port->setRange(1, 65535);
    port->setValue(networkSettings["port"].toInt(10809));
    layout->addRow("HTTP-порт на 127.0.0.1", port);
    QList<QCheckBox*> sites;
    const auto selected = networkSettings.value("platforms").toArray({"YouTube","Instagram Reels"});
    for (const auto* platform : {"YouTube","Instagram Reels","TikTok"}) {
        auto* site = new QCheckBox(platform);
        site->setChecked(selected.contains(QString(platform)));
        sites.append(site);
        layout->addRow(site);
    }
    auto* help = new QLabel("Оставь Happ подключённым с локальным HTTP-прокси. Чтобы VK и RUTUBE шли по обычной сети, отключи глобальный TUN. Вход в аккаунт открывается в твоём браузере и использует его настройки сети.");
    help->setWordWrap(true);
    layout->addRow(help);
    auto* feedback = new QLabel;
    feedback->setTextFormat(Qt::PlainText);
    feedback->setWordWrap(true);
    layout->addRow(feedback);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto* verify = buttons->addButton("Проверить прокси", QDialogButtonBox::ActionRole);
    layout->addRow(buttons);
    auto settings = [&] {
        QJsonArray platforms;
        for (const auto* site : sites)
            if (site->isChecked()) platforms.append(site->text());
        return QJsonObject{{"enabled",enabled->isChecked()},{"port",port->value()},{"platforms",platforms}};
    };
    connect(verify, &QPushButton::clicked, &dialog, [&, this] {
        const auto draft = settings();
        if (draft["platforms"].toArray().isEmpty()) { feedback->setText("Выбери площадку для проверки."); return; }
        verify->setEnabled(false);
        auto* save = buttons->button(QDialogButtonBox::Save);
        save->setEnabled(false);
        feedback->setText("Проверяю соединение с площадками…");
        command({{"action","test_proxy"},{"network",draft}},
            [feedback=QPointer(feedback),verify=QPointer(verify),save=QPointer(save)](const QJsonObject& reply) {
                if (!feedback) return;
                QStringList lines;
                const auto results = reply["results"].toObject();
                for (auto it = results.constBegin(); it != results.constEnd(); ++it)
                    lines.append(it.key() + " · " + (it.value().isDouble()
                        ? QString("HTTPS отвечает (%1)").arg(it.value().toInt()) : it.value().toString()));
                feedback->setText(lines.join("\n"));
                verify->setEnabled(true);
                save->setEnabled(true);
            });
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() == QDialog::Accepted) command({{"action","save_network"},{"network",settings()}});
}

void PublishPage::planBatch(RunBrowser* library)
{
    if (editing) return;
    QDialog dialog(library);
    dialog.setWindowTitle("Распланировать загрузки");
    auto* form = new QFormLayout(&dialog);
    auto* version = new QComboBox;
    version->addItem("Автоматически по меткам RU и EN", QString());
    version->addItem("Русские клипы", "ru");
    version->addItem("Английские клипы", "en");
    form->addRow("Версия", version);
    auto addZone = [form](const QString& label, int defaultIndex) {
        auto* zone = new QComboBox;
        zone->addItem("Местное время компьютера", QString::fromUtf8(QTimeZone::systemTimeZoneId()));
        zone->addItem("Нью-Йорк", "America/New_York");
        zone->addItem("Лос-Анджелес", "America/Los_Angeles");
        zone->addItem("Лондон", "Europe/London");
        zone->setCurrentIndex(defaultIndex);
        form->addRow(label, zone);
        return zone;
    };
    auto* ruZone = addZone("Часовой пояс RU", 0);
    auto* enZone = addZone("Часовой пояс EN", 1);
    auto* startTime = new QTimeEdit(QTime(12, 0));
    auto* endTime = new QTimeEdit(QTime(22, 0));
    startTime->setDisplayFormat("HH:mm");
    endTime->setDisplayFormat("HH:mm");
    auto* windowTimes = new QHBoxLayout;
    windowTimes->addWidget(startTime);
    windowTimes->addWidget(new QLabel("до"));
    windowTimes->addWidget(endTime);
    form->addRow("Окно с", windowTimes);
    auto* interval = new QSpinBox;
    interval->setRange(15, 1440);
    interval->setSingleStep(15);
    interval->setValue(120);
    interval->setSuffix(" мин");
    form->addRow("Интервал на аккаунт", interval);
    auto* targets = new QListWidget;
    fillAccounts(targets, availableAccounts, true);
    if (!targets->count()) {
        const auto message = availableAccounts.isEmpty()
            ? "Подключи аккаунт во вкладке «Отложенная загрузка»."
            : "Для подключённых аккаунтов настрой загрузку каждого клипа отдельно во вкладке «Отложенная загрузка».";
        QMessageBox::information(library, "Расписание", message);
        return;
    }
    form->addRow("Аккаунты", targets);
    auto* visibility = new QComboBox;
    for (int i = 0; i < privacy->count(); ++i) visibility->addItem(privacy->itemText(i), privacy->itemData(i));
    visibility->setCurrentIndex(privacy->currentIndex());
    form->addRow(visibility);
    auto* hint = new QLabel("На каждой площадке клип попадёт на один из выбранных аккаунтов. Если конец окна раньше начала, оно продолжается после полуночи.");
    auto* languageHint = new QLabel;
    languageHint->setWordWrap(true);
    form->addRow(languageHint);
    for (const auto& account : availableAccounts) {
        if (!account.toObject()["platform"].toString().startsWith("RUTUBE")) continue;
        hint->setText(hint->text() + "\nRUTUBE API требует ссылку на каждый файл. Такие загрузки настраиваются отдельно.");
        break;
    }
    for (const auto& account : availableAccounts) {
        if (account.toObject()["auth_method"].toString() != instagramLogin) continue;
        hint->setText(hint->text() + "\nInstagram Login требует HTTPS-ссылку на каждый MP4. Такие загрузки настраиваются отдельно.");
        break;
    }
    hint->setWordWrap(true);
    form->addRow(hint);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto* preview = buttons->button(QDialogButtonBox::Ok);
    preview->setText("Показать расписание");
    auto updatePreview = [targets, preview] {
        for (int row = 0; row < targets->count(); ++row)
            if (targets->item(row)->checkState() == Qt::Checked) { preview->setEnabled(true); return; }
        preview->setEnabled(false);
    };
    auto updateTargets = [&] {
        const auto code = version->currentData().toString();
        const bool automatic = code.isEmpty();
        form->setRowVisible(ruZone, code != "en");
        form->setRowVisible(enZone, code != "ru");
        QJsonArray matchingAccounts;
        QSet<qint64> checked;
        for (const auto& entry : availableAccounts) {
            const auto account = entry.toObject();
            const auto tag = account["language"].toString();
            if (automatic ? tag.isEmpty() : (!tag.isEmpty() && tag != code)) continue;
            matchingAccounts.append(account);
            if (automatic) checked.insert(account["id"].toInteger());
        }
        fillAccounts(targets, matchingAccounts, true, checked);
        if (automatic && !targets->count())
            languageHint->setText("Поставь RU или EN подходящему аккаунту во вкладке «Отложенная загрузка» через кнопку «Язык аккаунта…».");
        else if (automatic)
            languageHint->setText("Аккаунты с метками уже выбраны. Язык клипа берётся из папки версии ru или en.");
        languageHint->setVisible(automatic);
        updatePreview();
    };
    connect(targets, &QListWidget::itemChanged, &dialog, updatePreview);
    connect(version, &QComboBox::currentIndexChanged, &dialog, updateTargets);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(buttons);
    updateTargets();
    if (dialog.exec() != QDialog::Accepted) return;
    const auto code = version->currentData().toString();
    const bool automatic = code.isEmpty();
    const QStringList languages = automatic ? QStringList{"ru", "en"} : QStringList{code};
    QJsonArray selectedAccounts, clips;
    for (int row = 0; row < targets->count(); ++row)
        if (targets->item(row)->checkState() == Qt::Checked) selectedAccounts.append(targets->item(row)->data(Qt::UserRole).toLongLong());
    const auto nowUtc = QDateTime::currentDateTimeUtc();
    const int spacing = interval->value() * 60;
    const int opening = QTime(0, 0).secsTo(startTime->time());
    const int closing = QTime(0, 0).secsTo(endTime->time());
    const bool overnight = closing < opening;
    QJsonObject zoneIds, slotsByLanguage;
    for (const auto& language : languages) {
        const auto zoneId = (language == "ru" ? ruZone : enZone)->currentData().toString();
        const QTimeZone zone(zoneId.toUtf8());
        if (!zone.isValid()) {
            QMessageBox::warning(library, "Расписание", "Выбранный часовой пояс недоступен.");
            return;
        }
        zoneIds.insert(language, zoneId);
        const auto now = nowUtc.toTimeZone(zone);
        QJsonArray calendarSlots;
        for (int day = overnight ? -1 : 0; day < 365; ++day) {
            const auto date = now.date().addDays(day);
            for (int second = opening; second <= closing + (overnight ? 86400 : 0); second += spacing) {
                const QDateTime dueAt(date.addDays(second / 86400), QTime(0, 0).addSecs(second % 86400),
                                       zone, QDateTime::TransitionResolution::Reject);
                if (dueAt.isValid() && dueAt > now)
                    calendarSlots.append(QJsonObject{{"due",dueAt.toSecsSinceEpoch()},{"interval",spacing}});
            }
        }
        slotsByLanguage.insert(language, calendarSlots);
    }
    for (const auto& candidate : library->planCandidates(languages, automatic)) {
        auto clip = candidate.toObject();
        clip["privacy"] = visibility->currentData().toString();
        clips.append(clip);
    }
    if (clips.isEmpty()) {
        QMessageBox::information(library, "Расписание", automatic
            ? "В библиотеке нет готовых клипов в папках ru и en."
            : "В библиотеке нет готовых клипов на этом языке.");
        return;
    }
    QJsonObject request{{"action","preview_batch"},{"accounts",selectedAccounts},{"clips",clips}};
    if (automatic) request["slots_by_language"] = slotsByLanguage;
    else {
        request["language"] = code;
        request["slots"] = slotsByLanguage.value(code);
    }
    command(request, [this,zoneIds](const QJsonObject& reply) { reviewBatch(reply, zoneIds); });
}

void PublishPage::reviewBatch(const QJsonObject& reply, const QJsonObject& zoneIds)
{
    auto rows = reply["plan"].toArray();
    QString summary = QString("Заданий: %1 · Уже есть на площадке или в очереди: %2 · Нужно сверить: %3")
        .arg(rows.size()).arg(reply["skipped"].toInt()).arg(reply["uncertain"].toInt());
    const auto invalid = reply["invalid"].toArray();
    if (!invalid.isEmpty()) summary += QString(" · Не подходят: %1").arg(invalid.size());
    if (rows.isEmpty()) {
        QStringList errors;
        for (const auto& entry : invalid) errors << entry.toString();
        QMessageBox::information(window(), "Расписание", errors.isEmpty() ? summary : summary + "\n" + errors.join("\n"));
        return;
    }
    QDialog dialog(window());
    dialog.setWindowTitle("Расписание");
    dialog.resize(1020, 515);
    auto* layout = new QVBoxLayout(&dialog);
    auto* info = new QLabel(summary);
    info->setWordWrap(true);
    layout->addWidget(info);
    auto* table = new QTableWidget(rows.size(), 6);
    table->setHorizontalHeaderLabels({"Добавить", "Время аудитории", "Аккаунт", "Название", "Описание", "Фильм"});
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    auto fixed = [table](int row, int column, const QString& value) {
        auto* item = new QTableWidgetItem(value);
        item->setFlags(item->flags() & ~Qt::ItemIsEditable);
        table->setItem(row, column, item);
        return item;
    };
    for (int row = 0; row < rows.size(); ++row) {
        const auto job = rows.at(row).toObject();
        auto* checked = fixed(row, 0, {});
        checked->setFlags(checked->flags() | Qt::ItemIsUserCheckable);
        checked->setCheckState(Qt::Checked);
        const auto language = job["language"].toString();
        const QTimeZone zone(zoneIds.value(language).toString().toUtf8());
        const auto dueAt = QDateTime::fromSecsSinceEpoch(job["due"].toInteger(), zone);
        fixed(row, 1, dueAt.toString("dd.MM.yyyy HH:mm t"))->setToolTip(
            "Местное время компьютера · " + dueAt.toLocalTime().toString("dd.MM.yyyy HH:mm t"));
        fixed(row, 2, job["platform"].toString() + " · " + job["name"].toString() + " · " + language.toUpper());
        table->setItem(row, 3, new QTableWidgetItem(job["title"].toString()));
        table->setItem(row, 4, new QTableWidgetItem(job["translation_key"].isString()
            ? "Нужен перевод" : job["caption"].toString()));
        fixed(row, 5, job["movie_title"].toString());
    }
    layout->addWidget(table, 1);
    if (!invalid.isEmpty()) {
        auto* issues = new QPushButton("Показать пропуски…");
        layout->addWidget(issues);
        connect(issues, &QPushButton::clicked, &dialog, [&] {
            QStringList errors;
            for (const auto& entry : invalid) errors << entry.toString();
            QMessageBox::information(&dialog, "Пропущенные задания", errors.join("\n"));
        });
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto* submit = buttons->button(QDialogButtonBox::Ok);
    submit->setText("Добавить в очередь");
    auto* translate = buttons->addButton("Перевести отсутствующий текст", QDialogButtonBox::ActionRole);
    layout->addWidget(buttons);
    bool working = false;
    auto refreshButtons = [&] {
        bool any = false, needsText = false;
        for (int row = 0; row < rows.size(); ++row) {
            if (table->item(row,0)->checkState() != Qt::Checked) continue;
            any = true;
            needsText |= table->item(row,4)->text() == "Нужен перевод";
        }
        submit->setEnabled(any && !needsText && !working);
        translate->setEnabled(needsText && !working);
    };
    connect(table, &QTableWidget::itemChanged, &dialog, refreshButtons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    LlmClient translator;
    QSet<QString> attempted;
    std::function<void()> translateNext;
    translateNext = [&] {
        for (int row = 0; row < rows.size(); ++row) {
            const auto job = rows.at(row).toObject();
            const auto key = job["translation_key"].toString();
            if (key.isEmpty() || attempted.contains(key) || table->item(row,0)->checkState()!=Qt::Checked
                || table->item(row,4)->text()!="Нужен перевод") continue;
            attempted.insert(key);
            info->setText(QString("Перевожу текст для выбранных клипов. Обработано запросов: %1").arg(attempted.size()));
            const auto version = job["language"].toString();
            translator.translateClipText(job["source_text"].toObject(), version,
                [&, key, version](const QJsonObject& text, const QString&) {
                    static const QRegularExpression cyrillic("\\p{Script=Cyrillic}");
                    QString combined;
                    for (const auto* field : {"title","caption","description"}) combined += text[field].toString();
                    if (!text.isEmpty() && (version!="en" || !combined.contains(cyrillic))) {
                        const QDir cache(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/clip-text");
                        if (QDir().mkpath(cache.absolutePath())) {
                            QSaveFile file(cache.filePath(key + ".json"));
                            if (file.open(QIODevice::WriteOnly)) {
                                file.write(QJsonDocument(text).toJson(QJsonDocument::Compact));
                                file.commit();
                            }
                        }
                        const auto caption = text["caption"].toString();
                        const auto description = text["description"].toString();
                        const auto body = (caption.isEmpty() || description.contains(caption)) ? description
                            : (description.isEmpty() || caption.contains(description)) ? caption : caption + "\n\n" + description;
                        for (int dest = 0; dest < rows.size(); ++dest) {
                            const auto copy = rows.at(dest).toObject();
                            if (copy["translation_key"].toString()!=key || table->item(dest,4)->text()!="Нужен перевод") continue;
                            auto title = text["title"].toString();
                            if (!title.isEmpty()) {
                                const auto movie = copy["movie_title"].toString();
                                if (!movie.isEmpty() && !title.endsWith(movie, Qt::CaseInsensitive)) title += " | " + movie;
                                table->item(dest,3)->setText(title);
                            }
                            table->item(dest,4)->setText(body);
                        }
                    }
                    translateNext();
                });
            return;
        }
        working = false;
        info->setText(summary + "\nСтроки «Нужен перевод» можно перевести повторно, заполнить вручную или снять с них отметку.");
        refreshButtons();
    };
    connect(translate, &QPushButton::clicked, &dialog, [&] {
        attempted.clear();
        working = true;
        refreshButtons();
        translateNext();
    });
    refreshButtons();
    if (dialog.exec() != QDialog::Accepted) return;
    QJsonArray checked;
    for (int row = 0; row < rows.size(); ++row) {
        if (table->item(row,0)->checkState() != Qt::Checked) continue;
        auto job = rows.at(row).toObject();
        job["title"] = table->item(row,3)->text();
        job["caption"] = table->item(row,4)->text();
        checked.append(job);
    }
    confirmTikTokPosts({{"action","commit_batch"},{"rows",checked}});
}

namespace {
QJsonObject reviewTikTokPost(QWidget* parent, const QJsonObject& job, const QJsonObject& creator)
{
    QDialog dialog(parent);
    dialog.setWindowTitle("Публикация в TikTok");
    auto* form = new QFormLayout(&dialog);
    auto plain = [&](const QString& text) {
        auto* label = new QLabel;
        label->setTextFormat(Qt::PlainText);
        label->setText(text);
        label->setWordWrap(true);
        return label;
    };
    form->addRow("Аккаунт", plain(creator["creator_nickname"].toString() + " (@" + creator["creator_username"].toString() + ")"));
    form->addRow("Время", plain(QDateTime::fromSecsSinceEpoch(job["due"].toInteger()).toLocalTime().toString("dd.MM.yyyy HH:mm")));
    const QFileInfo source(job["file"].toString());
    const auto size = source.size();
    const auto modified = source.lastModified().toMSecsSinceEpoch();
    auto* video = new QVideoWidget;
    video->setMinimumSize(320,160);
    form->addRow(video);
    QAudioOutput audio;
    QMediaPlayer player;
    player.setAudioOutput(&audio);
    player.setVideoOutput(video);
    auto* preview = new QPushButton("Просмотр / пауза");
    form->addRow(preview);
    QObject::connect(preview, &QPushButton::clicked, &dialog, [&] {
        if (player.playbackState()==QMediaPlayer::PlayingState) player.pause();
        else player.play();
    });
    auto* postText = new QPlainTextEdit((job["title"].toString().trimmed() + "\n" + job["caption"].toString().trimmed()).trimmed());
    postText->setMaximumHeight(65);
    form->addRow("Подпись", postText);
    auto* visibility = new QComboBox;
    for (const auto& value : creator["privacy_level_options"].toArray()) visibility->addItem(value.toString());
    visibility->setCurrentIndex(-1);
    visibility->setPlaceholderText("Выберите видимость");
    form->addRow("Кто увидит ролик", visibility);
    QMap<QString,QCheckBox*> interactions;
    for (auto key : {"comment","duet","stitch"}) {
        auto* box = new QCheckBox(QString(key)=="comment" ? "Комментарии" : QString(key)=="duet" ? "Дуэты" : "Сшивание");
        box->setEnabled(!creator[QString(key)+"_disabled"].toBool(true));
        interactions.insert(key,box);
        form->addRow(box);
    }
    auto* disclose = new QCheckBox("Рекламный контент");
    auto* own = new QCheckBox("Мой бренд");
    auto* partner = new QCheckBox("Платное партнёрство");
    for (auto* box : {disclose,own,partner}) form->addRow(box);
    auto* declaration = new QLabel;
    declaration->setOpenExternalLinks(true);
    declaration->setWordWrap(true);
    form->addRow(declaration);
    auto* condition = plain({});
    form->addRow(condition);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto* accept = buttons->button(QDialogButtonBox::Ok);
    accept->setText("Подтвердить публикацию");
    form->addRow(buttons);
    const auto maxSeconds = creator["max_video_post_duration_sec"].toInteger();
    auto update = [&] {
        own->setVisible(disclose->isChecked());
        partner->setVisible(disclose->isChecked());
        const auto level = visibility->currentText();
        const bool branded = disclose->isChecked() && partner->isChecked();
        const QString music = "<a href='https://www.tiktok.com/legal/page/global/music-usage-confirmation/en'>условия использования музыки TikTok</a>";
        const QString disclosure = !disclose->isChecked() ? QString() : branded ? "Метка TikTok: Paid partnership. " : own->isChecked() ? "Метка TikTok: Promotional content. " : "";
        declaration->setText(disclosure + "Подтверждая публикацию, вы принимаете " + music +
            (branded ? " и <a href='https://www.tiktok.com/legal/page/global/bc-policy/en'>правила брендированного контента</a>." : "."));
        QString issue;
        if (visibility->count()==0) issue="TikTok не разрешил публикацию для этого аккаунта.";
        else if (player.error()!=QMediaPlayer::NoError) issue="Не удалось открыть видео для просмотра.";
        else if (player.duration()<=0) issue="Определяется длительность видео…";
        else if (player.duration()>1000*maxSeconds) issue=QString("Лимит аккаунта — %1 с.").arg(maxSeconds);
        else if (postText->toPlainText().size()>2200) issue="Сократите подпись до 2200 символов.";
        else if (disclose->isChecked() && !own->isChecked() && !partner->isChecked()) issue="Выберите тип рекламы.";
        else if (branded && level!="PUBLIC_TO_EVERYONE" && level!="MUTUAL_FOLLOW_FRIENDS") issue="Для партнёрства выберите видимость для всех или друзей.";
        condition->setText(issue.isEmpty() ? "Обработка ролика в TikTok может занять несколько минут." : issue);
        accept->setEnabled(issue.isEmpty() && visibility->currentIndex()>=0);
    };
    for (auto* box : {disclose,own,partner}) QObject::connect(box,&QCheckBox::toggled,&dialog,update);
    QObject::connect(visibility,&QComboBox::currentIndexChanged,&dialog,update);
    QObject::connect(postText,&QPlainTextEdit::textChanged,&dialog,update);
    QObject::connect(&player,&QMediaPlayer::durationChanged,&dialog,update);
    QObject::connect(&player,&QMediaPlayer::errorOccurred,&dialog,update);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    player.setSource(QUrl::fromLocalFile(source.absoluteFilePath()));
    update();
    if (dialog.exec()!=QDialog::Accepted) return {};
    QJsonObject options{{"privacy_level",visibility->currentText()},{"consent",true},{"duration_ms",player.duration()},
        {"size",size},{"modified_ms",modified},{"caption",postText->toPlainText()},{"brand_organic_toggle",disclose->isChecked() && own->isChecked()},
        {"brand_content_toggle",disclose->isChecked() && partner->isChecked()}};
    for (auto it=interactions.cbegin(); it!=interactions.cend(); ++it) options[it.key()]=it.value()->isChecked();
    return options;
}
}

void PublishPage::confirmTikTokPosts(QJsonObject request)
{
    const bool batch = request["action"]=="commit_batch";
    auto rows = batch ? request["rows"].toArray() : QJsonArray{request};
    QSet<qint64> directAccounts;
    for (const auto& value : availableAccounts) {
        const auto profile=value.toObject();
        if (profile["auth_method"].toString()==tiktokDirect) directAccounts.insert(profile["id"].toInteger());
    }
    QJsonArray targets;
    auto idsFor = [batch](const QJsonObject& row) {
        return batch ? QJsonArray{row["account"]} : row["accounts"].toArray();
    };
    for (const auto& value : rows)
        for (const auto& id : idsFor(value.toObject()))
            if (directAccounts.contains(id.toInteger()) && !targets.contains(id)) targets.append(id);
    auto submit = [this,batch](const QJsonObject& prepared) {
        if (batch) command(prepared,[this,count=prepared["rows"].toArray().size()](const QJsonObject&) {
            QMessageBox::information(window(),"Расписание",QString("Добавлено заданий: %1").arg(count));
        });
        else command(prepared);
    };
    if (targets.isEmpty()) { submit(request); return; }
    command({{"action","tiktok_creators"},{"accounts",targets}},
            [this,batch,request,rows,targets,idsFor,submit](const QJsonObject& reply) mutable {
        const auto creators=reply["creators"].toObject();
        for (int i=0;i<rows.size();++i) {
            auto row=rows[i].toObject();
            QJsonObject options;
            for (const auto& id : idsFor(row)) {
                if (!targets.contains(id)) continue;
                const auto key=QString::number(id.toInteger());
                const auto post=reviewTikTokPost(window(),row,creators[key].toObject());
                if (post.isEmpty()) return;
                options[key]=post;
            }
            row["direct_posts"]=options;
            rows[i]=row;
        }
        if (batch) request["rows"]=rows;
        else request=rows.first().toObject();
        submit(request);
    });
}

void PublishPage::moveSelected()
{
    const auto job = selectedJob();
    if (job.isEmpty()) return;
    QDialog dialog(this);
    dialog.setWindowTitle("Перенести загрузку");
    auto* layout = new QFormLayout(&dialog);
    auto* date = dateField(QDateTime::fromSecsSinceEpoch(job["due"].toInteger()).toLocalTime());
    layout->addRow("Новое местное время", date);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addRow(buttons);
    if (dialog.exec() == QDialog::Accepted)
        command({{"action","move"},{"id",job["id"]},{"due",date->dateTime().toSecsSinceEpoch()}});
}

void PublishPage::refresh(const QJsonObject& data)
{
    availableAccounts = data["accounts"].toArray();
    networkSettings = data["network"].toObject();
    const QSignalBlocker blockAccounts(accounts), blockJobs(jobs);
    QSet<qint64> checked;
    const auto currentAccount = accounts->currentItem() ? accounts->currentItem()->data(Qt::UserRole).toLongLong() : -1;
    for (int i=0; i<accounts->count(); ++i)
        if (accounts->item(i)->checkState()==Qt::Checked) checked.insert(accounts->item(i)->data(Qt::UserRole).toLongLong());
    fillAccounts(accounts, availableAccounts, false, checked, currentAccount);
    if (accounts->count()==0) {
        auto* empty = new QListWidgetItem("Пока нет подключённых аккаунтов", accounts);
        empty->setFlags(Qt::NoItemFlags);
    }
    const auto currentJob = selectedJob().value("id");
    const auto rows = data["jobs"].toArray();
    nextDue = -1;
    jobs->clearContents();
    jobs->setRowCount(rows.size());
    for (int row=0; row<rows.size(); ++row) {
        const auto job = rows.at(row).toObject();
        const auto timestamp = job["due"].toInteger();
        const auto state = job["state"].toString();
        const auto pollAfter = job["poll_after"].toInteger();
        const auto readyAt = qMax(timestamp, pollAfter);
        if (state=="waiting" && (nextDue<0 || readyAt<nextDue)) nextDue=readyAt;
        if (state=="processing" && (nextDue<0 || pollAfter<nextDue)) nextDue=pollAfter;
        if (state=="running") nextDue=0;
        const auto local = QDateTime::fromSecsSinceEpoch(timestamp).toLocalTime();
        const QStringList labels{local.toString("dd.MM.yy  HH:mm"),job["title"].toString(),
                                job["platform"].toString() + " · " + job["name"].toString(),stateName(job)};
        for (int column=0; column<labels.size(); ++column) {
            auto* item = new QTableWidgetItem(labels.at(column));
            item->setToolTip((labels.at(column) + "\n" + job["detail"].toString() + "\n" + job["remote"].toString()).trimmed());
            if (column==0) item->setData(Qt::UserRole, job);
            jobs->setItem(row, column, item);
        }
        if (job["id"]==currentJob) {
            jobs->setCurrentCell(row, 0);
            jobs->selectRow(row);
        }
    }
    updateControls();
    emit publicationJobsChanged(rows);
}

void PublishPage::command(QJsonObject request, std::function<void(const QJsonObject&)> replyHandler)
{
    const auto action = request["action"].toString();
    const auto requestedDue = request["due"].toInteger();
    const bool list = action=="list", tick = action=="tick";
    if (list && reading) { refreshAgain = true; return; }
    if ((tick && dispatching) || (!tick && !list && editing)) return;
    if (list) { reading = true; lastRead = QDateTime::currentSecsSinceEpoch(); }
    else if (tick) dispatching = true;
    else { editing = true; updateControls(); }
    auto* process = new QProcess(this);
    const auto platform = request["platform"].toString();
    const bool browserSignIn = action=="connect" && (platform=="YouTube" || platform=="TikTok");
    if (browserSignIn) {
        cancelSignIn->setEnabled(true);
        cancelSignIn->show();
        connect(cancelSignIn, &QPushButton::clicked, process, [this, process] {
            cancelSignIn->setEnabled(false);
            process->setProperty("signInCancelled", true);
            process->kill();
        });
    }
    QDir app(QCoreApplication::applicationDirPath());
    QString python = app.absoluteFilePath("../v5_edit_env/Scripts/python.exe");
    if (!QFileInfo::exists(python)) python = QStandardPaths::findExecutable("python");
    const auto stateDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/publishing";
    auto finish = [this, process, action, requestedDue, list, tick, browserSignIn, replyHandler](bool completed) {
        const auto reply = QJsonDocument::fromJson(process->readAllStandardOutput()).object();
        if (browserSignIn) {
            cancelSignIn->hide();
            disconnect(cancelSignIn, nullptr, process, nullptr);
        }
        process->deleteLater();
        if (list) reading=false;
        else if (tick) dispatching=false;
        else editing=false;
        const bool success = completed && reply["ok"].toBool();
        const bool sendNow = success && (action=="schedule" || action=="move")
                             && requestedDue <= QDateTime::currentSecsSinceEpoch();
        if (success) {
            if (list) refresh(reply);
            if (sendNow) status->setText("Задание поставлено на отправку.");
            else if (action=="schedule") status->setText("Загрузка запланирована для отмеченных аккаунтов.");
            else if (action=="connect") status->setText("Аккаунт добавлен. Отметь его для загрузки.");
            else if (action=="set_account_language") status->setText("Метка языка сохранена.");
            else if (action=="disconnect") status->setText("Доступ к аккаунту удалён с этого компьютера.");
            else if (action=="move") status->setText("Время загрузки изменено.");
            else if (action=="cancel") status->setText("Задание отменено.");
            else if (action=="confirm_manual") status->setText("Загрузка отмечена в истории.");
            else if (action=="commit_batch") status->setText("Расписание добавлено в очередь.");
            else if (action=="save_network") status->setText("Настройки прокси сохранены.");
        } else if (process->property("signInCancelled").toBool()) {
            status->setText("Ожидание входа отменено. Можно подключить аккаунт снова.");
        } else {
            status->setText(reply["error"].toString("Не удалось запустить очередь. Проверь наличие Python и scripts/publish_queue.py рядом с приложением."));
        }
        updateControls();
        if (sendNow) command({{"action","tick"}});
        if (!list || refreshAgain) {
            refreshAgain=false;
            command({{"action","list"}});
        }
        if (replyHandler) {
            if (success) replyHandler(reply);
            else if (action=="test_proxy") replyHandler({{"results",QJsonObject{{"HTTP-прокси",status->text()}}}});
            else QMessageBox::warning(window(), "Расписание", status->text());
        }
    };
    connect(process, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError error) {
        if (error==QProcess::FailedToStart) finish(false);
    });
    connect(process, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus state) { finish(code==0 && state==QProcess::NormalExit); });
    process->start(python, {"-B","-X","utf8",app.absoluteFilePath("scripts/publish_queue.py"),stateDir});
    process->write(QJsonDocument(request).toJson(QJsonDocument::Compact));
    process->closeWriteChannel();
}
