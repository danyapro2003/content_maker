#pragma once

#include <QString>
#include <QStringList>

namespace ProjectLibrary {
QString root();
void setRoot(const QString& path);
QString category(bool story);
QString ensureProject(const QString& library, const QString& source);
QStringList runs(const QString& categoryPath);
QString importResults(const QString& library, const QString& folder);
}
