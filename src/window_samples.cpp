#include "window.hpp"
#include "continuous_page.hpp"
#include "live_page.hpp"
#include "services.hpp"
#include "signal_panel.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>

void Window::openSamples(samples::Id initial)
{
    samples::Selection selection{initial,true};
    if (!samples::choose(this,selection)) return;
    const auto error=loadSample(selection);
    if (!error.isEmpty()) {
        setStatus(error);
        QMessageBox::information(this,"测试样例",error);
    }
}

QString Window::loadSample(samples::Selection selection)
{
    using samples::Id;
    const auto id=selection.id;
    auto* engineering=passbandTabs_->widget(1);
    // The dialog has its own event loop. Check again at the point of application.
    if (continuousRunning(engineering) || livePage_->running() || mux::running(*this) ||
        !transferButton_->isEnabled() || !runButton_->isEnabled() || !sweepButton_->isEnabled() ||
        recordingWatcher_.isRunning() || randomEye_->isChecked())
        return "实验仍在运行。请等本次测量完成，或先停止连续收发、随机眼图或多业务实验。";

    QString error;
    const QString input=samples::materialize(id,outputRoot_,error);
    if (!error.isEmpty()) return "无法准备测试素材。"+error;
    if (id==Id::twoFrames || id==Id::damaged || id==Id::nyquist) {
        const QSignalBlocker guard(passbandTabs_);
        passbandTabs_->setCurrentIndex(1);
        engineering->setProperty("initialized",true);
        selectPage(0);
        signalPanel_->hide();
        findChild<QPushButton*>("signalPanelButton")->setChecked(false);
        runContinuousSample(engineering,id,input);
        setStatus(id==Id::damaged?"独立电压样例  ·  可调整接收参数后重解同一段录音。"
                                :"连续 BPSK 样例  ·  可调整参数后重新逐块验证。");
        return {};
    }

    if (selection.run) {
        // Apply the recommended controls atomically. A half-loaded preset must not
        // launch a sweep, restart the course receiver or reconfigure a running link.
        const QScopedValueRollback<bool> applying(applyingSample_,true);
        channel_={};
        courseCarrier_={};
        commonSnr_=37;
        courseMode_->setCurrentIndex(0);
        backend_->setCurrentIndex(0);
        modulation_->setCurrentIndex(modulation_->findData(int(psk::Psk::bpsk)));
        seed_->setValue(3199);
        noise_->setChecked(id!=Id::course);
        dirty_=true;
        channelSweepPending_=!sweep_.points.empty();
    }

    if (id==Id::course || id==Id::sweep) {
        {
            const QScopedValueRollback<bool> applying(applyingSample_,true);
            const QSignalBlocker tabs(passbandTabs_);
            passbandTabs_->setCurrentIndex(0);
            source_->setCurrentIndex(0);
            id_->setText("3199");
            rate_->setCurrentIndex(rate_->findData(8000));
            order_->setCurrentIndex(order_->findData(128));
            method_->setCurrentIndex(0);
            bandwidth_->setValue(1);
            windowTarget_->setChecked(true);
            ebN0_->setValue(12);
            firPath_->setCurrentIndex(0);
            if (id==Id::course) {
                findChild<QButtonGroup*>("courseViews")->button(0)->click();
                findChild<QButtonGroup*>("courseNodes")->button(2)->click();
            } else {
                sweepBits_->setCurrentIndex(sweepBits_->findData(8192));
                allRates_->setChecked(true);
                findChild<QPushButton*>("berSymbols")->setChecked(false);
                channelSweepPending_=false;
            }
        }
        selectPage(id==Id::course?0:1);
        publishChannel(ChannelProfile::Change::all);
        if (id==Id::sweep) startSweep();
        return {};
    }

    selectPage(id==Id::services?5:id==Id::live?3:2);
    if (selection.run) publishChannel(ChannelProfile::Change::all);
    if (id==Id::services) {
        setStatus("无线多业务样例  ·  比较队列丢弃和信道拒收，可修改调度策略再次实验。");
        mux::runSample(*this);
        return {};
    }
    const auto output=samples::destination(input,outputRoot_,id==Id::live);
    if (id==Id::live) {
        setStatus("本地音画样例  ·  每秒第一个画面亮起圆点，同步播放 880 Hz 短音。");
        livePage_->loadSample(input,output,selection.run);
        return {};
    }
    inputFile_->setText(input);
    codec_->setCurrentIndex(0);
    outputFile_->setText(output);
    if (!selection.run) {
        fileOptions_->setChecked(true);
        setStatus("已载入样例  ·  "+input);
        transferStatus_->setText("已载入样例，保留当前链路。点击发送并恢复文件开始实验，现有结果仍对应上次传输。");
        return {};
    }
    using Link=psk::PhysicalLink;
    const auto link=id==Id::movie?Link::adaptiveOfdm:
        (id==Id::image || id==Id::pdf)?Link::fixedOfdm:Link::singleCarrier;
    physicalLink_->setCurrentIndex(int(link));
    fileRate_->setCurrentIndex(fileRate_->findData(8e6));
    fec_->setChecked(true);
    startMedia(id==Id::archive);
    return {};
}
