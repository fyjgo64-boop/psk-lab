#include "pdf_preview.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QProcess>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <utility>

PdfPreview::PdfPreview(QWidget* parent)
    : QWidget(parent), worker_(new QProcess(this)), status_(new QLabel), canvas_(new QLabel), scroll_(new QScrollArea),
      page_(new QSpinBox)
{
    setObjectName(QStringLiteral("receivedPdfPreview"));
    canvas_->setObjectName(QStringLiteral("receivedPdfPage"));
    page_->setAccessibleName(QStringLiteral("PDF 页码"));
    page_->setRange(1, 1);
    page_->setEnabled(false);
    scroll_->setWidget(canvas_);
    scroll_->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* controls = new QHBoxLayout;
    controls->addWidget(status_, 1);
    controls->addWidget(page_);
    layout->addLayout(controls);
    layout->addWidget(scroll_, 1);
    connect(page_, &QSpinBox::valueChanged, this, [this] {
        ++revision_;
        loadPage();
    });
    worker_->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
    connect(worker_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exit) {
        loading_ = false;
        const auto data = worker_->readAllStandardOutput();
        const auto error = worker_->readAllStandardError().trimmed();
        if (loadingRevision_ != revision_) {
            loadPage();
            return;
        }
        const auto end = data.indexOf('\n');
        const int count = end > 0 ? data.first(end).toInt() : 0;
        image_ = {};
        if (exit == QProcess::NormalExit && code == 0 && count > 0) image_.loadFromData(data.sliced(end + 1));
        if (image_.isNull()) {
            status_->setText(error.isEmpty() ? QStringLiteral("PDF 页面无法预览。")
                : QStringLiteral("PDF 页面无法预览（%1）").arg(QString::fromUtf8(error)));
            return;
        }
        page_->setMaximum(count);
        page_->setEnabled(count > 1);
        status_->setText(QStringLiteral("第 %1 / %2 页").arg(page_->value()).arg(count));
        displayPage();
        scroll_->verticalScrollBar()->setValue(0);
    });
    connect(worker_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        loading_ = false;
        if (loadingRevision_ != revision_) loadPage();
        else status_->setText(QStringLiteral("无法启动 PDF 预览组件。"));
    });
}

PdfPreview::~PdfPreview()
{
    if (worker_->state() != QProcess::NotRunning) {
        worker_->disconnect(this);
        worker_->kill();
        worker_->waitForFinished(1000);
    }
}

void PdfPreview::setFile(QString path)
{
    path_ = std::move(path);
    ++revision_;
    image_ = {};
    canvas_->clear();
    canvas_->resize(0, 0);
    {
        const QSignalBlocker blocked(page_);
        page_->setValue(1);
        page_->setMaximum(1);
        page_->setEnabled(false);
    }
    loadPage();
}

void PdfPreview::loadPage()
{
    if (loading_ || path_.isEmpty()) return;
    status_->setText(QStringLiteral("正在渲染 PDF…"));
    loading_ = true;
    loadingRevision_ = revision_;
    const auto program = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("psklab_pdf_render.exe"));
    worker_->start(program, {QDir::toNativeSeparators(path_), QString::number(page_->value() - 1)}, QIODevice::ReadOnly);
}

void PdfPreview::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    displayPage();
}

void PdfPreview::displayPage()
{
    if (image_.isNull()) return;
    const auto width = std::min(image_.width(), qMax(1, scroll_->viewport()->width() - 20));
    const auto pixmap = QPixmap::fromImage(image_.scaledToWidth(width, Qt::SmoothTransformation));
    canvas_->setPixmap(pixmap);
    canvas_->resize(pixmap.size());
}
