#ifndef NUCARE_APPLICATION_H
#define NUCARE_APPLICATION_H

#include <QApplication>

class QProcess;

namespace nucare {

class Application : public QApplication
{
    Q_OBJECT
public:
    Application(int &argc, char **argv); // Public constructor
    ~Application();

    static Application* instance();
    void initialize();

public slots:
    // Shown on the live screen page: "Idle", "Measuring"...
    void setMeasurementState(const QString& state);
    // Live spectrum (JSON) for the page, only needed while isSpectrumWanted()
    void sendSpectrum(const QByteArray& json);
    // Energy calibration in use: [a, b, c]. The detector gives it at run time, so it is not the one in the database
    void setCalibration(const QByteArray& json);

public:
    bool isSpectrumWanted() const { return m_spectrumWanted; }

signals:
    // Start / Stop button of the live screen page
    void measurementStartRequested();
    void measurementStopRequested();

private:
    // Run fb_stream_poc.py (live screen on http://dexofile.local) as long as the app runs
    void startScreenStream();
    void readScreenStream();
    void sendMeasurementState();
    void writeScreenStream(const QByteArray& line);

    QProcess* m_screenStream = nullptr;
    QString   m_measurementState = "Idle";
    QByteArray m_calibration = "null";
    bool      m_spectrumWanted = false;

    // No longer need m_instance here, QApplication handles its own singleton nature.
    Application(const Application&) = delete; // Keep copy constructor deleted
    Application& operator=(const Application&) = delete; // Keep assignment operator deleted
};

} // namespace nucare

#endif // NUCARE_APPLICATION_H
