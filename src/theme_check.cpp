#include "lab_theme.hpp"
#include "window.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QLabel>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QThread>

#include <cmath>

namespace {
double luminance(QColor color)
{
    const auto linear=[](double c) {return c<=.04045?c/12.92:std::pow((c+.055)/1.055,2.4);};
    return .2126*linear(color.redF())+.7152*linear(color.greenF())+.0722*linear(color.blueF());
}

bool legible(QColor a,QColor b)
{
    const double x=luminance(a)+.05,y=luminance(b)+.05;
    return std::max(x,y)>=4.5*std::min(x,y);
}
}

int checkThemes(Window& window,const QString& directory)
{
    auto* box=window.findChild<QComboBox*>("themeSelector");
    auto* tabs=window.findChild<QTabWidget*>("passbandWorkspaces");
    auto* metric=window.findChild<QLabel*>("metricAccent");
    if (!box || !tabs || !metric || box->count()!=3) return 1;
    if (!directory.isEmpty() && !QDir().mkpath(directory)) return 2;
    QElapsedTimer timer;
    timer.start();
    while (!window.hasRun() && timer.elapsed()<10000) {
        QApplication::processEvents();
        QThread::msleep(5);
    }
    if (!window.hasRun()) return 3;
    const auto value=metric->text();
    const auto save=[&](QString page,QWidget* view=nullptr) {
        QApplication::processEvents();
        if (!box->isVisible() || !box->isEnabled()) return false;
        if (directory.isEmpty()) return true;
        const auto file=QDir(directory).filePath(box->currentData().toString()+"-"+page+".png");
        return (view?view:&window)->grab().save(file);
    };
    const auto choose=[&](int i) {
        box->setCurrentIndex(i);
        QApplication::processEvents();
        const auto& c=labtheme::colors();
        return qApp->palette().window().color()==c.canvas && metric->palette().windowText().color()==c.tx
            && legible(c.text,c.surface) && legible(c.muted,c.canvas) && legible(c.selectedText,c.selected)
            && legible(c.accent,c.onAccent) && legible(c.warning,c.surface) && legible(c.tx,c.surface)
            && metric->text()==value;
    };
    for (int i=0;i<box->count();++i) {
        if (!choose(i) || tabs->currentIndex()!=0 || !save("course")) return 4;
        window.resize(1050,735);
        if (!save("compact")) return 5;
        window.resize(1430,940);
    }
    auto* instrument=window.findChild<QPushButton*>("signalPanelButton");
    auto* panel=window.findChild<QWidget*>("globalSignalPanel");
    if (!instrument || !panel) return 6;
    instrument->click();
    for (int i=0;i<box->count();++i)
        if (!choose(i) || !panel->isVisible() || !save("scope",panel)) return 7;
    instrument->click();
    window.openEngineering();
    auto* table=tabs->widget(1)->findChild<QTableWidget*>();
    if (!table || !table->rowCount()) return 8;
    const auto count=table->rowCount();
    for (int i=0;i<box->count();++i) {
        if (!choose(i) || tabs->currentIndex()!=1 || count!=table->rowCount()
            || !table->item(0,1) || table->item(0,1)->foreground().color()!=labtheme::colors().tx
            || !save("engineering")) return 9;
    }
    const QStringList pages{"ber","file","media","replay","services"};
    for (int page=1;page<=pages.size();++page) {
        window.selectPage(page);
        for (int i=0;i<box->count();++i)
            if (!choose(i) || !save(pages.at(page-1))) return 10+page;
    }
    return 0;
}
