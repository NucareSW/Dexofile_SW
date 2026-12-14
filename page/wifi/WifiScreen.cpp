#include "WifiScreen.h"
#include "component/componentmanager.h"
#include "widget/PasswordDialog.h"
#include "widget/baselist.h"
#include "widget/basemodel.h"

#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QVBoxLayout>

namespace {
QPixmap signalIcon(int dbm)
{
    const int bars = dbm >= -55 ? 4 : dbm >= -67 ? 3 : dbm >= -78 ? 2 : 1;
    QPixmap   icon(15, 12);
    icon.fill(Qt::transparent);
    QPainter painter(&icon);
    for (int i = 0; i < 4; i++) {
        painter.fillRect(i * 4, 9 - i * 3, 3, 3 + i * 3, i < bars ? QColor(0xffffff) : QColor(0x606060));
    }
    return icon;
}
}  // namespace

// Columns: signal, name, state
class WifiListModel : public BaseModel<WifiNetwork>
{
public:
    using BaseModel<WifiNetwork>::BaseModel;

    int columnCount(const QModelIndex& = QModelIndex()) const override { return 3; }

    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || index.row() >= rowCount()) return QVariant();
        const auto& network = mData->at(index.row());

        if (index.column() == 0 && role == Qt::DecorationRole) return signalIcon(network.signal);
        if (index.column() == 1 && role == Qt::DisplayRole) return network.name();
        if (index.column() == 2 && role == Qt::TextAlignmentRole) return int(Qt::AlignRight | Qt::AlignVCenter);
        if (index.column() == 2 && role == Qt::DisplayRole) {
            return network.connected                                ? tr("Connected")
                   : network.saved                                  ? tr("Saved")
                   : network.security == WifiNetwork::Open          ? tr("Open")
                   : network.security == WifiNetwork::Unsupported   ? tr("N/A")
                                                                    : QString();
        }
        return QVariant();
    }
};

navigation::NavigationEntry* navigation::toWifi(BaseView* parent, const QString& tag)
{
    auto widget = dynamic_cast<QWidget*>(parent);
    auto entry  = new NavigationEntry(CHILD_IN_WINDOW, new WifiScreen(widget, tag), nullptr, widget->parent());
    parent->getNavigation()->enter(entry);
    return entry;
}

WifiScreen::WifiScreen(QWidget* parent, const QString& tag)
    : BaseScreen(tag, parent), m_wifi(ComponentManager::instance().wifiService()), m_model(new WifiListModel(this)),
      m_list(new BaseList(this)), m_statusLabel(new QLabel(this)), m_messageLabel(new QLabel(this))
{
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    for (auto label : {m_statusLabel, m_messageLabel}) {
        label->setTextFormat(Qt::PlainText);
        label->setContentsMargins(6, 3, 6, 3);
        label->setWordWrap(true);
        // A long name must not make the screen wider
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        layout->addWidget(label);
    }
    m_statusLabel->setStyleSheet("background-color: #000028;");
    layout->addWidget(m_list, 1);

    m_list->setModel(m_model);
    m_list->setShowGrid(false);
    m_list->setAutoSelect(true);
    auto header = m_list->horizontalHeader();
    header->setMinimumSectionSize(15);
    header->setSectionResizeMode(0, QHeaderView::Fixed);
    header->setSectionResizeMode(1, QHeaderView::Stretch);
    header->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    header->resizeSection(0, 26);

    setCenterAction(new ViewAction("UP", [this]() { m_list->moveUp(); return true; }));
    setLongCenterAction(new ViewAction("OK", [this]() { openSelected(); return true; }));
    setRightAction(new ViewAction("Down", [this]() { m_list->moveDown(); return true; }));
    setLongRightAction(new ViewAction("Scan", [this]() { scan(); return true; }));

    connect(m_wifi, &WiFiService::statusChanged, this, &WifiScreen::refreshStatus);
    connect(m_wifi, &WiFiService::connectFinished, this, &WifiScreen::onConnectFinished);
    connect(m_wifi, &WiFiService::scanError, this, [this](const QString& error) { showMessage(error, true); });
    connect(m_wifi, &WiFiService::scanFinished, this, [this](const QVector<WifiNetwork>& networks) {
        // Keep the selection on the same network
        const int  row      = m_list->getSelectedIndex();
        const auto selected = row >= 0 ? m_model->rawData(row).ssid : QByteArray();
        m_model->setData(std::make_shared<QVector<WifiNetwork>>(networks));
        int select = 0;
        for (int i = 0; i < networks.size(); i++) {
            if (networks[i].ssid == selected) select = i;
        }
        if (!networks.isEmpty()) m_list->selectRow(select);
        showMessage(networks.isEmpty() ? tr("No network found") : tr("%1 networks").arg(networks.size()));
    });
}

void WifiScreen::onCreate(navigation::NavigationArgs* args)
{
    BaseScreen::onCreate(args);
    refreshStatus();
    if (m_wifi->isConnecting()) {
        showMessage(tr("Connecting..."));
    } else {
        scan();
    }
}

void WifiScreen::scan()
{
    if (m_wifi->isConnecting()) return;
    showMessage(tr("Scanning..."));
    m_wifi->scanNetworks();
}

void WifiScreen::openSelected()
{
    const int row = m_list->getSelectedIndex();
    if (row < 0 || row >= m_model->rowCount() || m_wifi->isConnecting()) return;

    const auto network = m_model->rawData(row);
    if (network.saved && !m_wrongPasswords.contains(network.ssid)) {
        connectTo(network);
    } else if (network.security == WifiNetwork::Unsupported) {
        showMessage(tr("This security type is not supported"), true);
    } else if (network.security == WifiNetwork::Open) {
        connectTo(network);
    } else {
        askPassword(network);
    }
}

void WifiScreen::askPassword(const WifiNetwork& network)
{
    auto dlg = new PasswordDialog(network.name(), [](const QString& password) {
        return WiFiService::isValidPassword(password) ? QString() : tr("8 to 63 characters");
    }, this);
    connect(dlg, &QDialog::accepted, this, [this, dlg, network]() { connectTo(network, dlg->password()); });
    getNavigation()->enter(new navigation::NavigationEntry(navigation::DIALOG, dlg, nullptr, this));
}

void WifiScreen::connectTo(const WifiNetwork& network, const QString& password)
{
    m_connectingSsid = network.ssid;
    showMessage(tr("Connecting to %1...").arg(network.name()));
    m_wifi->connectToNetwork(network, password);
}

void WifiScreen::onConnectFinished(WiFiService::Result result, const QString& message)
{
    if (result == WiFiService::WrongPassword) {
        m_wrongPasswords.insert(m_connectingSsid);
    } else if (result == WiFiService::Success) {
        m_wrongPasswords.remove(m_connectingSsid);
        scan();     // Update the list
    }
    showMessage(message, result != WiFiService::Success);
}

void WifiScreen::refreshStatus()
{
    if (!m_wifi->isConnected()) {
        m_statusLabel->setText(tr("Not connected"));
        return;
    }
    const auto ip = m_wifi->currentIp();
    m_statusLabel->setText(m_wifi->currentSsid() + '\n' + (ip.isEmpty() ? tr("No IP address") : ip));
}

void WifiScreen::showMessage(const QString& message, bool isError)
{
    m_messageLabel->setStyleSheet(isError ? "color: #ff6060;" : "color: #b0b0b0;");
    m_messageLabel->setText(message);
}
