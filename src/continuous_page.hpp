#pragma once
#include <QString>
#include "lab_samples.hpp"
class QWidget;

QWidget* continuousPage(const QString& root);
bool continuousRunning(QWidget* page);
void runContinuousSample(QWidget* page,samples::Id id,const QString& input);
int checkContinuousPage(QWidget& window,const QString& output);
