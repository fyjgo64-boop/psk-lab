#pragma once

#include <QString>

class QWidget;
class Window;

namespace samples {
enum class Id {
    course, twoFrames, damaged, nyquist, sweep,
    text, image, pdf, speech, movie, live, archive, services
};

struct Selection {
    Id id;
    bool run;
};

bool choose(QWidget* parent, Selection& selection);
QString materialize(Id id, const QString& outputRoot, QString& error);
QString destination(const QString& input, const QString& outputRoot, bool stream);
int check(Window& window, const QString& output, bool hardware);
} // namespace samples
