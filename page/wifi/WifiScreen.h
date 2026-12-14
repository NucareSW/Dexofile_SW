#ifndef WIFISCREEN_H
#define WIFISCREEN_H

#include "base/basescreen.h"
#include "config.h"
#include "controller/wifi_service.h"

#include <QSet>

class BaseList;
class QLabel;
class WifiListModel;

/** Scans WiFi networks and connects to the selected one, the password is asked if it is not known. */
class WifiScreen : public BaseScreen
{
    Q_OBJECT

public:
    explicit WifiScreen(QWidget* parent = nullptr, const QString& tag = tag::WIFI_TAG);

    void onCreate(navigation::NavigationArgs* args) override;
    void reloadLocal() override {}

private:
    void scan();
    void openSelected();
    void askPassword(const WifiNetwork& network);
    void connectTo(const WifiNetwork& network, const QString& password = QString());

    void onConnectFinished(WiFiService::Result result, const QString& message);
    void refreshStatus();
    void showMessage(const QString& message, bool isError = false);

    WiFiService*     m_wifi;
    WifiListModel*   m_model;
    BaseList*        m_list;
    QLabel*          m_statusLabel;     // Current network and IP
    QLabel*          m_messageLabel;    // What is going on
    QByteArray       m_connectingSsid;
    QSet<QByteArray> m_wrongPasswords;  // Saved networks whose password does not work any more
};

#endif // WIFISCREEN_H
