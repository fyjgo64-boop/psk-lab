#include "signal_ui_check.hpp"
#include "window.hpp"
#include "signal_panel.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLineEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QWheelEvent>

namespace {

template <typename Predicate> bool waitFor(Predicate ready)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!ready() && elapsed.elapsed() < 10000) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    return ready();
}

template <typename Widget> Widget* control(QWidget& parent, const char* name)
{
    return parent.findChild<Widget*>(QString::fromLatin1(name));
}

} // namespace

int checkSignalPanel(Window& window, const QString& directory)
{
    const QDir output(directory);
    if (directory.isEmpty() || !QDir().mkpath(directory) || !waitFor([&] { return window.hasRun(); })) return 2;
    auto* launch = control<QPushButton>(window, "signalPanelButton");
    auto* instrument = static_cast<SignalPanel*>(control<QDialog>(window, "globalSignalPanel"));
    for (int page = 0; page < 4; ++page) {
        window.selectPage(page);
        if (!launch->isVisible() || !launch->isEnabled()) return 3;
        launch->click();
        if (!instrument->isVisible()) return 3;
        instrument->close();
    }
    launch->click();
    auto* source = control<QComboBox>(*instrument, "signalSource");
    auto* view = control<QComboBox>(*instrument, "signalView");
    auto* node = control<QComboBox>(*instrument, "signalNode");
    auto* freeze = control<QPushButton>(*instrument, "signalFreeze");
    auto* plot = static_cast<Plot*>(control<QWidget>(*instrument, "signalPlot"));
    auto selectSource = [&](psk::SignalSource value) { source->setCurrentIndex(source->findData(static_cast<int>(value))); };
    const auto save = [&](const QString& name) { return instrument->exportSnapshot(output.filePath(name + QStringLiteral(".json"))); };

    selectSource(psk::SignalSource::basicPsk);
    view->setCurrentIndex(0);
    node->setCurrentIndex(node->findData(static_cast<int>(psk::SignalNode::transmitted)));
    if (!save(QStringLiteral("ui-psk-time"))) return 4;
    freeze->click();
    view->setCurrentIndex(1);
    const auto domain = plot->visibleDomain();
    const QPointF center(plot->rect().center());
    QWheelEvent zoom(center, plot->mapToGlobal(center), {}, {0, 120}, Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
    QApplication::sendEvent(plot, &zoom);
    if (source->isEnabled() || plot->visibleDomain().width() >= domain.width() || !save(QStringLiteral("ui-psk-spectrum"))) return 5;
    control<QPushButton>(*instrument, "signalResetScale")->click();
    if (plot->visibleDomain() != domain) return 5;
    view->setCurrentIndex(2);
    if (!save(QStringLiteral("ui-psk-eye"))) return 6;

    auto* modulation = control<QComboBox>(window, "courseModulation");
    modulation->setCurrentIndex(modulation->findData(4));
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        control<QCheckBox>(*dialog, "recoverSync")->setChecked(true);
        control<QDoubleSpinBox>(*dialog, "channelPhase")->setValue(40);
        dialog->accept();
    });
    control<QPushButton>(window, "channelSettings")->click();
    auto* run = control<QPushButton>(window, "run");
    run->click();
    if (!waitFor([&] { return run->isEnabled(); }) || !save(QStringLiteral("ui-psk-held"))) return 7;
    freeze->click();
    selectSource(psk::SignalSource::professionalPsk);
    if (control<QPushButton>(*instrument, "signalExport")->isEnabled()) return 7;
    run->click();
    if (!waitFor([&] { return run->isEnabled(); })) return 7;
    instrument->refresh();
    view->setCurrentIndex(3);
    if (!save(QStringLiteral("ui-professional"))) return 7;
    view->setCurrentIndex(7);
    if (!save(QStringLiteral("ui-professional-evm"))) return 7;
    view->setCurrentIndex(3);

    QTemporaryDir media(output.filePath(QStringLiteral("instrument-ui-XXXXXX")));
    QFile payload(media.filePath(QStringLiteral("input.txt")));
    QByteArray text;
    text.reserve(896);
    const auto bits = psk::randomBits(896 * 6, 3199);
    for (std::size_t i = 0; i < bits.size(); i += 6) {
        unsigned word = 0;
        for (std::size_t j = 0; j < 6; ++j) word = (word << 1) | bits[i + j];
        text.append(static_cast<char>('!' + word));
    }
    if (!media.isValid() || !payload.open(QIODevice::WriteOnly) || payload.write(text) != text.size()) return 8;
    payload.close();
    window.selectPage(2);
    auto* start = control<QPushButton>(window, "transferStart");
    control<QLineEdit>(window, "transferInput")->setText(payload.fileName());
    control<QComboBox>(window, "transferLink")->setCurrentIndex(static_cast<int>(psk::PhysicalLink::adaptiveOfdm));
    auto transfer = [&](const QString& name) {
        const auto recovered = media.filePath(name);
        control<QLineEdit>(window, "transferOutput")->setText(recovered);
        start->click();
        return waitFor([&] { return start->isEnabled(); }) && QFileInfo::exists(recovered);
    };
    if (!transfer(QStringLiteral("received.txt"))) return 8;
    selectSource(psk::SignalSource::textFile);
    node->setCurrentIndex(node->findData(static_cast<int>(psk::SignalNode::fftBefore)));
    if (!save(QStringLiteral("ui-ofdm-before"))) return 9;
    node->setCurrentIndex(node->findData(static_cast<int>(psk::SignalNode::fftAfter)));
    if (!save(QStringLiteral("ui-ofdm-after")) || !instrument->grab().save(output.filePath(QStringLiteral("instrument.png")))) return 9;
    view->setCurrentIndex(2);
    if (!node->currentText().isEmpty() || !save(QStringLiteral("ui-ofdm-eye"))) return 9;
    view->setCurrentIndex(4);
    if (!save(QStringLiteral("ui-ofdm-snr"))) return 9;
    view->setCurrentIndex(5);
    if (!save(QStringLiteral("ui-ofdm-evm"))) return 9;
    view->setCurrentIndex(6);
    if (!save(QStringLiteral("ui-ofdm-modulation"))) return 9;
    view->setCurrentIndex(7);
    if (!save(QStringLiteral("ui-ofdm-decision-evm"))) return 9;

    instrument->close();
    if (!transfer(QStringLiteral("received-while-closed.txt"))) return 10;
    launch->click();
    return save(QStringLiteral("ui-ofdm-reopened")) ? 0 : 10;
}
