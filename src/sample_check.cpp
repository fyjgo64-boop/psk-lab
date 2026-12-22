#include "window.hpp"
#include "continuous_page.hpp"
#include "live_page.hpp"
#include "services.hpp"
#include "pdf_preview.hpp"
#include "experiment.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

namespace {
template<class F>
bool waitUntil(const F& done,int limit=15000)
{
    QElapsedTimer elapsed;
    elapsed.start();
    do {
        QApplication::processEvents(QEventLoop::AllEvents,25);
        if (done()) return true;
        QThread::msleep(5);
    } while (elapsed.elapsed()<limit);
    return false;
}

QByteArray bytes(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray{};
}

int failed(QString text)
{
    qCritical().noquote()<<"Sample library:"<<text;
    return 1;
}
} // namespace

int samples::check(Window& w,const QString& output,bool hardware)
{
    // Do not overwrite an earlier run or mix test recordings into user experiments.
    QTemporaryDir temp(QDir(w.outputRoot_).filePath("sample-test-XXXXXX"));
    if (!temp.isValid()) return failed(temp.errorString());
    QDir root(temp.path());
    if (!output.isEmpty()) {
        const auto path=QFileInfo(output).absoluteFilePath();
        if (!path.startsWith("D:/",Qt::CaseInsensitive) || QFileInfo::exists(path) ||
            !QDir().mkpath(path)) return failed("需要 D 盘上的新输出目录");
        root=QDir(path);
    }
    w.outputRoot_=root.absolutePath();
    const auto experiments=root.absoluteFilePath("experiments");
    if (!qputenv("PSKLAB_EXPERIMENT_DIR",experiments.toLocal8Bit()) ||
        qEnvironmentVariable("PSKLAB_EXPERIMENT_DIR")!=experiments) return failed("实验目录编码");
    const auto capture=[&](QString name,QWidget* widget=nullptr) {
        if (output.isEmpty()) return true;
        QApplication::processEvents(QEventLoop::ExcludeUserInputEvents,25);
        return (widget?widget:&w)->grab().save(root.filePath(name+".png"));
    };
    if (!waitUntil([&]{return w.hasRun() && w.runButton_->isEnabled();})) return failed("启动");
    const auto apply=[&](Id id,bool run=true) {
        const auto error=w.loadSample({id,run});
        if (!error.isEmpty()) qCritical()<<int(id)<<error;
        return error.isEmpty();
    };
    auto* button=w.findChild<QPushButton*>("sampleLibrary");
    if (!button || !button->isVisible()) return failed("缺少样例入口");
    bool selected=false;
    QTimer::singleShot(0,&w,[&] {
        auto* d=w.findChild<QDialog*>("sampleDialog");
        if (!d) return;
        auto* list=d->findChild<QListWidget*>("sampleList");
        auto* filter=d->findChild<QComboBox*>("sampleGroup");
        auto* load=d->findChild<QPushButton*>("sampleLoad");
        if (list && filter && load && list->count()==13) {
            filter->setCurrentIndex(2);
            list->setCurrentRow(1);
            if (list->count()==5 && list->currentItem()->data(Qt::UserRole).toInt()==int(Id::image) &&
                load->isVisible() && capture("library",d)) {
                selected=true;
                load->click();
                return;
            }
        }
        d->reject();
    });
    w.packetSnr_->setValue(22);
    button->click();
    if (!selected || w.page_!=2 || w.packetSnr_->value()!=22 || !w.inputFile_->text().endsWith("resolution.png")
        || !w.transferButton_->isEnabled() || QFileInfo::exists(w.outputFile_->text())) return failed("仅载入素材");

    // Use the normal startup tab and the actual run button for the second dialog.
    w.openEngineering();
    w.selectPage(0);
    const auto sequence=w.runSequence_;
    QTimer::singleShot(0,&w,[&] {
        auto* d=w.findChild<QDialog*>("sampleDialog");
        if (!d) return;
        auto* list=d->findChild<QListWidget*>("sampleList");
        auto* run=d->findChild<QPushButton*>("sampleRun");
        if (!list || !run || !list->currentItem() || list->currentItem()->data(Qt::UserRole).toInt()!=int(Id::twoFrames)
            || !capture("overview",d)) {d->reject();return;}
        list->setCurrentRow(0);
        run->click();
    });
    button->click();
    if (!waitUntil([&]{return w.runSequence_>sequence && w.runButton_->isEnabled();})) return failed("指导书链路");
    const auto& run=w.observations_.run;
    if (run.sent.size()!=16 || run.samplesPerSymbol!=40 || run.recoveredId!="3199" || run.bitErrors ||
        run.nodes[2].size()!=640 || !capture("course")) return failed("3199 波形");
    auto* engineering=w.passbandTabs_->widget(1);
    auto* events=engineering->findChild<QTableWidget*>();
    const auto cell=[&](int row,int col) {
        auto* item=events->item(row,col);
        return item?item->text():QString{};
    };
    if (!events || !apply(Id::twoFrames) || events->rowCount()!=6 || cell(2,7)!="3199" || cell(5,7)!="0039"
        || !capture("frames")) return failed("连续收帧");
    if (!apply(Id::damaged) || cell(2,1)!="正文 CRC 失败" || cell(4,1)!="重新捕获" || cell(5,7)!="0039"
        || !capture("recovery")) return failed("损坏电压样例");
    auto* retry=engineering->findChild<QPushButton*>("sampleRedecode");
    if (!retry || !retry->isVisible()) return failed("缺少重解入口");
    retry->click();
    if (cell(2,1)!="正文 CRC 失败" || cell(5,7)!="0039") return failed("重解电压");
    if (!apply(Id::nyquist) || events->rowCount() || retry->isVisible()) return failed("零观测仍有判决");
    bool erased=false;
    for (auto* l:engineering->findChildren<QLabel*>()) erased|=l->text().contains("BER 不可用");
    if (!erased || !capture("nyquist")) return failed("退化统计");
    if (!apply(Id::sweep) || !waitUntil([&]{return w.sweepButton_->isEnabled();},30000) ||
        w.sweep_.points.size()!=28 || !capture("sweep")) return failed("误码扫描");

    QFile sentinel(root.filePath("samples/telemetry.txt"));
    if (!sentinel.open(QIODevice::NewOnly|QIODevice::WriteOnly) || sentinel.write("keep")!=4)
        return failed("同名保护准备");
    sentinel.close();
    QString previous;
    for (const auto id:{Id::text,Id::image,Id::pdf,Id::speech,Id::movie,Id::archive}) {
        if (!apply(id) || !waitUntil([&]{return w.transferButton_->isEnabled();},25000))
            return failed("文件收发超时");
        const auto& result=w.media_;
        const auto original=bytes(w.inputFile_->text());
        if (!result.written || result.dropped || original.isEmpty() || bytes(result.output)!=original ||
            bytes(sentinel.fileName())!="keep") return failed(w.inputFile_->text()+" "+result.message);
        if (id==Id::text) {
            if (original.size()!=2050 || result.frames!=3 || !w.textPreview_ ||
                !w.textPreview_->toPlainText().endsWith("OK")) return failed("遥测末包");
            previous=result.output;
        }
        if (id==Id::image && w.preview_->pixmap().isNull()) return failed("图片预览");
#ifdef Q_OS_WIN
        if (id==Id::pdf) {
            auto* page=w.findChild<QLabel*>("receivedPdfPage");
            if (!page || !waitUntil([&]{return !page->pixmap().isNull();})) return failed("PDF 首页");
            const auto first=page->pixmap().toImage();
            auto* number=w.pdfPreview_->findChild<QSpinBox*>();
            if (!number || number->maximum()!=2) return failed("PDF 页数");
            number->setValue(2);
            if (!waitUntil([&]{return !page->pixmap().isNull() && first!=page->pixmap().toImage();}))
                return failed("PDF 翻页");
        }
#endif
        if (id==Id::archive) {
            auto* spin=w.findChild<QSpinBox*>("m8Packet");
            if (w.page_!=4 || !spin || !waitUntil([&]{return spin->isEnabled() && spin->maximum()-spin->minimum()==2;}) ||
                result.output==previous || bytes(previous)!=original) return failed("三包复现");
            spin->setValue(spin->maximum());
            const auto a=m8::Archive::read(w.mediaRequest_.experiment->path());
            if (!a->error.isEmpty() || a->packets.size()!=3 || a->iq.isEmpty() ||
                a->header.value("run_id").toString()!=w.mediaRequest_.runId) return failed("复现实验与采样");
        }
        if (!capture("file-"+QString::number(int(id)))) return failed("保存截图");
    }

    if (!apply(Id::services) || !mux::running(w) || w.loadSample({Id::text,true}).isEmpty() ||
        !waitUntil([&]{return !mux::running(w);},20000) || !capture("services")) return failed("多业务运行与互斥");
    auto* grid=w.findChild<QWidget*>("wirelessPage")->findChild<QTableWidget*>();
    if (!grid || !grid->isVisible() || grid->rowCount()!=4) return failed("业务计数");
    int discarded=0;
    for (int i=0;i<4;++i) {
        if (!grid->item(i,1) || !grid->item(i,1)->text().toInt()) return failed("业务未产生负载");
        discarded+=grid->item(i,3)->text().toInt();
    }
    if (!discarded) return failed("未观察到拥塞");
    auto* snr=w.livePage_->findChild<QDoubleSpinBox*>("liveSnr");
    auto* input=w.livePage_->findChild<QLineEdit*>("liveInput");
    if (!snr || !input) return failed("连续音视频参数");
    snr->setValue(23);
    if (!apply(Id::live,false) || w.page_!=3 || w.livePage_->running() || snr->value()!=23 ||
        !input->text().endsWith("pulse.mp4") || !QFileInfo::exists(input->text())) return failed("本地音画样例");
    if (hardware) {
        if (!apply(Id::live) || !w.livePage_->running() ||
            !waitUntil([&]{return !w.livePage_->running();},45000)) return failed("连续收发启动或超时");
        const auto report=w.livePage_->runReport();
        QFile json(root.filePath("stream.json"));
        if (!json.open(QIODevice::NewOnly|QIODevice::WriteOnly) || json.write(QJsonDocument(report).toJson())<=0 ||
            !capture("stream")) return failed("连续收发报告");
        const auto audio=report.value("audio").toObject();
        if (!report.value("written").toBool() || !report.value("recovered").toBool() ||
            report.value("encoded_frames").toInt()!=360 || report.value("decoded_frames").toInt()!=360 ||
            report.value("presented_frames").toInt()!=360 || !report.value("playback_kept_up").toBool() ||
            !audio.value("decoded_sample_frames").toInt() || audio.value("played_sample_frames")!=audio.value("decoded_sample_frames") ||
            audio.value("decoded_pcm_sha256").toString().isEmpty() || audio.value("played_pcm_sha256")!=audio.value("decoded_pcm_sha256"))
            return failed("音画未完整收发，查看 stream.json");
    }
    return 0;
}
