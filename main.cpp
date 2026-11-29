#include "mainwindow.h"
#include "projectlibrary.h"
#include <cstdio>

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication a(argc, argv);
    QCoreApplication::setOrganizationName("ContentCreator");
    QCoreApplication::setApplicationName("Content Clipper");
    if (a.arguments().size() == 3 && a.arguments().at(1) == "--import-results") {
        const auto error = ProjectLibrary::importResults(ProjectLibrary::root(), a.arguments().at(2));
        if (!error.isEmpty()) std::fprintf(stderr, "%s\n", qPrintable(error));
        return error.isEmpty() ? 0 : 1;
    }
    MainWindow w;
    if (a.arguments().size() == 3 && a.arguments().at(1) == "--open-result")
        w.openResult(a.arguments().at(2));
    w.show();
    return QApplication::exec();
}
