#ifndef WIFI_SERVICE_H
#define WIFI_SERVICE_H

#include "component.h"
#include "util/dualsocketnotifier.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

struct wpa_ctrl;

struct WifiNetwork {
    enum Security { Open, Psk, Unsupported };   // Unsupported: WEP, Enterprise, WPA3 only

    QByteArray ssid;                // Raw bytes, an SSID can be anything
    int        signal    = -100;    // dBm
    Security   security  = Open;
    bool       saved     = false;   // Its password is already stored on the device
    bool       connected = false;

    QString name() const { return QString::fromUtf8(ssid); }
};

/**
 * Talks to wpa_supplicant (control interface of wlan0).
 * Commands are short local requests, everything slow (scan, association, DHCP) is reported by signals.
 */
class WiFiService : public QObject, public Component
{
    Q_OBJECT

public:
    enum Result { Success, WrongPassword, Failed };
    Q_ENUM(Result)

    explicit WiFiService(QObject *parent = nullptr, const QString& tag = "WiFiService");
    ~WiFiService() override;

    bool    isConnected() const { return m_isConnected; }
    QString currentSsid() const { return QString::fromUtf8(m_currentSsid); }
    QString currentIp() const { return m_currentIp; }
    bool    isScanning() const { return m_scanTimer->isActive(); }
    bool    isConnecting() const { return m_step != Idle; }

    // WPA password: 8-63 printable ASCII characters, or a key of 64 hex digits
    static bool isValidPassword(const QString& password);

public slots:
    void scanNetworks();
    /**
     * Connects to a network and saves it when the connection works. If it does not work, the new network is
     * removed and the previous one is selected again.
     * @param password empty: use the saved password, or no password for an open network
     */
    void connectToNetwork(const WifiNetwork& network, const QString& password = QString());

signals:
    void connected(bool success);
    void disconnected();
    void statusChanged();
    void scanFinished(const QVector<WifiNetwork>& networks);
    void scanError(const QString& error);
    void connectFinished(WiFiService::Result result, const QString& message);

private:
    enum Step { Idle, Associating, GettingIp };
    struct SavedNetwork { int id; QByteArray ssid; bool enabled; };

    bool initWpaSupplicant();
    void cleanupWpaSupplicant();
    void onConnectionLost();
    void readEvents();
    void handleEvent(const QByteArray& event);

    QByteArray request(const QByteArray& command);
    bool       requestOk(const QByteArray& command) { return request(command).startsWith("OK"); }
    void       refreshStatus();

    QVector<SavedNetwork> savedNetworks();
    void                  readScanResults();

    void onAssociated();
    void abortConnect(Result result, const QString& message);
    void finishConnect(Result result, const QString& message);
    void pollIp();

    wpa_ctrl*           m_ctrl    = nullptr;    // Commands
    wpa_ctrl*           m_monitor = nullptr;    // Events
    DualSocketNotifier* m_notifier = nullptr;
    QTimer*             m_retryTimer;
    QTimer*             m_scanTimer;            // Active while scanning
    QTimer*             m_connectTimer;         // Association timeout, then IP polling

    bool       m_isConnected = false;
    int        m_currentId   = -1;
    QByteArray m_currentSsid;
    QString    m_currentIp;

    // Connection in progress
    Step                  m_step = Idle;
    int                   m_targetId = -1;
    bool                  m_targetIsNew = false;
    bool                  m_notFound = false;
    int                   m_previousId = -1;
    int                   m_ipPolls = 0;
    QByteArray            m_targetSsid;
    QVector<SavedNetwork> m_savedBefore;
};

Q_DECLARE_METATYPE(WifiNetwork)

#endif // WIFI_SERVICE_H
