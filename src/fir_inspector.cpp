#include "lab_theme.hpp"
#include "fir_inspector.hpp"
#include "plot.hpp"

#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTableWidget>
#include <QTextStream>
#include <QVBoxLayout>
#include <algorithm>

namespace {
QString number(double x) { return QString::number(x,'g',9); }
}

FirInspector::FirInspector(const QString& root)
{
    auto* layout=new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    auto* bar=new QHBoxLayout;
    stage_=new QComboBox;
    stage_->setObjectName("firStage");
    stage_->addItems({"发送低通   s → b","接收带通   d → e","接收低通   f → g"});
    axis_=new QComboBox;
    axis_->addItems({"实部 I","虚部 Q"});
    axis_->setObjectName("firAxis");
    index_=new QSpinBox;
    index_->setObjectName("firSample");
    index_->setPrefix("n = ");
    index_->setKeyboardTracking(false);
    slider_=new QSlider(Qt::Horizontal);
    auto* start=new QPushButton("起点");
    auto* boundary=new QPushButton("块边界");
    auto* tail=new QPushButton("拖尾");
    auto* csv=new QPushButton("导出乘加");
    tail->setObjectName("firTail");
    boundary->setObjectName("firBlockEdge");
    bar->addWidget(stage_);
    bar->addWidget(axis_);
    bar->addWidget(index_);
    bar->addWidget(slider_,1);
    bar->addWidget(start);
    bar->addWidget(boundary);
    bar->addWidget(tail);
    bar->addWidget(csv);
    layout->addLayout(bar);
    lengths_=new QLabel;
    lengths_->setObjectName("firLengths");
    lengths_->setWordWrap(true);
    layout->addWidget(lengths_);
    plot_=new Plot;
    plot_->setMinimumHeight(150);
    layout->addWidget(plot_,3);
    sum_=new QLabel;
    sum_->setWordWrap(true);
    sum_->setObjectName("firSum");
    sum_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(sum_);
    table_=new QTableWidget(0,6);
    table_->setObjectName("firProducts");
    table_->setHorizontalHeaderLabels({"抽头 k","输入下标 n−k","x[n−k]","h[k]","乘积","累加到 k"});
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(23);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(table_,3);
    connect(stage_,&QComboBox::currentIndexChanged,this,&FirInspector::changeStage);
    connect(axis_,&QComboBox::currentIndexChanged,this,&FirInspector::refresh);
    connect(slider_,&QSlider::valueChanged,index_,&QSpinBox::setValue);
    connect(index_,&QSpinBox::valueChanged,slider_,&QSlider::setValue);
    connect(index_,&QSpinBox::valueChanged,this,&FirInspector::refresh);
    connect(start,&QPushButton::clicked,this,[this]{index_->setValue(0);});
    connect(tail,&QPushButton::clicked,this,[this]{index_->setValue(int(input_->size()));});
    connect(boundary,&QPushButton::clicked,this,[this]{
        const auto size=run_->config.blockSize;
        const auto next=(index_->value()/size+1)*size;
        index_->setValue(int(next<input_->size()?next:size));
    });
    connect(csv,&QPushButton::clicked,this,[this,root]{
        const auto path=QFileDialog::getSaveFileName(this,"导出当前点的全部抽头",QDir(root).filePath("FIR-products.csv"),
            "CSV (*.csv)",nullptr,QFileDialog::DontUseNativeDialog);
        if (!path.isEmpty()) sum_->setText(save(path) ? "已导出乘加明细和实际输出   "+path : "写入失败，未保存");
    });
    setEnabled(false);
}

void FirInspector::inspect(const psk::Run& run)
{
    run_=&run;
    pending_=true;
    if (isVisible()) changeStage();
}

void FirInspector::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (pending_) changeStage();
}

void FirInspector::changeStage()
{
    if (!run_) return;
    pending_=false;
    const int stage=stage_->currentIndex();
    const auto& c=run_->config;
    input_=&run_->nodes[std::array<int,3>{0,3,5}[stage]];
    next_=&run_->nodes[std::array<int,3>{1,4,6}[stage]];
    full_=c.firPath==psk::FirPath::aligned ? &run_->firBeforeAlignment[stage] : next_;
    taps_=stage==1 ? &run_->bpf : &run_->lpf;
    setEnabled(!input_->empty() && full_->size()==input_->size()+taps_->size()-1);
    if (!isEnabled()) return;
    findChild<QPushButton*>("firBlockEdge")->setEnabled(c.firPath==psk::FirPath::blocked && c.blockSize<input_->size());
    const QSignalBlocker block(index_),block2(slider_),block3(axis_);
    axis_->setEnabled(stage!=1 && (stage==2 || c.modulation!=psk::Psk::bpsk));
    if (!axis_->isEnabled()) axis_->setCurrentIndex(0);
    const int last=int(full_->size())-1;
    index_->setRange(0,last);
    slider_->setRange(0,last);
    index_->setValue(std::min(last,int(taps_->size()-1)));
    slider_->setValue(index_->value());
    table_->setRowCount(int(taps_->size()));
    table_->scrollToTop();
    refresh();
}

void FirInspector::refresh()
{
    if (!run_ || !isEnabled()) return;
    const auto& c=run_->config;
    const int n=index_->value(),L=int(input_->size()),M=int(taps_->size());
    const double delay=(M-1)*.5;
    const auto axis=[q=axis_->currentIndex()](psk::Complex z){return q ? z.imag() : z.real();};
    const auto mode=c.firPath==psk::FirPath::blocked ? QString("分块叠加 · %1 点/块").arg(c.blockSize) :
        c.firPath==psk::FirPath::aligned ? QString("对齐等长 · %1").arg(M%2 ? "整数截取" : "半点带限插值") : QString("因果全卷积");
    lengths_->setText(QString("%1    输入 %2 点 · %3 抽头    完整输出 %4 点    传给下一级 %5 点    单级群延时 %6 点 / %7 ms")
        .arg(mode).arg(L).arg(M).arg(full_->size()).arg(next_->size()).arg(delay).arg(1000*delay/c.sampleRate,0,'f',4));
    QVector<QPointF> x,y,out;
    const int radius=std::max(M,3*run_->samplesPerSymbol);
    for (int j=std::max(0,n-radius);j<=std::min(n+radius,L+M-2);++j) {
        if (j<L) x.append({double(j),axis((*input_)[j])});
        y.append({double(j),axis((*full_)[j])});
        if (next_!=full_ && j<L) out.append({double(j),axis((*next_)[j])});
    }
    const auto measured=axis((*full_)[n]);
    QVector<Trace> curves{{"输入 x",QColor("#82a3ff"),x},{"完整 y",QColor("#4addcd"),y}};
    if (!out.isEmpty()) curves.append({"对齐输出",QColor("#ff88b9"),out,Qt::DashLine});
    Trace point{"当前点",QColor("#ffc370"),{{double(n),measured}}};
    point.dotOnly=point.dots=true;
    curves.append(point);
    const QString region=n>=L?"拖尾 · 输入已结束":n<M-1?"起始 · 历史不足补零":"全部抽头有输入";
    plot_->setPlot("卷积输入与输出",QString("n = %1    %2    %3 ms    %4").arg(n).arg(region)
        .arg(1000.*n/c.sampleRate,0,'f',4).arg(axis_->currentText()),"样点 n","幅度",std::move(curves));
    double sum=0;
    int valid=0;
    table_->setUpdatesEnabled(false);
    for (int k=0;k<M;++k) {
        const int j=n-k;
        const bool inside=j>=0 && j<L;
        const double v=inside?axis((*input_)[j]):0.;
        const double h=(*taps_)[k];
        sum+=v*h;
        valid+=inside;
        const auto source=!inside?QString("%1 · 补零").arg(j):c.firPath==psk::FirPath::blocked
            ?QString("%1 · 块%2").arg(j).arg(j/c.blockSize+1):QString::number(j);
        const QStringList cells{QString::number(k),source,number(v),number(h),number(v*h),number(sum)};
        for (int col=0;col<cells.size();++col) {
            auto* item=table_->item(k,col);
            if (!item) {
                item=new QTableWidgetItem;
                table_->setItem(k,col,item);
                item->setTextAlignment(Qt::AlignRight|Qt::AlignVCenter);
            }
            item->setText(cells[col]);
            labtheme::tint(item,inside ? col==5?labtheme::Tone::Success:labtheme::Tone::Text : labtheme::Tone::Muted);
        }
    }
    table_->setUpdatesEnabled(true);
    sum_->setText(QString("y[%1] = Σ h[k] x[%1−k]    有效项 %2 / %3    逐项和 %4    实际值 %5    绝对误差 %6")
        .arg(n).arg(valid).arg(M).arg(number(sum),number(measured),QString::number(std::abs(sum-measured),'g',4)));
    sum_->setProperty("residual",std::abs(sum-measured));
}

bool FirInspector::save(const QString& path) const
{
    if (!run_ || !isEnabled()) return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly|QIODevice::Text)) return false;
    QTextStream out(&file);
    out.setRealNumberPrecision(17);
    out<<"stage,fs_hz,mode,block_size,input_length,tap_count,n,k,input_index,in_range,x_i,x_q,h,product_i,product_q,sum_i,sum_q,y_i,y_q\n";
    psk::Complex sum{};
    const int n=index_->value();
    const auto& c=run_->config;
    const auto y=(*full_)[n];
    for (int k=0;k<int(taps_->size());++k) {
        const bool inside=n>=k && n-k<int(input_->size());
        const auto x=inside ? (*input_)[n-k] : psk::Complex{};
        const auto h=(*taps_)[k];
        sum+=x*h;
        out<<stage_->currentIndex()<<','<<c.sampleRate<<','<<int(c.firPath)<<','<<(c.firPath==psk::FirPath::blocked?c.blockSize:0)
           <<','<<input_->size()<<','<<taps_->size()<<','<<n<<','<<k<<','<<n-k<<','<<int(inside)<<','<<x.real()<<','<<x.imag()
           <<','<<h<<','<<x.real()*h<<','<<x.imag()*h<<','<<sum.real()<<','<<sum.imag()<<','<<y.real()<<','<<y.imag()<<'\n';
    }
    out.flush();
    return out.status()==QTextStream::Ok && file.commit();
}
