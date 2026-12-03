/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLayoutItem>
#include <QLineEdit>
#include <QMainWindow>
#include <QPalette>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>
#include <QtCore/qmetatype.h>
#include <QtCore/qtmochelpers.h>
#include <QtCore/qxptype_traits.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>

module bsdbluez.applet.qt;

namespace bsdbluez::applet {

  DeviceRowWidget::DeviceRowWidget(const DeviceSnapshot& device, QWidget* parent)
      : QFrame(parent), m_adapterPath(QString::fromStdString(device.adapterPath)),
        m_devicePath(QString::fromStdString(device.path)) {
    setFrameShape(QFrame::StyledPanel);
    setObjectName(QString::fromUtf8("DeviceRowWidget"));

    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(10, 8, 10, 8);
    row->setSpacing(10);

    auto* iconLabel = new QLabel(this);
    iconLabel->setTextFormat(Qt::PlainText);
    const QString themeIconName = QString::fromStdString(iconNameForDevice(device.icon, device.deviceClass));
    QIcon icon = QIcon::fromTheme(themeIconName);
    if (icon.isNull()) {
      icon = buildWindowIcon(device.connected ? TrayVisualState::Connected : TrayVisualState::Ready);
    }
    iconLabel->setPixmap(icon.pixmap(24, 24));
    iconLabel->setFixedSize(28, 28);
    row->addWidget(iconLabel);

    auto* textCol = new QVBoxLayout();
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(2);

    auto* titleLabel = new QLabel(QString::fromStdString(displayNameForDevice(device)), this);
    titleLabel->setTextFormat(Qt::PlainText);
    QFont titleFont = titleLabel->font();
    titleFont.setBold(true);
    titleLabel->setFont(titleFont);
    textCol->addWidget(titleLabel);

    QStringList metaParts;
    if (!device.address.empty()) {
      metaParts.append(QString::fromStdString(sanitizeDisplayText(device.address, 32U)));
    }
    if (device.connected) {
      metaParts.append(QString::fromUtf8("Connected"));
    } else if (device.paired || device.bonded) {
      metaParts.append(QString::fromUtf8("Paired"));
    } else {
      metaParts.append(QString::fromUtf8("New"));
    }
    if (const auto bat = formatBatteryLabel(device.batteryPct); !bat.empty()) {
      metaParts.append(QString::fromUtf8("Battery: ") + QString::fromStdString(bat));
    }
    if (const auto rssi = formatRssiLabel(device.rssi); !rssi.empty()) {
      metaParts.append(QString::fromStdString(rssi));
    }

    auto* metaLabel = new QLabel(metaParts.join(QString::fromUtf8("  ·  ")), this);
    metaLabel->setTextFormat(Qt::PlainText);
    QPalette metaPal = metaLabel->palette();
    metaPal.setColor(QPalette::WindowText, metaLabel->palette().color(QPalette::PlaceholderText));
    metaLabel->setPalette(metaPal);
    textCol->addWidget(metaLabel);

    row->addLayout(textCol, 1);

    m_primaryBtn =
        new QPushButton(device.connected ? QString::fromUtf8("Disconnect") : QString::fromUtf8("Connect"), this);
    connect(m_primaryBtn, &QPushButton::clicked, this, [this, connected = device.connected] {
      const QString devPath = m_devicePath;
      if (connected) {
        Q_EMIT disconnectRequested(devPath);
      } else {
        Q_EMIT connectRequested(devPath);
      }
    });
    row->addWidget(m_primaryBtn);

    m_forgetBtn = new QPushButton(QString::fromUtf8("Forget"), this);
    m_forgetBtn->setToolTip(QString::fromUtf8("Remove device and stored pairing keys"));
    connect(m_forgetBtn, &QPushButton::clicked, this, [this] {
      const QString adPath = m_adapterPath;
      const QString devPath = m_devicePath;
      Q_EMIT forgetRequested(adPath, devPath);
    });
    row->addWidget(m_forgetBtn);
  }

  QString DeviceRowWidget::primaryButtonText() const {
    return m_primaryBtn != nullptr ? m_primaryBtn->text() : QString();
  }

  bool DeviceRowWidget::forgetEnabled() const { return m_forgetBtn != nullptr && m_forgetBtn->isEnabled(); }

  void DeviceRowWidget::clickPrimaryAction() {
    if (m_primaryBtn != nullptr) {
      m_primaryBtn->click();
    }
  }

  void DeviceRowWidget::clickForgetAction() {
    if (m_forgetBtn != nullptr) {
      m_forgetBtn->click();
    }
  }

  PairingDialog::PairingDialog(const PairingPrompt& prompt, QWidget* parent) : QDialog(parent) {
    setWindowTitle(QString::fromUtf8("Bluetooth Pairing Request"));
    setModal(false);
    setMinimumWidth(360);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);

    const QString safeLabel = QString::fromStdString(sanitizeDisplayText(prompt.deviceLabel));
    const QString safePasskey = QString::fromStdString(sanitizeDisplayText(prompt.passkeyText, 32U));
    const QString safeUuid = QString::fromStdString(sanitizeDisplayText(prompt.serviceUuid, 64U));

    QString headline;
    switch (prompt.kind) {
    case PairingKind::Confirmation:
      headline = QString::fromUtf8("Confirm passkey for %1:\n\n%2").arg(safeLabel, safePasskey);
      break;
    case PairingKind::PinCode:
      headline = QString::fromUtf8("Enter PIN code for %1:").arg(safeLabel);
      break;
    case PairingKind::Passkey:
      headline = QString::fromUtf8("Enter 6-digit passkey for %1:").arg(safeLabel);
      break;
    case PairingKind::DisplayPinCode:
      m_displayOnly = true;
      headline = QString::fromUtf8("Enter this PIN code on %1:\n\n%2").arg(safeLabel, safePasskey);
      break;
    case PairingKind::DisplayPasskey:
      m_displayOnly = true;
      headline = QString::fromUtf8("Enter this passkey on %1:\n\n%2 (%3 entered)")
                     .arg(safeLabel, safePasskey)
                     .arg(prompt.entered);
      break;
    case PairingKind::Authorization:
      headline = QString::fromUtf8("Allow incoming pairing request from %1?").arg(safeLabel);
      break;
    case PairingKind::AuthorizeService:
      headline = QString::fromUtf8("Allow %1 to access service %2?").arg(safeLabel, safeUuid);
      break;
    }

    auto* msgLabel = new QLabel(headline, this);
    msgLabel->setTextFormat(Qt::PlainText);
    msgLabel->setWordWrap(true);
    layout->addWidget(msgLabel);

    if (prompt.kind == PairingKind::PinCode || prompt.kind == PairingKind::Passkey) {
      m_secretInput = new QLineEdit(this);
      m_secretInput->setPlaceholderText(
          prompt.kind == PairingKind::PinCode ? QString::fromUtf8("0000") : QString::fromUtf8("000000")
      );
      m_secretInput->setMaxLength(16);
      layout->addWidget(m_secretInput);
    }

    const auto stdButtons = m_displayOnly ? QDialogButtonBox::Close : (QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto* buttons = new QDialogButtonBox(stdButtons, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
  }

  QString PairingDialog::secretText() const {
    return m_secretInput != nullptr ? m_secretInput->text().trimmed() : QString{};
  }

  MainWindow::MainWindow(bool quitOnClose, QWidget* parent)
      : QMainWindow(parent), m_quitOnClose(quitOnClose), m_connectedLayout(new QVBoxLayout()),
        m_availableLayout(new QVBoxLayout()) {
    setWindowTitle(QString::fromUtf8("Bluetooth Manager"));
    setWindowIcon(buildWindowIcon(TrayVisualState::Ready));
    resize(560, 620);

    auto* central = new QWidget(this);
    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(10);

    // Top bar: Adapter selection + Power + Discoverable + Scan button
    auto* topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    m_adapterCombo = new QComboBox(central);
    m_adapterCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(m_adapterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
      if (m_updatingControls || idx < 0) {
        return;
      }
      Q_EMIT adapterSelected(m_adapterCombo->itemData(idx).toString());
    });
    topBar->addWidget(m_adapterCombo, 1);

    m_powerCheck = new QCheckBox(QString::fromUtf8("Power"), central);
    connect(m_powerCheck, &QCheckBox::toggled, this, [this](bool checked) {
      if (!m_updatingControls && !m_activeAdapterPath.isEmpty()) {
        Q_EMIT powerToggled(m_activeAdapterPath, checked);
      }
    });
    topBar->addWidget(m_powerCheck);

    m_discoverableCheck = new QCheckBox(QString::fromUtf8("Discoverable"), central);
    connect(m_discoverableCheck, &QCheckBox::toggled, this, [this](bool checked) {
      if (!m_updatingControls && !m_activeAdapterPath.isEmpty()) {
        Q_EMIT discoverableToggled(m_activeAdapterPath, checked);
      }
    });
    topBar->addWidget(m_discoverableCheck);

    m_scanButton = new QPushButton(QString::fromUtf8("Scan"), central);
    connect(m_scanButton, &QPushButton::clicked, this, [this] {
      if (!m_activeAdapterPath.isEmpty()) {
        Q_EMIT scanToggleRequested(m_activeAdapterPath, !m_isDiscovering);
      }
    });
    topBar->addWidget(m_scanButton);
    root->addLayout(topBar);

    m_scanProgress = new QProgressBar(central);
    m_scanProgress->setRange(0, 0);
    m_scanProgress->setMaximumHeight(6);
    m_scanProgress->setTextVisible(false);
    m_scanProgress->setVisible(false);
    root->addWidget(m_scanProgress);

    m_bannerLabel = new QLabel(central);
    m_bannerLabel->setTextFormat(Qt::PlainText);
    m_bannerLabel->setWordWrap(true);
    m_bannerLabel->setMargin(6);
    m_bannerLabel->setVisible(false);
    root->addWidget(m_bannerLabel);

    m_searchInput = new QLineEdit(central);
    m_searchInput->setPlaceholderText(QString::fromUtf8("Filter devices by name or address..."));
    m_searchInput->setClearButtonEnabled(true);
    connect(m_searchInput, &QLineEdit::textChanged, this, [this](const QString&) {
      // Rebuild visible device lists directly from m_lastDevices without mutating adapter controls.
      rebuildDeviceLists(m_hasActiveAdapter, m_activeAdapterPath.toStdString());
    });
    root->addWidget(m_searchInput);

    auto* scroll = new QScrollArea(central);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* scrollBody = new QWidget(scroll);
    auto* sectionsLayout = new QVBoxLayout(scrollBody);
    sectionsLayout->setContentsMargins(0, 4, 0, 4);
    sectionsLayout->setSpacing(10);

    auto* connHeader = new QLabel(QString::fromUtf8("Connected Devices"), scrollBody);
    connHeader->setTextFormat(Qt::PlainText);
    QFont secFont = connHeader->font();
    secFont.setBold(true);
    connHeader->setFont(secFont);
    sectionsLayout->addWidget(connHeader);

    m_connectedEmptyLabel = new QLabel(QString::fromUtf8("No devices connected."), scrollBody);
    m_connectedEmptyLabel->setTextFormat(Qt::PlainText);
    sectionsLayout->addWidget(m_connectedEmptyLabel);

    m_connectedLayout->setSpacing(6);
    sectionsLayout->addLayout(m_connectedLayout);

    auto* availHeader = new QLabel(QString::fromUtf8("Paired & Nearby Devices"), scrollBody);
    availHeader->setTextFormat(Qt::PlainText);
    availHeader->setFont(secFont);
    sectionsLayout->addWidget(availHeader);

    m_availableEmptyLabel =
        new QLabel(QString::fromUtf8("No nearby devices found. Click Scan to discover devices."), scrollBody);
    m_availableEmptyLabel->setTextFormat(Qt::PlainText);
    sectionsLayout->addWidget(m_availableEmptyLabel);

    m_availableLayout->setSpacing(6);
    sectionsLayout->addLayout(m_availableLayout);

    sectionsLayout->addStretch(1);
    scroll->setWidget(scrollBody);
    root->addWidget(scroll, 1);

    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    auto* hideBtn = new QPushButton(QString::fromUtf8("Hide to Tray"), central);
    connect(hideBtn, &QPushButton::clicked, this, &QWidget::hide);
    footer->addWidget(hideBtn);

    auto* quitBtn = new QPushButton(QString::fromUtf8("Quit"), central);
    connect(quitBtn, &QPushButton::clicked, this, &MainWindow::quitRequested);
    footer->addWidget(quitBtn);
    root->addLayout(footer);

    setCentralWidget(central);
  }

  MainWindow::~MainWindow() { dismissPairingPrompt(); }

  void MainWindow::clearLayout(QVBoxLayout* layout) {
    if (layout == nullptr) {
      return;
    }
    while (QLayoutItem* item = layout->takeAt(0)) {
      if (QWidget* w = item->widget()) {
        w->hide();
        w->deleteLater();
      }
      delete item;
    }
  }

  void MainWindow::renderModel(const AppletStateModel& model) {
    m_updatingControls = true;

    const auto ad = model.activeAdapter();
    m_hasActiveAdapter = model.daemonAvailable() && ad.has_value();
    m_activeAdapterPath = ad.has_value() ? QString::fromStdString(ad->path) : QString{};
    m_adapterPowered = m_hasActiveAdapter && ad->powered;
    m_isDiscovering = m_adapterPowered && ad->discovering;

    setWindowIcon(buildWindowIcon(model.visualState()));

    m_adapterCombo->clear();
    for (const auto& item : model.adapters()) {
      const QString label =
          QString::fromStdString((item.alias.empty() ? item.address : item.alias) + " (" + item.address + ")");
      m_adapterCombo->addItem(label, QString::fromStdString(item.path));
    }
    if (!m_activeAdapterPath.isEmpty()) {
      const int idx = m_adapterCombo->findData(m_activeAdapterPath);
      if (idx >= 0) {
        m_adapterCombo->setCurrentIndex(idx);
      }
    }

    m_adapterCombo->setEnabled(model.daemonAvailable() && !model.adapters().empty());
    m_powerCheck->setEnabled(m_hasActiveAdapter);
    m_powerCheck->setChecked(m_adapterPowered);
    m_discoverableCheck->setEnabled(m_adapterPowered);
    m_discoverableCheck->setChecked(m_adapterPowered && ad->discoverable);
    m_scanButton->setEnabled(m_adapterPowered);
    m_scanButton->setText(m_isDiscovering ? QString::fromUtf8("Stop Scan") : QString::fromUtf8("Scan"));
    m_scanProgress->setVisible(m_isDiscovering);

    m_updatingControls = false;

    m_lastDevices = model.allDevices();
    rebuildDeviceLists(m_hasActiveAdapter, m_activeAdapterPath.toStdString());

    if (!model.daemonAvailable()) {
      showBanner(QString::fromUtf8("org.bluez daemon is offline. Start bsdbluezd to manage Bluetooth."), true);
    } else if (!model.statusMessage().empty()) {
      showBanner(QString::fromStdString(model.statusMessage()), model.statusIsError());
    } else {
      showBanner({}, false);
    }
  }

  void MainWindow::rebuildDeviceLists(bool hasActiveAdapter, const std::string& activeAdapterPath) {
    clearLayout(m_connectedLayout);
    clearLayout(m_availableLayout);

    std::vector<DeviceSnapshot> activeConns;
    std::vector<DeviceSnapshot> activeAvail;
    if (hasActiveAdapter) {
      const std::string prefix = activeAdapterPath + '/';
      for (const auto& d : m_lastDevices) {
        const bool belongs = activeAdapterPath.empty()
            || (!d.adapterPath.empty() ? d.adapterPath == activeAdapterPath : d.path.starts_with(prefix));
        if (!belongs) {
          continue;
        }
        if (d.connected) {
          activeConns.push_back(d);
        } else {
          activeAvail.push_back(d);
        }
      }
    }

    const std::string query = m_searchInput != nullptr ? m_searchInput->text().trimmed().toStdString() : std::string{};
    const auto conns = filterDevices(activeConns, query, false);
    const auto avail = filterDevices(activeAvail, query, false);

    m_connectedEmptyLabel->setVisible(conns.empty());
    m_availableEmptyLabel->setVisible(avail.empty());

    for (const auto& d : conns) {
      auto* row = new DeviceRowWidget(d, this);
      connect(row, &DeviceRowWidget::disconnectRequested, this, &MainWindow::disconnectDeviceRequested);
      connect(row, &DeviceRowWidget::forgetRequested, this, &MainWindow::forgetDeviceRequested);
      m_connectedLayout->addWidget(row);
    }

    for (const auto& d : avail) {
      auto* row = new DeviceRowWidget(d, this);
      connect(row, &DeviceRowWidget::connectRequested, this, &MainWindow::connectDeviceRequested);
      connect(row, &DeviceRowWidget::forgetRequested, this, &MainWindow::forgetDeviceRequested);
      m_availableLayout->addWidget(row);
    }
  }

  void MainWindow::showBanner(const QString& message, bool isError) {
    if (message.isEmpty()) {
      m_bannerLabel->clear();
      m_bannerLabel->setVisible(false);
      return;
    }
    m_bannerLabel->setText(message);
    if (isError) {
      m_bannerLabel->setStyleSheet(
          QString::fromUtf8(
              "background-color: rgba(220, 38, 38, 45); border: 1px solid rgba(220, 38, 38, 130); border-radius: 4px;"
          )
      );
    } else {
      m_bannerLabel->setStyleSheet(
          QString::fromUtf8(
              "background-color: rgba(59, 130, 246, 35); border: 1px solid rgba(59, 130, 246, 110); border-radius: 4px;"
          )
      );
    }
    m_bannerLabel->setVisible(true);
  }

  void MainWindow::presentPairingPrompt(const PairingPrompt& prompt) {
    dismissPairingPrompt();
    auto* dlg = new PairingDialog(prompt, isVisible() ? this : nullptr);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    m_activePairingDialog = dlg;
    connect(dlg, &QDialog::finished, this, [this, dlg](int result) {
      const bool displayOnly = dlg->isDisplayOnly();
      const QString secret = dlg->secretText();
      if (m_activePairingDialog == dlg) {
        m_activePairingDialog.clear();
      }
      dlg->deleteLater();
      if (!displayOnly) {
        Q_EMIT pairingDecisionReady(result == QDialog::Accepted, secret);
      }
    });
    dlg->show();
    dlg->raise();
  }

  void MainWindow::dismissPairingPrompt() {
    if (m_activePairingDialog != nullptr) {
      PairingDialog* dlg = m_activePairingDialog.data();
      m_activePairingDialog.clear();
      dlg->disconnect(this);
      dlg->close();
      dlg->deleteLater();
    }
  }

  int MainWindow::connectedRowCount() const { return m_connectedLayout != nullptr ? m_connectedLayout->count() : 0; }

  int MainWindow::availableRowCount() const { return m_availableLayout != nullptr ? m_availableLayout->count() : 0; }

  QString MainWindow::bannerText() const { return m_bannerLabel != nullptr ? m_bannerLabel->text() : QString{}; }

  DeviceRowWidget* MainWindow::findDeviceRow(const QString& devicePath) const {
    for (const auto* layout : {m_connectedLayout, m_availableLayout}) {
      if (layout == nullptr) {
        continue;
      }
      for (int i = 0; i < layout->count(); ++i) {
        if (auto* row = qobject_cast<DeviceRowWidget*>(layout->itemAt(i)->widget());
            row != nullptr && row->devicePath() == devicePath) {
          return row;
        }
      }
    }
    return nullptr;
  }

  void MainWindow::setSearchFilterText(const QString& text) {
    if (m_searchInput != nullptr) {
      m_searchInput->setText(text);
    }
  }

  void MainWindow::triggerPowerToggle() {
    if (m_powerCheck != nullptr && m_powerCheck->isEnabled()) {
      m_powerCheck->toggle();
    }
  }

  void MainWindow::triggerScanToggle() {
    if (m_scanButton != nullptr && m_scanButton->isEnabled()) {
      m_scanButton->click();
    }
  }

  void MainWindow::closeEvent(QCloseEvent* event) {
    if (m_quitOnClose) {
      Q_EMIT quitRequested();
      event->accept();
      return;
    }
    hide();
    event->ignore();
  }

} // namespace bsdbluez::applet
