#pragma once

#include <QImage>
#include <QWidget>

class QLabel;
class QProcess;
class QScrollArea;
class QSpinBox;

class PdfPreview final : public QWidget {
public:
    explicit PdfPreview(QWidget* parent = nullptr);
    ~PdfPreview() override;
    void setFile(QString path);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void loadPage();
    void displayPage();

    QString path_;
    unsigned revision_ = 0;
    unsigned loadingRevision_ = 0;
    bool loading_ = false;
    QImage image_;
    QProcess* worker_;
    QLabel* status_;
    QLabel* canvas_;
    QScrollArea* scroll_;
    QSpinBox* page_;
};
