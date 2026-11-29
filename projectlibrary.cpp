#include "projectlibrary.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace {
QJsonObject object(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject{};
}

bool writeObject(const QString& path, const QJsonObject& value)
{
    QSaveFile file(path);
    const auto bytes = QJsonDocument(value).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QString key(const QString& value)
{
    return QString::fromLatin1(QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha256).toHex().left(12));
}

QStringList videos(const QDir& dir)
{
    QStringList files;
    auto add = [&files](const QDir& folder) {
        for (const auto& item : folder.entryInfoList({"*.mp4"}, QDir::Files, QDir::Name))
            if (item.size() > 0 && !item.fileName().endsWith(".part.mp4")) files.append(item.absoluteFilePath());
    };
    add(dir);
    for (const auto& language : {"ru", "en"})
        add(QDir(dir.filePath(language)));
    return files;
}

QString guessSource(const QDir& base)
{
    auto name = base.dirName();
    if (name.endsWith("_clips")) name.chop(6);
    QDir parent(base.absoluteFilePath(".."));
    const auto inputs = parent.entryInfoList({name + ".*"}, QDir::Files);
    for (const auto& input : inputs)
        if (QStringList{"m4v", "mp4", "mkv", "avi", "webm"}.contains(input.suffix().toLower()))
            return input.absoluteFilePath();
    return parent.absoluteFilePath(name);
}
}

QString ProjectLibrary::root()
{
    const QString fallback = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
        .filePath("Content Clipper/Проекты");
    return QSettings("ContentCreator", "ContentMachine").value("ui/projectLibrary", fallback).toString();
}

void ProjectLibrary::setRoot(const QString& path)
{
    QSettings("ContentCreator", "ContentMachine").setValue("ui/projectLibrary", QDir(path).absolutePath());
}

QString ProjectLibrary::category(bool story)
{
    return story ? "Пересказ" : "Хайлайты";
}

QString ProjectLibrary::ensureProject(const QString& library, const QString& source)
{
    const QFileInfo input(source);
    const auto identity = input.canonicalFilePath().isEmpty() ? input.absoluteFilePath() : input.canonicalFilePath();
    const auto title = input.isFile() ? input.completeBaseName() : input.fileName();
    const QDir collection(library);
    QString project;
    auto prepareFolders = [](const QString& projectPath) {
        for (const bool story : {false, true})
            if (!QDir().mkpath(QDir(projectPath).filePath(ProjectLibrary::category(story)))) return false;
        return true;
    };
    for (const auto& directory : collection.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const auto manifest = object(directory.absoluteFilePath() + "/project.json");
        if (manifest["source"].toString() == identity)
            return prepareFolders(directory.absoluteFilePath()) ? directory.absoluteFilePath() : QString{};
    }
    project = collection.filePath(title.left(90));
    if (QFileInfo::exists(project)) project += " (" + key(identity) + ")";
    if (!prepareFolders(project)) return {};
    if (!writeObject(QDir(project).filePath("project.json"), {{"source", identity}, {"title", title}})) return {};
    return project;
}

QStringList ProjectLibrary::runs(const QString& categoryPath)
{
    QDir category(categoryPath);
    QStringList found;
    for (const auto& item : category.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed))
        if (!item.fileName().startsWith(".import-") && !videos(QDir(item.absoluteFilePath())).isEmpty())
            found.append(item.absoluteFilePath());
    if (!videos(category).isEmpty()) found.append(category.absolutePath());
    return found;
}

QString ProjectLibrary::importResults(const QString& library, const QString& folder)
{
    const QDir input(folder);
    auto source = input;
    for (int depth = 0; depth < 6 && !source.dirName().endsWith("_clips"); ++depth) {
        if (!source.cdUp()) break;
    }
    if (!source.dirName().endsWith("_clips")) source = input;

    QList<QDir> batches;
    for (const auto& run : QDir(input.filePath("runs")).entryInfoList({"run_*"}, QDir::Dirs, QDir::Name))
        batches.append(QDir(run.absoluteFilePath()));
    batches.append(input);
    bool found = false;
    for (const auto& batch : batches) {
        auto mediaDir = batch;
        if (!videos(QDir(batch.filePath("fixed_duration/blur"))).isEmpty())
            mediaDir = QDir(batch.filePath("fixed_duration/blur"));
        else if (!videos(QDir(batch.filePath("fixed_duration"))).isEmpty())
            mediaDir = QDir(batch.filePath("fixed_duration"));
        const auto files = videos(mediaDir);
        if (files.isEmpty()) continue;
        found = true;
        auto metadata = batch;
        for (int depth = 0; depth < 4 && !metadata.exists("stories.json") && !metadata.exists("clips.json"); ++depth)
            if (!metadata.cdUp()) break;
        auto result = object(metadata.filePath("result.json"));
        const auto sourcePath = result["source"].toString(guessSource(source));
        const auto project = ensureProject(library, sourcePath);
        if (project.isEmpty()) return "Не удалось создать проект в выбранной папке.";
        for (const bool isStory : {false, true}) {
            QStringList matches;
            for (const auto& file : files) {
                const bool story = QFileInfo(file).fileName().startsWith("story_") ||
                    (!QFileInfo(file).fileName().startsWith("clip_") && metadata.exists("stories.json"));
                if (story == isStory) matches.append(file);
            }
            if (matches.isEmpty()) continue;
            const auto destination = QDir(project).filePath(category(isStory));
            if (!QDir().mkpath(destination)) return "Не удалось создать папку категории.";
            const auto batchName = batch.dirName().startsWith("run_") ? batch.dirName()
                : "import_" + QFileInfo(matches.first()).lastModified().toString("yyyyMMdd_HHmmss");
            const auto name = batchName + "_" + key(mediaDir.absolutePath());
            if (QFileInfo::exists(QDir(destination).filePath(name))) continue;
            QTemporaryDir staging(QDir(destination).filePath(".import-XXXXXX"));
            if (!staging.isValid()) return "Не удалось подготовить папку копирования.";
            const QDir stage(staging.path());
            QStringList outputs;
            for (const auto& path : matches) {
                const QFileInfo media(path);
                const auto lang = media.dir().dirName();
                const auto relative = (lang == "ru" || lang == "en") ? lang + "/" + media.fileName() : media.fileName();
                if (!QDir().mkpath(QFileInfo(stage.filePath(relative)).absolutePath()) || !QFile::copy(path, stage.filePath(relative)))
                    return "Не удалось скопировать " + media.fileName();
                outputs.append(relative);
            }
            const auto metaFile = isStory ? "stories.json" : "clips.json";
            if (metadata.exists(metaFile) && !QFile::copy(metadata.filePath(metaFile), stage.filePath(metaFile)))
                return "Не удалось скопировать монтажные данные.";
            auto manifest = result;
            manifest["source"] = sourcePath;
            manifest["outputs"] = QJsonArray::fromStringList(outputs);
            if (!manifest.contains("finished_utc"))
                manifest["finished_utc"] = QFileInfo(matches.first()).lastModified().toUTC().toString(Qt::ISODate);
            if (!writeObject(stage.filePath("result.json"), manifest) || !QDir(destination).rename(stage.absolutePath(), name))
                return "Не удалось сохранить импортированный прогон.";
        }
    }
    return found ? QString{} : QString("В выбранной папке нет готовых MP4.");
}
