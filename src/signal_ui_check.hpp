#pragma once

class QString;
class Window;

int checkSignalPanel(Window& window, const QString& directory);
int checkRuntimeLog(Window& window);
int checkSpectrumStudy(Window& window, const QString& directory);
int checkLiveControls(Window& window, const QString& directory, const QString& video);
int checkAutoBitrate(Window& window, const QString& directory, const QString& video, int durationSeconds);
int checkMediaUi(Window& window, const QString& directory, const QString& video,
                 const QString& fullRecovery, const QString& pdf, int onlyPreset);
int checkPdfPreview(Window& window, const QString& directory, const QString& pdf);
int checkComparison(Window& window, const QString& directory, const QString& video, const QString& recovery);
int checkReceivedVideo(Window& window, const QString& directory, const QString& video);
