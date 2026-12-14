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

signals:
    // Start / Stop button of the live screen page
    void measurementStartRequested();
    void measurementStopRequested();

private:
    // Run fb_stream_poc.py (live screen on http://dexofile.local) as long as the app runs
    void startScreenStream();
    void readScreenStream();
    void sendMeasurementState();

    QProcess* m_screenStream = nullptr;
    QString   m_measurementState = "Idle";

    // No longer need m_instance here, QApplication handles its own singleton nature.
    Application(const Application&) = delete; // Keep copy constructor deleted
    Application& operator=(const Application&) = delete; // Keep assignment operator deleted
};

} // namespace nucare

#endif // NUCARE_APPLICATION_H
