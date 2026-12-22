#pragma once

class QString;
class Window;
int checkPassbandDsp(Window& window,const QString& directory);
int checkBusinessSymbols(Window& window,const QString& directory,const QString& source,const QString& mode);

int checkSharedChannel(Window& window,const QString& directory,const QString& video,bool adaptive);
int checkFileSymbols(Window& window,const QString& directory,const QString& path,bool cuda);
int checkSignalPanel(Window& window, const QString& directory);
int checkCarrierControls(Window& window,const QString& directory,const QString& input,bool testGap=false);
int checkRuntimeLog(Window& window);
int checkReplayCapture(Window& window, const QString& video, const QString& output, int mode);
int checkReplayImport(Window& window, const QString& path, const QString& screenshot);
int checkSpectrumStudy(Window& window, const QString& directory);
int checkLiveControls(Window& window, const QString& directory, const QString& video);
int checkAutoBitrate(Window& window, const QString& directory, const QString& video, int durationSeconds);
int checkMediaUi(Window& window, const QString& directory, const QString& video,
                 const QString& fullRecovery, const QString& pdf, int onlyPreset);
int checkPdfPreview(Window& window, const QString& directory, const QString& pdf);
int checkComparison(Window& window, const QString& directory, const QString& video, const QString& recovery);
int checkReceivedVideo(Window& window, const QString& directory, const QString& video);
