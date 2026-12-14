#include "application.h"
#include "thememanager.h" // For ThemeManager::applyDarkTheme
#include "component/componentmanager.h" // For ComponentManager
#include "controller/platform_controller.h"
#include <QStyleFactory>  // For QStyleFactory
#include <QFile>
#include <QTextStream>
#include <QMutex>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>
#include <QWidget>
#include "config.h"
#include "util/util.h"
#include <iostream>

namespace nucare {

void customLogHandler(QtMsgType type, const QMessageLogContext &context, const QString &msg)
{
    QTextStream cerrStream((type == QtMsgType::QtDebugMsg || type == QtMsgType::QtInfoMsg) ? stdout : stderr);
    cerrStream << msg << Qt::endl;

    // Log to file
    static QMutex mutex; // Called from several threads
    QMutexLocker  locker(&mutex);

    const QString logPath = "/root/ndt.log";
    rotateLogFile(logPath, MAX_APP_LOG_SIZE);
    QFile logFile(logPath);
    if (logFile.open(QIODevice::WriteOnly | QIODevice::Append)) {
        QTextStream logStream(&logFile);
        logStream << msg << Qt::endl;
        logFile.close();
    }
}

// Application* Application::m_instance = nullptr; // No longer needed

Application* Application::instance()
{
    // QApplication itself is a singleton. We cast its instance.
    return static_cast<Application*>(QApplication::instance());
}

Application::Application(int &argc, char **argv)
    : QApplication(argc, argv)
{
    // QApplication constructor handles singleton logic.
    // No need to manage m_instance here.
}

Application::~Application()
{
    // No m_instance to manage.
}

void Application::initialize()
{
    QApplication::setStyle(QStyleFactory::create("Fusion"));
    qInstallMessageHandler(customLogHandler);

    setApplicationVersion(APP_VERSION_STRING);

    // Initialize all components via ComponentManager, passing 'this' as the parent
    ComponentManager::instance().initializeComponents(this);

    // Apply the theme after ThemeManager is initialized
    ThemeManager* tm = ComponentManager::instance().themeManager();
    if (tm) {
        tm->applyDarkTheme(this); // 'this' is the QApplication instance
    } else {
        nucare::logE() << "Application::initialize: ThemeManager instance is null after component initialization!";
    }

    ComponentManager::instance().initializeNavigationComponent();

    // The boot logo is drawn in a loop until it is stopped. One frame may still be on its way: end it too,
    // then repaint what the logo covered.
    auto repaint = [](const QString&) {
        for (auto widget : QApplication::topLevelWidgets()) widget->update();
    };
    handleFuture<QString>(ComponentManager::instance().platformController()->executeShellCommandAsync(
                              "/etc/init.d/S03splash stop; killall -9 gst-launch-1.0; true"),
                          repaint, this, repaint);

    startScreenStream();
}

void Application::startScreenStream()
{
    const QString script = QStandardPaths::locate(QStandardPaths::AppDataLocation, "fb_stream_poc.py");
    if (script.isEmpty()) {
        logW() << "fb_stream_poc.py is not installed, live screen is off";
        return;
    }

    auto process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    m_screenStream = process;
    connect(process, &QProcess::readyRead, this, &Application::readScreenStream);
    connect(process, &QProcess::started, this, [this]() {
        m_spectrumWanted = false;
        sendMeasurementState();
        writeScreenStream("calibration " + m_calibration);
    });

    // --exit-with-parent: the script also ends if the app is killed or crashes
    const QString dbPath = ComponentManager::instance().dataDir() + "/NDT.db";
    auto start = [process, script, dbPath]() { process->start("python3", {script, "--exit-with-parent", "--db", dbPath}); };
    connect(process, &QProcess::stateChanged, process, [process, start](QProcess::ProcessState state) {
        if (state == QProcess::NotRunning) {
            logW() << "[ScreenStream] stopped, restart in 10 seconds";
            QTimer::singleShot(10000, process, start);
        }
    });
    start();
}

void Application::readScreenStream()
{
    while (m_screenStream->canReadLine()) {
        const QString line = QString::fromUtf8(m_screenStream->readLine()).trimmed();
        logI() << "[ScreenStream]" << line;
        if (line == "@start") {
            emit measurementStartRequested();
        } else if (line == "@stop") {
            emit measurementStopRequested();
        } else if (line.startsWith("@spectrum ")) {
            m_spectrumWanted = line.endsWith(" on");
        }
    }
}

void Application::setMeasurementState(const QString& state)
{
    m_measurementState = state;
    sendMeasurementState();
}

void Application::sendMeasurementState()
{
    writeScreenStream("state " + m_measurementState.toUtf8());
}

void Application::sendSpectrum(const QByteArray& json)
{
    writeScreenStream("spectrum " + json);
}

void Application::setCalibration(const QByteArray& json)
{
    if (json == m_calibration) return;
    m_calibration = json;
    writeScreenStream("calibration " + m_calibration);
}

void Application::writeScreenStream(const QByteArray& line)
{
    if (m_screenStream && m_screenStream->state() == QProcess::Running) m_screenStream->write(line + '\n');
}

} // namespace nucare
