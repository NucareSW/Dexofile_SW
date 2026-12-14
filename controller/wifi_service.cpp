#include "wifi_service.h"
#include "componentmanager.h"
#include "platform_controller.h"
#include "util/util.h"

#include <QRegularExpression>
#include <algorithm>
#include <wpa_ctrl.h>

namespace {
constexpr const char* CTRL_PATH          = "/var/run/wpa_supplicant/wlan0";
constexpr int         REPLY_SIZE         = 4096;    // Longest reply of wpa_supplicant
constexpr int         RETRY_MS           = 3000;
constexpr int         SCAN_TIMEOUT_MS    = 10000;
constexpr int         CONNECT_TIMEOUT_MS = 30000;
constexpr int         IP_POLL_MS         = 1000;
constexpr int         IP_POLL_COUNT      = 20;

// The address of the previous network is not valid any more: release it, then ask for a new one.
// udhcpc does it by signals: USR2 = release, USR1 = renew. It is started if it does not run.
constexpr const char* RENEW_IP_CMD = R"(pid=
for p in $(pidof udhcpc); do grep -q wlan0 /proc/$p/cmdline && pid="$pid $p"; done
[ -n "$pid" ] && kill -USR2 $pid && sleep 1
ifconfig wlan0 0.0.0.0
if [ -n "$pid" ]; then kill -USR1 $pid; else udhcpc -i wlan0 >/dev/null 2>&1 & fi)";

// wpa_supplicant prints an SSID with escapes: \xNN for non ASCII bytes, \\, \", \n ...
QByteArray unescapeSsid(const QByteArray& text)
{
    QByteArray out;
    for (int i = 0; i < text.size(); i++) {
        if (text[i] != '\\' || i + 1 >= text.size()) {
            out += text[i];
            continue;
        }
        const char c = text[++i];
        switch (c) {
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'e': out += '\033'; break;
        case 'x':
            out += QByteArray::fromHex(text.mid(i + 1, 2));
            i += 2;
            break;
        default: out += c;
        }
    }
    return out;
}

// Value of "key=value" in a STATUS reply
QByteArray statusValue(const QByteArray& status, const QByteArray& key)
{
    for (const auto& line : status.split('\n')) {
        if (line.startsWith(key + '=')) return line.mid(key.size() + 1);
    }
    return QByteArray();
}

WifiNetwork::Security securityOf(const QByteArray& flags)
{
    if (flags.contains("PSK")) return WifiNetwork::Psk;
    for (auto name : {"WPA", "RSN", "SAE", "EAP", "OWE", "WEP"}) {
        if (flags.contains(name)) return WifiNetwork::Unsupported;
    }
    return WifiNetwork::Open;
}

int eventNetworkId(const QByteArray& event)
{
    static const QRegularExpression re("\\bid=(\\d+)");
    auto match = re.match(QString::fromLatin1(event));
    return match.hasMatch() ? match.captured(1).toInt() : -1;
}
}  // namespace

WiFiService::WiFiService(QObject *parent, const QString& tag)
    : QObject(parent), Component(tag),
      m_retryTimer(new QTimer(this)), m_scanTimer(new QTimer(this)), m_connectTimer(new QTimer(this))
{
    m_retryTimer->setInterval(RETRY_MS);
    connect(m_retryTimer, &QTimer::timeout, this, [this]() {
        if (initWpaSupplicant()) m_retryTimer->stop();
    });

    // No scan event in time: show what wpa_supplicant knows
    m_scanTimer->setSingleShot(true);
    connect(m_scanTimer, &QTimer::timeout, this, &WiFiService::readScanResults);

    connect(m_connectTimer, &QTimer::timeout, this, [this]() {
        if (m_step == GettingIp) {
            pollIp();
        } else if (m_step == Associating) {
            abortConnect(Failed, m_notFound ? tr("Network not found") : tr("No response from the network"));
        }
    });

    if (!initWpaSupplicant()) {
        logE() << "Failed to initialize wpa_supplicant connection, will retry every 3 seconds";
        m_retryTimer->start();
    }
}

WiFiService::~WiFiService()
{
    cleanupWpaSupplicant();
}

bool WiFiService::isValidPassword(const QString& password)
{
    static const QRegularExpression text("\\A[\\x20-\\x7e]{8,63}\\z");
    static const QRegularExpression key("\\A[0-9a-fA-F]{64}\\z");
    return text.match(password).hasMatch() || key.match(password).hasMatch();
}

// ---------------------------------------------------------------- wpa_supplicant

bool WiFiService::initWpaSupplicant()
{
    cleanupWpaSupplicant();

    m_ctrl    = wpa_ctrl_open(CTRL_PATH);
    m_monitor = m_ctrl ? wpa_ctrl_open(CTRL_PATH) : nullptr;
    if (!m_monitor || wpa_ctrl_attach(m_monitor) != 0) {
        cleanupWpaSupplicant();
        return false;
    }

    m_notifier = new DualSocketNotifier(wpa_ctrl_get_fd(m_monitor), this);
    connect(m_notifier, &DualSocketNotifier::newData, this, &WiFiService::readEvents);
    connect(m_notifier, &DualSocketNotifier::disconnect, this, &WiFiService::onConnectionLost, Qt::QueuedConnection);

    logI() << "Connected to wpa_supplicant";
    refreshStatus();
    return true;
}

void WiFiService::cleanupWpaSupplicant()
{
    delete m_notifier;
    m_notifier = nullptr;

    if (m_monitor) {
        wpa_ctrl_detach(m_monitor);
        wpa_ctrl_close(m_monitor);
        m_monitor = nullptr;
    }
    if (m_ctrl) {
        wpa_ctrl_close(m_ctrl);
        m_ctrl = nullptr;
    }
}

void WiFiService::onConnectionLost()
{
    if (m_retryTimer->isActive()) return;

    logE() << "Lost the connection to wpa_supplicant";
    cleanupWpaSupplicant();
    m_retryTimer->start();

    if (isScanning()) {
        m_scanTimer->stop();
        emit scanError(tr("WiFi is not ready"));
    }
    if (isConnecting()) finishConnect(Failed, tr("WiFi is not ready"));
    refreshStatus();
}

QByteArray WiFiService::request(const QByteArray& command)
{
    if (!m_ctrl) return QByteArray();

    char   reply[REPLY_SIZE + 1];
    size_t len = REPLY_SIZE;
    if (wpa_ctrl_request(m_ctrl, command.constData(), command.size(), reply, &len, nullptr) != 0) {
        QMetaObject::invokeMethod(this, &WiFiService::onConnectionLost, Qt::QueuedConnection);
        return QByteArray();
    }
    QByteArray ret(reply, int(len));
    if (ret.endsWith('\n')) ret.chop(1);
    return ret;
}

void WiFiService::readEvents()
{
    while (m_monitor && wpa_ctrl_pending(m_monitor) > 0) {
        char   buf[REPLY_SIZE];
        size_t len = sizeof(buf);
        if (wpa_ctrl_recv(m_monitor, buf, &len) != 0) {
            QMetaObject::invokeMethod(this, &WiFiService::onConnectionLost, Qt::QueuedConnection);
            return;
        }
        handleEvent(QByteArray(buf, int(len)));
    }
}

void WiFiService::handleEvent(const QByteArray& event)
{
    if (event.contains(WPA_EVENT_SCAN_RESULTS)) {
        if (isScanning()) readScanResults();
    } else if (event.contains(WPA_EVENT_SCAN_FAILED)) {
        if (isScanning()) {
            m_scanTimer->stop();
            emit scanError(tr("Scan failed"));
        }
    } else if (event.contains(WPA_EVENT_CONNECTED)) {
        refreshStatus();
        if (m_step == Associating && eventNetworkId(event) == m_targetId) onAssociated();
    } else if (event.contains(WPA_EVENT_DISCONNECTED)) {
        refreshStatus();
    } else if (event.contains(WPA_EVENT_TEMP_DISABLED)) {
        if (m_step == Associating && eventNetworkId(event) == m_targetId && event.contains("reason=WRONG_KEY")) {
            abortConnect(WrongPassword, tr("Wrong password"));
        }
    } else if (event.contains(WPA_EVENT_NETWORK_NOT_FOUND)) {
        m_notFound = true;
    } else if (event.contains(WPA_EVENT_TERMINATING)) {
        QMetaObject::invokeMethod(this, &WiFiService::onConnectionLost, Qt::QueuedConnection);
    }
}

void WiFiService::refreshStatus()
{
    const auto status       = request("STATUS");
    const bool wasConnected = m_isConnected;
    const auto id           = statusValue(status, "id");

    m_isConnected = statusValue(status, "wpa_state") == "COMPLETED";
    m_currentId   = id.isEmpty() ? -1 : id.toInt();
    m_currentSsid = m_isConnected ? unescapeSsid(statusValue(status, "ssid")) : QByteArray();
    m_currentIp   = m_isConnected ? QString::fromLatin1(statusValue(status, "ip_address")) : QString();

    if (m_isConnected != wasConnected) {
        logI() << "WiFi" << (m_isConnected ? " connected" : " disconnected");
        if (m_isConnected) emit connected(true);
        else emit disconnected();
    }
    emit statusChanged();
}

QVector<WiFiService::SavedNetwork> WiFiService::savedNetworks()
{
    QVector<SavedNetwork> ret;
    for (const auto& line : request("LIST_NETWORKS").split('\n')) {  // network id / ssid / bssid / flags
        const auto fields = line.split('\t');
        bool       ok     = false;
        const int  id     = fields[0].toInt(&ok);
        if (ok && fields.size() >= 3) {
            ret.append({id, unescapeSsid(fields[1]), !(fields.size() > 3 && fields[3].contains("[DISABLED]"))});
        }
    }
    return ret;
}

// ---------------------------------------------------------------- Scan

void WiFiService::scanNetworks()
{
    if (isScanning()) return;
    if (isConnecting()) {
        emit scanError(tr("Connecting, please wait"));
        return;
    }

    // wpa_supplicant may have been restarted since the last command
    if (!request("PING").startsWith("PONG") && !initWpaSupplicant()) {
        emit scanError(tr("WiFi is not ready"));
        return;
    }

    const auto reply = request("SCAN");
    if (!reply.startsWith("OK") && !reply.startsWith("FAIL-BUSY")) {  // BUSY: a scan is already running, wait for it
        emit scanError(tr("Scan failed"));
        return;
    }
    m_scanTimer->start(SCAN_TIMEOUT_MS);
}

void WiFiService::readScanResults()
{
    m_scanTimer->stop();
    refreshStatus();

    const auto           saved = savedNetworks();
    QVector<WifiNetwork> networks;
    for (const auto& line : request("SCAN_RESULTS").split('\n')) {  // bssid / frequency / signal level / flags / ssid
        const auto fields = line.split('\t');
        if (fields.size() < 5) continue;

        WifiNetwork network;
        network.ssid     = unescapeSsid(fields[4]);
        network.signal   = fields[2].toInt();
        network.security = securityOf(fields[3]);
        if (network.ssid.isEmpty() || network.ssid.count('\0') == network.ssid.size()) continue;  // Hidden network

        // One network can have many access points: keep the strongest one
        auto same = std::find_if(networks.begin(), networks.end(), [&](const WifiNetwork& n) {
            return n.ssid == network.ssid;
        });
        if (same != networks.end()) {
            if (network.signal > same->signal) {
                same->signal   = network.signal;
                same->security = network.security;
            }
            continue;
        }

        network.connected = m_isConnected && network.ssid == m_currentSsid;
        network.saved     = std::any_of(saved.begin(), saved.end(), [&](const SavedNetwork& n) {
            return n.ssid == network.ssid;
        });
        networks.append(network);
    }

    std::stable_sort(networks.begin(), networks.end(), [](const WifiNetwork& a, const WifiNetwork& b) {
        return a.connected != b.connected ? a.connected : a.signal > b.signal;
    });

    logI() << "WiFi scan: " << networks.size() << " networks";
    emit scanFinished(networks);
}

// ---------------------------------------------------------------- Connect

void WiFiService::connectToNetwork(const WifiNetwork& network, const QString& password)
{
    if (isConnecting()) return;
    m_scanTimer->stop();
    refreshStatus();

    m_savedBefore = savedNetworks();
    m_previousId  = m_currentId;
    m_targetSsid  = network.ssid;
    m_targetId    = -1;
    m_targetIsNew = false;
    m_notFound    = false;
    m_step        = Associating;

    if (password.isEmpty()) {
        for (const auto& saved : m_savedBefore) {
            if (saved.ssid == network.ssid) m_targetId = saved.id;
        }
        if (m_targetId >= 0 && m_targetId == m_currentId && m_isConnected) {
            finishConnect(Success, tr("Already connected"));
            return;
        }
    }

    // A new password never changes the saved network: a new one is added, and it replaces the old one when it works
    if (m_targetId < 0) {
        bool      ok = false;
        const int id = request("ADD_NETWORK").toInt(&ok);
        if (!ok) {
            finishConnect(Failed, tr("Can not add the network"));
            return;
        }
        m_targetId    = id;
        m_targetIsNew = true;

        const bool isKey = password.size() == 64;
        const auto set   = "SET_NETWORK " + QByteArray::number(id);
        // The SSID is sent in hex, so no character needs an escape
        ok = requestOk(set + " ssid " + network.ssid.toHex());
        if (password.isEmpty()) {
            ok = ok && requestOk(set + " key_mgmt NONE");
        } else {
            ok = ok && requestOk(set + " psk " + (isKey ? password.toLatin1() : '"' + password.toLatin1() + '"'));
        }
        if (!ok) {
            abortConnect(Failed, tr("Can not set the network"));
            return;
        }
    }

    logI() << "Connecting to WiFi " << network.name();
    if (!requestOk("SELECT_NETWORK " + QByteArray::number(m_targetId))) {
        abortConnect(Failed, tr("Can not select the network"));
        return;
    }
    m_connectTimer->start(CONNECT_TIMEOUT_MS);
}

void WiFiService::onAssociated()
{
    // The password works, so the network can be saved
    for (const auto& saved : m_savedBefore) {
        if (m_targetIsNew && saved.ssid == m_targetSsid) request("REMOVE_NETWORK " + QByteArray::number(saved.id));
    }
    if (!requestOk("SAVE_CONFIG")) logE() << "Can not save the WiFi network";

    m_step    = GettingIp;
    m_ipPolls = 0;
    m_connectTimer->stop();

    auto startPolling = [this](const QString&) {
        if (m_step == GettingIp) m_connectTimer->start(IP_POLL_MS);
    };
    nucare::handleFuture<QString>(
        ComponentManager::instance().platformController()->executeShellCommandAsync(RENEW_IP_CMD), startPolling, this,
        startPolling);
}

void WiFiService::pollIp()
{
    refreshStatus();
    if (!m_currentIp.isEmpty()) {
        finishConnect(Success, tr("Connected"));
    } else if (++m_ipPolls >= IP_POLL_COUNT) {
        finishConnect(Failed, tr("Connected, but no IP address"));
    }
}

void WiFiService::abortConnect(Result result, const QString& message)
{
    // Back to the state before the connection. Nothing was saved to the file.
    if (m_targetIsNew) request("REMOVE_NETWORK " + QByteArray::number(m_targetId));

    if (m_previousId >= 0) {
        request("SELECT_NETWORK " + QByteArray::number(m_previousId));
    } else if (!m_targetIsNew) {
        request("DISABLE_NETWORK " + QByteArray::number(m_targetId));
    }
    // SELECT_NETWORK disabled all the others
    for (const auto& saved : m_savedBefore) {
        if (saved.enabled && saved.id != m_previousId) request("ENABLE_NETWORK " + QByteArray::number(saved.id));
    }
    finishConnect(result, message);
}

void WiFiService::finishConnect(Result result, const QString& message)
{
    m_connectTimer->stop();
    m_step = Idle;
    m_savedBefore.clear();
    logI() << "WiFi connection to " << QString::fromUtf8(m_targetSsid) << ": " << message;
    refreshStatus();
    emit connectFinished(result, message);
}
