/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QDBusArgument>
#include <QDBusVariant>
#include <QVariant>

module bsdbluez.applet.qt;

QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::SniPixmap& p) {
  arg.beginStructure();
  arg << p.width << p.height << p.data;
  arg.endStructure();
  return arg;
}

const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::SniPixmap& p) {
  arg.beginStructure();
  arg >> p.width >> p.height >> p.data;
  arg.endStructure();
  return arg; // NOLINT(bugprone-return-const-ref-from-parameter) -- Qt6 D-Bus operator>> signature
}

QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::SniToolTip& t) {
  arg.beginStructure();
  arg << t.iconName << t.iconData << t.title << t.description;
  arg.endStructure();
  return arg;
}

const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::SniToolTip& t) {
  arg.beginStructure();
  arg >> t.iconName >> t.iconData >> t.title >> t.description;
  arg.endStructure();
  return arg; // NOLINT(bugprone-return-const-ref-from-parameter) -- Qt6 D-Bus operator>> signature
}

QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::DbusMenuLayoutItem& item) {
  arg.beginStructure();
  arg << item.id << item.properties;
  arg.beginArray(qMetaTypeId<QDBusVariant>());
  for (const auto& childVar : item.children) {
    arg << QDBusVariant(childVar);
  }
  arg.endArray();
  arg.endStructure();
  return arg;
}

const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::DbusMenuLayoutItem& item) {
  arg.beginStructure();
  arg >> item.id >> item.properties;
  item.children.clear();
  arg.beginArray();
  while (!arg.atEnd()) {
    QDBusVariant childDbv;
    arg >> childDbv;
    item.children.append(childDbv.variant());
  }
  arg.endArray();
  arg.endStructure();
  return arg; // NOLINT(bugprone-return-const-ref-from-parameter) -- Qt6 D-Bus operator>> signature
}

QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::DbusMenuPropItem& item) {
  arg.beginStructure();
  arg << item.id << item.properties;
  arg.endStructure();
  return arg;
}

const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::DbusMenuPropItem& item) {
  arg.beginStructure();
  arg >> item.id >> item.properties;
  arg.endStructure();
  return arg; // NOLINT(bugprone-return-const-ref-from-parameter) -- Qt6 D-Bus operator>> signature
}

QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::DbusMenuRemovedProp& item) {
  arg.beginStructure();
  arg << item.id << item.names;
  arg.endStructure();
  return arg;
}

const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::DbusMenuRemovedProp& item) {
  arg.beginStructure();
  arg >> item.id >> item.names;
  arg.endStructure();
  return arg; // NOLINT(bugprone-return-const-ref-from-parameter) -- Qt6 D-Bus operator>> signature
}

QDBusArgument& operator<<(QDBusArgument& arg, const bsdbluez::applet::DbusMenuEvent& ev) {
  arg.beginStructure();
  const QDBusVariant safeData = ev.data.variant().isValid() ? ev.data : QDBusVariant(0);
  arg << ev.id << ev.eventId << safeData << ev.timestamp;
  arg.endStructure();
  return arg;
}

const QDBusArgument& operator>>(const QDBusArgument& arg, bsdbluez::applet::DbusMenuEvent& ev) {
  arg.beginStructure();
  arg >> ev.id >> ev.eventId >> ev.data >> ev.timestamp;
  arg.endStructure();
  return arg; // NOLINT(bugprone-return-const-ref-from-parameter) -- Qt6 D-Bus operator>> signature
}
