#pragma once

#include "media.hpp"
#include "lab_samples.hpp"
#include "radio_controls.hpp"
#include "plot.hpp"
#include "psklab/simulation.hpp"
#include "psklab/eye.hpp"

#include <QFutureWatcher>
#include <QMainWindow>

#include <atomic>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QMediaPlayer;
class QPlainTextEdit;
class FileSymbolView;
class CourseSymbols;
class FirInspector;
struct CourseCapture;
class QPushButton;
class QSlider;
class QSpinBox;
class QStackedWidget;
class QTableWidget;
class QTabWidget;
class QSurface3DSeries;
class LivePage;
class PdfPreview;
class SignalPanel;

class Window final : public QMainWindow {
public:
    explicit Window(QWidget* parent = nullptr);
    bool hasRun() const;
    void selectPage(int page);
    void openEngineering();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    struct Observations {
        psk::Run run;
        std::array<psk::Signal, 2> courseWaveforms;
        std::array<psk::Spectrum, psk::courseNodeCodes.size()> spectrum;
        std::array<psk::Spectrum, 2> filters;
        psk::PassbandSpectrumStudy spectrumStudy;
        QString error;

        const psk::Signal& waveform(std::size_t node) const
        {
            return node < run.nodes.size() ? run.nodes[node] : courseWaveforms[node - run.nodes.size()];
        }
    };

    struct SweepResult {
        psk::Configuration config;
        std::vector<psk::ErrorPoint> points;
        int capturedRow=0;
        std::shared_ptr<const CourseCapture> capture;
        QString error;
    };

    QWidget* buildParameters();
    QWidget* buildLab();
    QWidget* buildBer();
    QWidget* buildMedia();
    void editChannel();
    void publishChannel(ChannelProfile::Change change);
    void updateFileLink();
    void showAirProgress(const FileProgress& progress);
    FileSymbolView* symbols_=nullptr;
    QPushButton* fileOptions_=nullptr;
    QLabel* fileRoute_=nullptr;
    double commonSnr_=37;
    psk::Configuration configuration() const;
    void markChanged();
    void syncChanged();
    bool sourceReady() const;
    void importRecording();
    void startRun();
    void showRun();
    void updateWave();
    void updateFilter();
    void updateSync();
    void updateSpectrumStudy();
    void setSignalPanelVisible(bool visible);
    void startSweep();
    void showSweep();
    void updateBerSurface();
    void startMedia(bool openArchive=false);
    bool openSampleArchive_=false;
    bool applyingSample_=false;
    void openSamples(samples::Id initial);
    QString loadSample(samples::Selection selection);
    friend int samples::check(Window&,const QString&,bool);
    void showMedia();
#ifdef PSKLAB_QT_MULTIMEDIA
    void loadReceivedMedia(bool showVideo);
#endif
    void captureVideo();
    void exportCsv();
    void saveCharts();
    void setStatus(const QString& message);

    QString gpuName_;
    QString outputRoot_;
    psk::Channel channel_;
    psk::CarrierSettings courseCarrier_;
    QComboBox* courseMode_=nullptr;
    int selectedNode_ = 2;
    int selectedFilter_ = 0;
    bool phaseView_ = false;
    bool dirty_ = false;
    bool channelSweepPending_=false;
    bool repeatRun_ = false;
    std::shared_ptr<std::atomic_bool> repeatSweep_;
    bool closeWhenIdle_ = false;
    int page_ = 0;

    Observations observations_;
    SweepResult sweep_;
    MediaResult media_;
    MediaRequest mediaRequest_;
    QFutureWatcher<Observations> runWatcher_;
    QFutureWatcher<SweepResult> sweepWatcher_;
    QFutureWatcher<MediaResult> mediaWatcher_;
    std::atomic_bool cancelMedia_{false};
    std::shared_ptr<psk::SignalMonitor> instrument_ = std::make_shared<psk::SignalMonitor>();
    std::chrono::system_clock::time_point lastRunCompleted_;
    std::uint64_t runSequence_ = 0;
    SignalPanel* signalPanel_ = nullptr;

    QButtonGroup* pages_ = nullptr;
    QTabWidget* passbandTabs_=nullptr;
    QStackedWidget* workspaces_ = nullptr;
    QWidget* sidebar_ = nullptr;
    QWidget* labCharts_ = nullptr;
    QStackedWidget* labViews_ = nullptr;
    CourseSymbols *labSymbols_=nullptr,*berSymbols_=nullptr;
    QLabel* engine_ = nullptr;
    QLabel* status_ = nullptr;
    QLineEdit* id_ = nullptr;
    QComboBox *source_=nullptr,*firPath_=nullptr;
    QLineEdit *message_=nullptr,*delivery_=nullptr,*recording_=nullptr;
    QWidget* messageBar_=nullptr;
    QPushButton* exportWave_=nullptr;
    QFutureWatcher<QString> recordingWatcher_;
    FirInspector* firInspector_=nullptr;
    QComboBox* modulation_ = nullptr;
    QComboBox* rate_ = nullptr;
    QComboBox* order_ = nullptr;
    QComboBox* method_ = nullptr;
    QComboBox* backend_ = nullptr;
    QDoubleSpinBox* bandwidth_ = nullptr;
    QDoubleSpinBox* ebN0_ = nullptr;
    QSpinBox* seed_ = nullptr;
    QCheckBox* noise_ = nullptr;
    QCheckBox* windowTarget_ = nullptr;
    QPushButton* channelButton_ = nullptr;
    QPushButton* runButton_ = nullptr;
    QLabel* note_ = nullptr;
    QLabel* subtitle_ = nullptr;
    QLabel* txMetric_ = nullptr;
    QLabel* rxMetric_ = nullptr;
    QLabel* errorMetric_ = nullptr;
    QLabel* lengthMetric_ = nullptr;
    QLabel* txBits_ = nullptr;
    QLabel* rxBits_ = nullptr;
    Plot* wave_ = nullptr;
    Plot* spectrum_ = nullptr;
    Plot* impulse_ = nullptr;
    Plot* response_ = nullptr;
    Plot* constellation_ = nullptr;
    Plot* eye_ = nullptr;
    QComboBox* eyeStage_ = nullptr;
    QComboBox* eyeAxis_ = nullptr;
    QCheckBox* randomEye_ = nullptr;
    QLabel* eyeStats_ = nullptr;
    psk::EyeWindow courseEye_;
    std::uint64_t eyeRound_ = 0;
    Plot* tracking_ = nullptr;
    QWidget* spectrumStudyView_ = nullptr;
    QComboBox* spectrumModel_ = nullptr;
    QLabel* spectrumExplanation_ = nullptr;
    Plot* spectrumStudyPlot_ = nullptr;
    QCheckBox* acquisitionView_ = nullptr;
    QLabel* syncStatus_ = nullptr;

    QComboBox* sweepBits_ = nullptr;
    QCheckBox* allRates_ = nullptr;
    QPushButton* sweepButton_ = nullptr;
    QWidget* berSurface_ = nullptr;
    QSurface3DSeries* berSurfaceSeries_ = nullptr;
    QLabel* sweepNote_ = nullptr;
    Plot* berPlot_ = nullptr;
    QTableWidget* berTable_ = nullptr;

    QLineEdit* inputFile_ = nullptr;
    QLineEdit* outputFile_ = nullptr;
    QComboBox* physicalLink_ = nullptr;
    QComboBox* codec_ = nullptr;
    QComboBox* videoHeight_ = nullptr;
    QComboBox* videoFps_ = nullptr;
    QDoubleSpinBox* videoSeconds_ = nullptr;
    QDoubleSpinBox* packetSnr_ = nullptr;
    QDoubleSpinBox* packetEcho_ = nullptr;
    RadioControls* packetRadio_ = nullptr;
    QCheckBox* fec_ = nullptr;
    QPushButton* transferButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    QLabel* transferStatus_ = nullptr;
    QLabel* airStatus_ = nullptr;
    QLabel* medium_ = nullptr;
    QComboBox* fileRate_ = nullptr;
    QTableWidget* report_ = nullptr;
    QStackedWidget* previews_ = nullptr;
    QLabel* preview_ = nullptr;
    QPlainTextEdit* textPreview_=nullptr;
    PdfPreview* pdfPreview_ = nullptr;
    QPushButton* openReceivedFolder_ = nullptr;
    QPushButton* play_ = nullptr;
    QMediaPlayer* player_ = nullptr;
    QWidget* mediaPlaybackControls_ = nullptr;
    QSlider* mediaTimeline_ = nullptr;
    QLabel* mediaTime_ = nullptr;
    LivePage* livePage_ = nullptr;
};
