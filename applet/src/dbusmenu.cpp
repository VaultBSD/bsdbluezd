/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusError>
#include <QDBusVariant>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>
#include <QtCore/qmetatype.h>
#include <QtCore/qtmochelpers.h>
#include <QtCore/qxptype_traits.h>
#include <utility>

module bsdbluez.applet.qt;

namespace bsdbluez::applet {

  DbusMenuService::DbusMenuService(const AppletStateModel* model, QDBusConnection bus, QObject* parent)
      : QObject(parent), m_model(model), m_bus(std::move(bus)) {
    registerAllDbusTypes();
  }

  DbusMenuService::~DbusMenuService() {
    if (m_registered && m_bus.isConnected()) {
      m_bus.unregisterObject(QString::fromUtf8(kObjectPath));
      m_registered = false;
    }
  }

  bool DbusMenuService::registerOnBus() {
    if (m_registered) {
      return true;
    }
    if (!m_bus.isConnected()) {
      return false;
    }
    m_registered = m_bus.registerObject(
        QString::fromUtf8(kObjectPath), this,
        QDBusConnection::ExportScriptableSlots
            | QDBusConnection::ExportScriptableProperties
            | QDBusConnection::ExportScriptableSignals
    );
    if (m_registered && m_model != nullptr) {
      m_lastNotifiedRevision = m_model->menuRevision();
    }
    return m_registered;
  }

  void DbusMenuService::notifyModelChanged() {
    if (!m_registered || m_model == nullptr) {
      return;
    }
    const std::uint32_t rev = m_model->menuRevision();
    if (rev == m_lastNotifiedRevision) {
      return;
    }
    m_lastNotifiedRevision = rev;
    Q_EMIT LayoutUpdated(rev, 0);
  }

  QVariantMap DbusMenuService::encodeNodeProperties(const MenuNode& node, const QStringList& propertyNames) {
    const auto want = [&](const char* key) {
      return propertyNames.isEmpty() || propertyNames.contains(QString::fromUtf8(key));
    };

    QVariantMap props;
    if (node.id == 0) {
      if (want("children-display")) {
        props.insert(QString::fromUtf8("children-display"), QString::fromUtf8("submenu"));
      }
      return props;
    }

    if (want("type")) {
      props.insert(QString::fromUtf8("type"), QString::fromStdString(node.type));
    }
    if (node.type == "separator") {
      if (want("visible")) {
        props.insert(QString::fromUtf8("visible"), node.visible);
      }
      return props;
    }

    if (want("label") && !node.label.empty()) {
      props.insert(QString::fromUtf8("label"), QString::fromStdString(node.label));
    }
    if (want("enabled")) {
      props.insert(QString::fromUtf8("enabled"), node.enabled);
    }
    if (want("visible")) {
      props.insert(QString::fromUtf8("visible"), node.visible);
    }
    if (want("icon-name") && !node.iconName.empty()) {
      props.insert(QString::fromUtf8("icon-name"), QString::fromStdString(node.iconName));
    }
    if (want("toggle-type") && !node.toggleType.empty()) {
      props.insert(QString::fromUtf8("toggle-type"), QString::fromStdString(node.toggleType));
    }
    if (want("toggle-state") && node.toggleState >= 0) {
      props.insert(QString::fromUtf8("toggle-state"), node.toggleState);
    }
    if (want("children-display") && !node.children.empty()) {
      props.insert(QString::fromUtf8("children-display"), QString::fromUtf8("submenu"));
    }
    return props;
  }

  DbusMenuLayoutItem
  DbusMenuService::encodeLayoutItem(const MenuNode& node, qint32 recursionDepth, const QStringList& propertyNames) {
    DbusMenuLayoutItem out{};
    out.id = node.id;
    out.properties = encodeNodeProperties(node, propertyNames);
    if (recursionDepth == 0) {
      return out;
    }
    const qint32 nextDepth = recursionDepth < 0 ? -1 : (recursionDepth - 1);
    for (const MenuNode& child : node.children) {
      out.children.append(QVariant::fromValue(encodeLayoutItem(child, nextDepth, propertyNames)));
    }
    return out;
  }

  const MenuNode* DbusMenuService::findNodeById(const MenuNode& root, qint32 id) const noexcept {
    if (root.id == id) {
      return &root;
    }
    for (const MenuNode& child : root.children) {
      if (const MenuNode* found = findNodeById(child, id)) {
        return found;
      }
    }
    return nullptr;
  }

  quint32 DbusMenuService::GetLayout(
      qint32 parentId, qint32 recursionDepth, const QStringList& propertyNames, DbusMenuLayoutItem& layout
  ) const {
    if (m_model == nullptr) {
      layout = DbusMenuLayoutItem{};
      return 1U;
    }
    const MenuNode* root = findNodeById(m_model->menuTree(), parentId);
    if (root == nullptr) {
      layout = DbusMenuLayoutItem{.id = parentId, .properties = {}, .children = {}};
      return m_model->menuRevision();
    }
    layout = encodeLayoutItem(*root, recursionDepth, propertyNames);
    return m_model->menuRevision();
  }

  DbusMenuPropList DbusMenuService::GetGroupProperties(const Int32List& ids, const QStringList& propertyNames) const {
    DbusMenuPropList out;
    if (m_model == nullptr) {
      return out;
    }
    const MenuNode& root = m_model->menuTree();
    for (const qint32 id : ids) {
      if (const MenuNode* node = findNodeById(root, id)) {
        out.append(DbusMenuPropItem{.id = id, .properties = encodeNodeProperties(*node, propertyNames)});
      }
    }
    return out;
  }

  QDBusVariant DbusMenuService::GetProperty(qint32 id, const QString& name) const {
    if (m_model == nullptr) {
      if (calledFromDBus()) {
        sendErrorReply(QDBusError::Failed, QString::fromUtf8("Menu model unavailable"));
      }
      return {};
    }
    const MenuNode* node = findNodeById(m_model->menuTree(), id);
    if (node == nullptr) {
      if (calledFromDBus()) {
        sendErrorReply(QDBusError::InvalidArgs, QString::fromUtf8("Unknown menu item ID"));
      }
      return {};
    }
    const QVariantMap props = encodeNodeProperties(*node, QStringList{name});
    if (!props.contains(name)) {
      if (calledFromDBus()) {
        sendErrorReply(QDBusError::InvalidArgs, QString::fromUtf8("Requested menu property not set"));
      }
      return {};
    }
    return QDBusVariant(props.value(name));
  }

  void DbusMenuService::Event(
      qint32 id, const QString& eventId, const QDBusVariant& /*data*/, quint32 /*timestamp*/
  ) {
    if (m_model == nullptr || eventId != QString::fromUtf8("clicked")) {
      return;
    }
    const auto resolved = m_model->resolveMenuAction(id);
    if (!resolved.has_value() || resolved->kind == MenuActionKind::None) {
      return;
    }
    Q_EMIT actionTriggered(
        resolved->kind, QString::fromStdString(resolved->targetPath), QString::fromStdString(resolved->actionArg)
    );
  }

  Int32List DbusMenuService::EventGroup(const DbusMenuEventList& events) {
    Int32List failures;
    for (const DbusMenuEvent& ev : events) {
      if (m_model == nullptr || findNodeById(m_model->menuTree(), ev.id) == nullptr) {
        failures.append(ev.id);
        continue;
      }
      Event(ev.id, ev.eventId, ev.data, ev.timestamp);
    }
    return failures;
  }

  bool DbusMenuService::AboutToShow(qint32 id) {
    if (id == 0) {
      Q_EMIT aboutToOpenRootMenu();
    }
    return false;
  }

  Int32List DbusMenuService::AboutToShowGroup(const Int32List& ids, Int32List& idErrors) {
    Int32List updatesNeeded;
    idErrors.clear();
    for (const qint32 id : ids) {
      if (m_model == nullptr || findNodeById(m_model->menuTree(), id) == nullptr) {
        idErrors.append(id);
        continue;
      }
      if (AboutToShow(id)) {
        updatesNeeded.append(id);
      }
    }
    return updatesNeeded;
  }

} // namespace bsdbluez::applet
