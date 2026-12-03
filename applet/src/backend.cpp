/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QObject>

module bsdbluez.applet.qt;

namespace bsdbluez::applet {

  IBluetoothClient::IBluetoothClient(QObject* parent) : QObject(parent) {}

  IBluetoothClient::~IBluetoothClient() = default;

} // namespace bsdbluez::applet
