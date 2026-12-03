/* SPDX-License-Identifier: BSD-3-Clause */
#pragma once

#include <QByteArray>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QList>
#include <QMap>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>

namespace bsdbluez::applet {

  /// @brief Single ARGB32 network-byte-order pixmap entry (`(iiay)`) for StatusNotifierItem.
  struct SniPixmap {
    qint32 width = 0;  ///< Pixel width.
    qint32 height = 0; ///< Pixel height.
    QByteArray data;   ///< Raw big-endian ARGB32 pixels (width * height * 4 bytes).

    /// @brief Defaulted equality comparison.
    [[nodiscard]] bool operator==(const SniPixmap&) const = default;
  };

  /// @brief Sequence of SniPixmap entries (`a(iiay)`).
  using SniPixmapList = QList<SniPixmap>;

  /// @brief StatusNotifierItem ToolTip tuple (`(sa(iiay)ss)`).
  struct SniToolTip {
    QString iconName;       ///< Tooltip header icon name.
    SniPixmapList iconData; ///< Optional inline tooltip icon pixmaps.
    QString title;          ///< Bold summary line.
    QString description;    ///< Detailed multi-line tooltip body.

    /// @brief Defaulted equality comparison.
    [[nodiscard]] bool operator==(const SniToolTip&) const = default;
  };

  /// @brief Single com.canonical.dbusmenu layout item (`(ia{sv}av)`).
  struct DbusMenuLayoutItem {
    qint32 id = 0;            ///< Unique node ID (0 = root).
    QVariantMap properties;   ///< Node properties dictionary.
    QList<QVariant> children; ///< Child DbusMenuLayoutItem values wrapped in QVariant.
  };

  /// @brief Single entry for GetGroupProperties (`(ia{sv})`).
  struct DbusMenuPropItem {
    qint32 id = 0;          ///< Menu node ID.
    QVariantMap properties; ///< Node property map.
  };

  /// @brief List of DbusMenuPropItem entries (`a(ia{sv})`).
  using DbusMenuPropList = QList<DbusMenuPropItem>;

  /// @brief Removed property descriptor for ItemsPropertiesUpdated (`(ias)`).
  struct DbusMenuRemovedProp {
    qint32 id = 0;     ///< Menu node ID.
    QStringList names; ///< Removed property keys.
  };

  /// @brief List of removed property descriptors (`a(ias)`).
  using DbusMenuRemovedPropList = QList<DbusMenuRemovedProp>;

  /// @brief Batch event entry for com.canonical.dbusmenu.EventGroup (`(isvu)`).
  struct DbusMenuEvent {
    qint32 id = 0;          ///< Activated item ID.
    QString eventId;        ///< Event kind (e.g. "clicked").
    QDBusVariant data{0};   ///< Event payload variant.
    quint32 timestamp = 0U; ///< Event timestamp.
  };

  /// @brief List of DbusMenuEvent entries (`a(isvu)`).
  using DbusMenuEventList = QList<DbusMenuEvent>;

  /// @brief Map of BlueZ interface name -> properties (`a{sa{sv}}`).
  using BluezInterfaceMap = QMap<QString, QVariantMap>;

  /// @brief Map of BlueZ object path -> interfaces (`a{oa{sa{sv}}}`).
  using BluezObjectMap = QMap<QDBusObjectPath, BluezInterfaceMap>;

  /// @brief List of D-Bus 32-bit integers (`ai`).
  using Int32List = QList<qint32>;

} // namespace bsdbluez::applet

Q_DECLARE_METATYPE(bsdbluez::applet::SniPixmap)
Q_DECLARE_METATYPE(bsdbluez::applet::SniPixmapList)
Q_DECLARE_METATYPE(bsdbluez::applet::SniToolTip)
Q_DECLARE_METATYPE(bsdbluez::applet::DbusMenuLayoutItem)
Q_DECLARE_METATYPE(bsdbluez::applet::DbusMenuPropItem)
Q_DECLARE_METATYPE(bsdbluez::applet::DbusMenuPropList)
Q_DECLARE_METATYPE(bsdbluez::applet::DbusMenuRemovedProp)
Q_DECLARE_METATYPE(bsdbluez::applet::DbusMenuRemovedPropList)
Q_DECLARE_METATYPE(bsdbluez::applet::DbusMenuEvent)
Q_DECLARE_METATYPE(bsdbluez::applet::DbusMenuEventList)
Q_DECLARE_METATYPE(bsdbluez::applet::BluezInterfaceMap)
Q_DECLARE_METATYPE(bsdbluez::applet::BluezObjectMap)
