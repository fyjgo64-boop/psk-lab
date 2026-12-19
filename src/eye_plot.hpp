#pragma once

#include "psklab/eye.hpp"
#include <QJsonObject>
#include <QString>

class Plot;
class QComboBox;
void addEyeStages(QComboBox& combo);
QString eyeSummary(const psk::EyeWindow& eye);
QString eyeHelp();
QString eyeTitle(const psk::EyeWindow& eye);
void drawEye(Plot& plot, const psk::EyeWindow& eye, bool keepScale, bool density = true);
QJsonObject exportEye(const psk::EyeWindow& eye);
