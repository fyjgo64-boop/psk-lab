#pragma once

#include <QColor>

class QComboBox;
class QTableWidgetItem;
class QWidget;

namespace labtheme {

// Only the GUI thread reads this palette. Signal data and recordings stay independent.
struct Colors {
    QColor canvas, surface, field, raised, hover, border, grid;
    QColor text, muted, disabled, accent, onAccent, selected, selectedText;
    QColor tx, rx, warning, error, violet;
    bool light;
};
const Colors& colors();
QColor signalColor(QColor color);
QColor wash(QColor color, int percent = 12);

enum class Tone { Text, Muted, Success, Warning };
void tint(QTableWidgetItem* item, Tone tone);
void tint(QWidget* widget, Tone tone);

void initialize();
QComboBox* selector(QWidget* parent);
} // namespace labtheme
