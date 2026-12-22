#include "resource_trace.hpp"
#include "live_page.hpp"
#include "window.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QFile>
#include <QLabel>
#include <QTabWidget>
#include <QTableWidget>
#include <QThread>

namespace resources {
int check(QWidget& window,const QString& output)
{
    Intervals gaps;
    gaps.begin(60);
    gaps.observe(16666667,0);
    gaps.observe(100000000,16666667);
    if (gaps.gaps!=1 || gaps.maxNs!=83333333) return 1;
    gaps.begin(30);
    gaps.observe(51000000,0);
    if (gaps.gaps || gaps.maxNs!=51000000) return 2;

    auto& main=static_cast<Window&>(window);
    QElapsedTimer time;
    time.start();
    while (!main.hasRun() && time.elapsed()<7000) {
        QApplication::processEvents(QEventLoop::AllEvents,20);
        QThread::msleep(5);
    }
    if (!main.hasRun()) return 3;
    main.selectPage(3);
    auto* tabs=main.findChild<QTabWidget*>("liveStatusTabs");
    if (!tabs || tabs->count()!=3 || tabs->widget(2)->objectName()!="liveSymbols") return 4;
    tabs->setCurrentIndex(1);
    auto* panel=static_cast<Panel*>(tabs->widget(1));
    auto* table=panel->findChild<QTableWidget*>("liveResourceTable");
    auto* display=static_cast<StreamDisplay*>(main.findChild<QWidget*>("liveReceivedDisplay"));
    if (!table || !display || !panel->reduceRefresh() || panel->pingEnabled()) return 5;
    auto* protect=panel->findChild<QCheckBox*>("lightMetrics");
    protect->click();
    if (panel->reduceRefresh()) return 6;
    protect->click();
    QApplication::processEvents();
    StreamRequest request;
    request.media.videoFps=60;
    request.capture=std::make_shared<CaptureFrames>(60);
    request.resourceTracking=true;
    display->reset();
    display->attachHistory(request,false);
    PlaybackBuffer buffer;
    Trace trace;
    QImage image(640,360,QImage::Format_RGB32);
    image.fill(QColor("#193449"));
    time.restart();
    bool gotHost=false;
    // Poll while actual asynchronous system counters warm up. No camera, mic,
    // network requests or application files are needed by this test.
    do {
        QApplication::processEvents(QEventLoop::AllEvents,10);
        if (trace.poll(request,buffer,*display,nullptr,false)) {
            const auto sample=trace.samples().last().toObject();
            if (sample.contains("gateway_ms") || sample.contains("gateway_probes")) return 7;
            gotHost=sample.contains("ram_pct") && sample.contains("d_free_gib");
            if (gotHost && sample.contains("cpu_pct")) break;
        }
        QThread::msleep(8);
    } while (time.elapsed()<4000);
#ifdef Q_OS_WIN
    if (!gotHost) return 8;
#endif
    request.capture->submit(image,0,0);
    display->display(image);
    QThread::msleep(135);
    request.capture->submit(image,135000,135000);
    display->display(image);
    StreamResult last;
    for (int i=0;i<49;++i) buffer.update({image,{},i*16,i},last);
    if (!trace.poll(request,buffer,*display,nullptr,false,&last)) return 9;
    const auto peak=last.resourceReport.value("worst_gap").toObject();
    if (peak.value("presented").toInteger()!=2 || peak.value("frame_gap_ms").toDouble()<100
        || peak.value("callback_gap_ms").toDouble()!=135 || peak.value("new_drops").toInt()!=1
        || peak.value("stalls").toInt()!=1 || !trace.slowUi() || !peak.contains("incident")) return 10;
    panel->render(trace.samples());
    if (table->rowCount()<20 || !table->item(0,1)->text().endsWith("ms")) return 11;
    QApplication::processEvents();
    if (!output.isEmpty()) {
        QFile screenshot(output);
        if (!screenshot.open(QIODevice::NewOnly|QIODevice::WriteOnly) || !tabs->grab().save(&screenshot,"PNG")) return 12;
    }
    panel->render({});
    Trace second;
    if (!second.samples().isEmpty() || second.slowUi() || table->item(0,1)->text()!=QStringLiteral("—")) return 13;
    return 0;
}
} // namespace resources
