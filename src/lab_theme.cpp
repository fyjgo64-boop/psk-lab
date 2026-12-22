#include "lab_theme.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QPainter>
#include <QSettings>
#include <QStyle>
#include <QTableWidget>

namespace labtheme {
namespace {
struct Theme {
    const char* id;
    const char* title;
    Colors palette;
};
const Theme themes[] = {
    {"iris", "暮光紫", {
        "#10121b", "#191c2a", "#121521", "#232739", "#30364c", "#363c53", "#2b3146",
        "#f1f3ff", "#acb5d1", "#828ba9", "#b4a5ff", "#1d153b", "#342e58", "#d9d1ff",
        "#51dfc2", "#8cb8ff", "#ffc074", "#ff8498", "#d8a0ff", false}},
    {"day", "晴空白", {
        "#edf2f8", "#ffffff", "#f7f9fe", "#f1f5fc", "#e5ecfb", "#c7d3e4", "#dde5f0",
        "#14223d", "#50617c", "#63728c", "#2658c9", "#ffffff", "#dfeaff", "#1547b4",
        "#007463", "#275ac4", "#995000", "#b32745", "#7339b1", true}},
    {"marine", "深海青", {
        "#0b1625", "#112134", "#0c1a2b", "#192b42", "#243b54", "#304661", "#253d55",
        "#edf4ff", "#a7bbd3", "#7f96af", "#4addcd", "#09272a", "#163d47", "#99f5e7",
        "#4addcd", "#96b2ff", "#ffbf71", "#ff8791", "#c6a1ff", false}}
};
int current = 0;
constexpr int toneRole = Qt::UserRole + 175;
const char* const toneNames[] = {"text","muted","success","warning"};

QString settingsPath()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath("PSKLab.ini");
}

QString styleSheet()
{
    QString sheet = QStringLiteral(R"QSS(
        QWidget { color: @text; font-size: 13px; }
        QMainWindow, QWidget#shell, QWidget#dialog, QDialog, QScrollArea, QScrollArea > QWidget > QWidget,
        QWidget#continuousPage, QTabWidget::pane, QTabWidget > QStackedWidget { background: @canvas; }
        QFrame#top { background: @surface; border-bottom: 1px solid @border; }
        QFrame#bottom { background: @surface; border-top: 1px solid @border; }
        QFrame#panel, QFrame#sidebar, QWidget[card="true"], QScrollArea#engineeringSidebar {
            background: @surface; border: 1px solid @border; border-radius: 10px;
        }
        QFrame#sidebar QScrollArea, QFrame#sidebar QScrollArea > QWidget > QWidget,
        QScrollArea#engineeringSidebar > QWidget > QWidget { background: @surface; }
        QWidget[card="true"] { padding: 8px; color: @muted; }
        QFrame#rule { background: @border; }
        QTabWidget::pane { border: 0; border-top: 1px solid @border; padding-top: 8px; }
        QTabBar { background: transparent; border: 0; }
        QTabBar::tab { background: transparent; color: @muted; padding: 7px 14px;
                       border: 0; border-bottom: 2px solid transparent; margin-right: 4px;
                       border-top-left-radius: 6px; border-top-right-radius: 6px; }
        QTabBar::tab:!selected:hover { background: @hover; color: @text; }
        QTabBar::tab:selected { background: @selected; color: @selectedText; border-bottom-color: @accent; }
        QTabBar::tab:disabled { color: @disabled; }
        QLabel#brand { font-size: 22px; font-weight: 700; }
        QLabel#title { font-size: 23px; font-weight: 700; }
        QLabel#section { font-size: 16px; font-weight: 700; }
        QLabel#muted, QLabel[compact="true"] { color: @muted; font-size: 12px; }
        QLabel#metric, QLabel#metricAccent { font-size: 27px; font-weight: 700; }
        QLabel#metricAccent, QLabel[tone="success"] { color: @tx; }
        QLabel[tone="muted"] { color: @muted; }
        QLabel[tone="warning"] { color: @warning; }
        QLabel#arrow { color: @disabled; font-size: 17px; }
        QLabel#bits { color: @text; font-family: Consolas; font-size: 13px; }
        QLabel#engine { color: @tx; font-weight: 600; font-size: 12px; }
        QPushButton, QToolButton { color: @text; background: @raised; border: 1px solid @border;
                                   border-radius: 6px; min-height: 28px; padding: 1px 10px; }
        QPushButton:hover, QToolButton:hover { background: @hover; border-color: @disabled; }
        QPushButton:pressed { background: @field; }
        QPushButton:checked, QToolButton:checked { background: @selected; border-color: @accent; color: @selectedText; }
        QPushButton:focus, QToolButton:focus { border-color: @accent; }
        QPushButton:disabled, QToolButton:disabled { color: @disabled; border-color: @grid; background: @surface; }
        QPushButton[primary="true"] { color: @onAccent; background: @accent; border-color: @accent; font-weight: 700; }
        QPushButton[primary="true"]:hover { border-color: @text; }
        QPushButton[primary="true"]:pressed { border-color: @onAccent; }
        QPushButton[primary="true"]:disabled { background: @raised; color: @disabled; border-color: @border; }
        QPushButton#nav { background: transparent; border-color: transparent; min-height: 33px; padding: 0 10px; color: @muted; }
        QPushButton#nav:hover { background: @hover; color: @text; }
        QPushButton#nav:checked { color: @selectedText; background: @selected; font-weight: 600; }
        QPushButton#nav:focus { border-color: @accent; }
        QPushButton#select { min-height: 27px; }
        QPushButton#node { min-height: 30px; padding: 1px 2px; font-size: 12px; }
        QLineEdit, QComboBox, QAbstractSpinBox, QTextEdit, QPlainTextEdit {
            background: @field; border: 1px solid @border; border-radius: 6px;
            min-height: 28px; padding: 0 7px; selection-background-color: @accent; selection-color: @onAccent;
        }
        QComboBox#themeSelector { background: @raised; min-height: 28px; }
        QLineEdit:hover, QComboBox:hover, QAbstractSpinBox:hover { border-color: @disabled; }
        QLineEdit:focus, QComboBox:focus, QAbstractSpinBox:focus, QTextEdit:focus, QPlainTextEdit:focus { border-color: @accent; }
        QLineEdit:disabled, QComboBox:disabled, QAbstractSpinBox:disabled, QCheckBox:disabled { color: @disabled; }
        QComboBox QAbstractItemView, QMenu { background: @surface; border: 1px solid @border;
            selection-background-color: @selected; selection-color: @selectedText; outline: none; }
        QMenu::item { padding: 6px 18px; }
        QMenu::item:selected { background: @selected; color: @selectedText; }
        QCheckBox { spacing: 6px; }
        QComboBox::drop-down { border: none; width: 20px; }
        QComboBox::down-arrow, QAbstractSpinBox::down-arrow { image: url(:/lab/down.svg); width: 11px; height: 11px; }
        QAbstractSpinBox::up-arrow { image: url(:/lab/up.svg); width: 11px; height: 11px; }
        QAbstractSpinBox::up-button, QAbstractSpinBox::down-button {
            subcontrol-origin: padding; width: 19px; height: 14px; border: none;
        }
        QAbstractSpinBox::up-button { subcontrol-position: top right; }
        QAbstractSpinBox::down-button { subcontrol-position: bottom right; }
        QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid @disabled; background: @field; border-radius: 4px; }
        QCheckBox::indicator:hover { border-color: @accent; }
        QCheckBox::indicator:checked { background: @tick; border-color: @tick; image: url(:/lab/tick.svg); }
        QCheckBox::indicator:indeterminate { background: @selected; border-color: @accent; }
        QCheckBox::indicator:checked:disabled { background: @disabled; border-color: @disabled; }
        QTableView, QTreeView, QListWidget { background: @surface; alternate-background-color: @raised;
            border: 1px solid @border; border-radius: 6px; gridline-color: @grid; }
        QHeaderView::section, QTableCornerButton::section { background: @raised; color: @muted; border: 0; padding: 6px 8px; }
        QAbstractItemView::item:selected { background: @selected; color: @selectedText; }
        QProgressBar { background: @field; color: @text; border: 1px solid @border; border-radius: 5px; min-height: 14px; text-align: center; }
        QProgressBar::chunk { background: @progress; border-radius: 4px; }
        QSlider::groove:horizontal { height: 4px; background: @border; border-radius: 2px; }
        QSlider::sub-page:horizontal { background: @accent; border-radius: 2px; }
        QSlider::handle:horizontal { background: @accent; border: 2px solid @surface; width: 12px; margin: -6px 0; border-radius: 8px; }
        QSlider::handle:horizontal:disabled, QSlider::sub-page:horizontal:disabled { background: @disabled; }
        QScrollBar:vertical { background: transparent; width: 9px; }
        QScrollBar:horizontal { background: transparent; height: 9px; }
        QScrollBar::handle { background: @border; border-radius: 4px; min-height: 23px; min-width: 23px; }
        QScrollBar::handle:hover { background: @disabled; }
        QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
        QScrollBar::add-line, QScrollBar::sub-line { height: 0; width: 0; }
        QToolTip { background: @raised; color: @text; padding: 4px; border: 1px solid @border; }
    )QSS");
    const auto& c = colors();
    return sheet.replace("@canvas",c.canvas.name()).replace("@surface",c.surface.name())
        .replace("@field",c.field.name()).replace("@raised",c.raised.name()).replace("@hover",c.hover.name())
        .replace("@border",c.border.name()).replace("@grid",c.grid.name()).replace("@text",c.text.name())
        .replace("@muted",c.muted.name()).replace("@disabled",c.disabled.name()).replace("@accent",c.accent.name())
        .replace("@onAccent",c.onAccent.name()).replace("@selectedText",c.selectedText.name())
        .replace("@selected",c.selected.name()).replace("@tx",c.tx.name()).replace("@warning",c.warning.name())
        .replace("@tick",c.light?c.accent.name():c.accent.darker(175).name())
        .replace("@progress",wash(c.accent,40).name());
}

void apply(int index)
{
    current = index;
    const auto& c = colors();
    QPalette p;
    p.setColor(QPalette::Window,c.canvas);
    p.setColor(QPalette::Base,c.field);
    p.setColor(QPalette::AlternateBase,c.raised);
    p.setColor(QPalette::Button,c.raised);
    p.setColor(QPalette::Highlight,c.accent);
    p.setColor(QPalette::HighlightedText,c.onAccent);
    p.setColor(QPalette::ToolTipBase,c.raised);
    p.setColor(QPalette::ToolTipText,c.text);
    p.setColor(QPalette::PlaceholderText,c.muted);
    p.setColor(QPalette::Link,c.rx);
    p.setColor(QPalette::Light,c.hover);
    p.setColor(QPalette::Mid,c.border);
    p.setColor(QPalette::Dark,c.grid);
    for (auto role : {QPalette::WindowText,QPalette::Text,QPalette::ButtonText}) {
        p.setColor(role,c.text);
        p.setColor(QPalette::Disabled,role,c.disabled);
    }
    qApp->setPalette(p);
    qApp->setStyleSheet(styleSheet());
    for (auto* w : QApplication::allWidgets()) {
        if (auto* t = qobject_cast<QTableWidget*>(w)) {
            // A table may still contain an earlier run. Repaint its annotations without replaying it.
            const QSignalBlocker block(t);
            for (int row=0; row<t->rowCount(); ++row)
                for (int col=0; col<t->columnCount(); ++col) {
                    auto* item = t->item(row,col);
                    if (item && item->data(toneRole).isValid())
                        tint(item,static_cast<Tone>(item->data(toneRole).toInt()));
                }
        }
        if (w->isWindow()) w->update();
    }
}
} // namespace

const Colors& colors() { return themes[current].palette; }

QColor wash(QColor color, int percent)
{
    const auto& bg=colors().surface;
    const auto mix=[percent](int x,int y){ return (x*percent+y*(100-percent))/100; };
    return {mix(color.red(),bg.red()),mix(color.green(),bg.green()),mix(color.blue(),bg.blue())};
}

QColor signalColor(QColor color)
{
    // Traces can outlive a theme change. Preserve hue and alpha (eye overlays), never rewrite samples.
    if (colors().light && color.lightnessF()>.43f)
        color.setHslF(color.hslHueF(),qMin(1.f,color.hslSaturationF()*1.1f),.33f,color.alphaF());
    return color;
}

void tint(QTableWidgetItem* item, Tone tone)
{
    const auto& c=colors();
    item->setData(toneRole,static_cast<int>(tone));
    item->setForeground(tone==Tone::Warning?c.warning:tone==Tone::Success?c.tx:tone==Tone::Muted?c.muted:c.text);
}

void tint(QWidget* w, Tone tone)
{
    const auto name=QString::fromLatin1(toneNames[static_cast<int>(tone)]);
    if (w->property("tone").toString()==name) return;
    w->setProperty("tone",name);
    w->style()->unpolish(w);
    w->style()->polish(w);
    w->update();
}

void initialize()
{
    const auto saved = QSettings(settingsPath(),QSettings::IniFormat).value("appearance/theme").toString();
    for (int i=0; i<int(std::size(themes)); ++i)
        if (saved==themes[i].id) current=i;
    apply(current);
}

QComboBox* selector(QWidget* parent)
{
    auto* box=new QComboBox(parent);
    box->setObjectName("themeSelector");
    box->setAccessibleName("配色主题");
    box->setToolTip("全局配色主题 · 立即切换并记住选择");
    box->setIconSize({16,16});
    box->setCursor(Qt::PointingHandCursor);
    for (const auto& theme : themes) {
        QPixmap icon(32,32);
        icon.setDevicePixelRatio(2);
        icon.fill(Qt::transparent);
        QPainter p(&icon);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(theme.palette.border,1));
        p.setBrush(theme.palette.surface);
        p.drawEllipse(QRectF(1,1,14,14));
        p.setPen(Qt::NoPen);
        p.setBrush(theme.palette.accent);
        p.drawEllipse(QRectF(4,4,8,8));
        p.end();
        box->addItem(QIcon(icon),QString::fromUtf8(theme.title),theme.id);
    }
    box->setCurrentIndex(current);
    QObject::connect(box,&QComboBox::currentIndexChanged,box,[](int index){
        if (index>=0 && index<int(std::size(themes))) apply(index);
    });
    // Only deliberate user selection is persistent. Screenshots and UI tests must not overwrite preferences.
    QObject::connect(box,&QComboBox::activated,box,[box](int index){
        QSettings(settingsPath(),QSettings::IniFormat).setValue("appearance/theme",box->itemData(index));
    });
    return box;
}
} // namespace labtheme
