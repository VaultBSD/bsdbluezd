/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QtCore/qmetatype.h>
#include <QtCore/qtmochelpers.h>
#include <QtCore/qxptype_traits.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <utility>

module bsdbluez.applet.qt;

namespace bsdbluez::applet {

  namespace {

    constexpr auto kDefaultDspPath = "/dev/dsp.bthfp";
    constexpr auto kSinkName = "bsdbluez_headset";
    constexpr auto kSourceName = "bsdbluez_headset_mic";
    constexpr int kProfileSwitchSettleMs = 350;

    QStringList splitModuleArgs(const QString& argsStr) {
      QStringList tokens;
      QString current;
      QChar quoteChar;
      for (const QChar ch : argsStr) {
        if (!quoteChar.isNull()) {
          current.append(ch);
          if (ch == quoteChar) {
            quoteChar = QChar();
          }
          continue;
        }
        if (ch == QChar::fromLatin1('\'') || ch == QChar::fromLatin1('"')) {
          quoteChar = ch;
          current.append(ch);
        } else if (ch.isSpace()) {
          if (!current.isEmpty()) {
            tokens.append(current);
            current.clear();
          }
        } else {
          current.append(ch);
        }
      }
      if (!current.isEmpty()) {
        tokens.append(current);
      }
      return tokens;
    }

    bool defaultDevicePathReady(const QString& dspPath) {
      const QByteArray bytes = dspPath.toUtf8();
      return !bytes.isEmpty() && ::access(bytes.constData(), R_OK | W_OK) == 0;
    }

    bool defaultRunPactl(const QStringList& args, QString* stdOut = nullptr, QString* stdErr = nullptr) {
      QProcess proc;
      proc.start(QString::fromUtf8("pactl"), args);
      if (!proc.waitForFinished(2000)) {
        proc.kill();
        (void)proc.waitForFinished(500);
        return false;
      }
      if (stdOut != nullptr) {
        *stdOut = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
      }
      if (stdErr != nullptr) {
        *stdErr = QString::fromUtf8(proc.readAllStandardError()).trimmed();
      }
      return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
    }

    QString sanitizeProplistValue(const QString& raw) {
      QString out;
      out.reserve(raw.size());
      for (const QChar ch : raw) {
        const ushort u = ch.unicode();
        if (ch == QChar::fromLatin1('"')
            || ch == QChar::fromLatin1('\'')
            || ch == QChar::fromLatin1('\\')
            || u < 0x20U) {
          out.append(QChar::fromLatin1(' '));
        } else {
          out.append(ch);
        }
      }
      out = out.simplified();
      return out.isEmpty() ? QString::fromUtf8("Bluetooth Headset") : out;
    }

  } // namespace

  PulseAudioRouter::PulseAudioRouter(QObject* parent)
      : PulseAudioRouter(DevicePathReadyFn{defaultDevicePathReady}, defaultRunPactl, 500, parent) {}

  PulseAudioRouter::PulseAudioRouter(
      DeviceReadyFn deviceReadyFn, PactlRunnerFn pactlRunnerFn, int pollIntervalMs, QObject* parent
  )
      : PulseAudioRouter(
            deviceReadyFn ? DevicePathReadyFn{[fn = std::move(deviceReadyFn)](const QString&) { return fn(); }}
                          : DevicePathReadyFn{defaultDevicePathReady},
            std::move(pactlRunnerFn), pollIntervalMs, parent
        ) {}

  PulseAudioRouter::PulseAudioRouter(
      DevicePathReadyFn devicePathReadyFn, PactlRunnerFn pactlRunnerFn, int pollIntervalMs, QObject* parent
  )
      : QObject(parent), m_waitTimer(this), m_switchSettleTimer(this),
        m_devicePathReadyFn(
            devicePathReadyFn ? std::move(devicePathReadyFn) : DevicePathReadyFn{defaultDevicePathReady}
        ),
        m_pactlRunnerFn(pactlRunnerFn ? std::move(pactlRunnerFn) : PactlRunnerFn{defaultRunPactl}) {
    m_waitTimer.setInterval(std::max(1, pollIntervalMs));
    m_waitTimer.setSingleShot(false);
    connect(&m_waitTimer, &QTimer::timeout, this, &PulseAudioRouter::tryAttachDevice);

    m_switchSettleTimer.setInterval(kProfileSwitchSettleMs);
    m_switchSettleTimer.setSingleShot(true);
    connect(&m_switchSettleTimer, &QTimer::timeout, this, &PulseAudioRouter::beginAttach);
  }

  PulseAudioRouter::~PulseAudioRouter() {
    m_waitTimer.stop();
    m_switchSettleTimer.stop();
    restoreDefaultRoute();
  }

  int PulseAudioRouter::findMatchingOrUnloadStaleModules(const QString& dspPath, bool isA2dp) {
    QString modsOut;
    if (!m_pactlRunnerFn(
            {QString::fromUtf8("list"), QString::fromUtf8("short"), QString::fromUtf8("modules")}, &modsOut, nullptr
        )) {
      return -1;
    }
    int matchedId = -1;
    QList<int> staleIds;
    bool staleHasSource = false;
    const QString expectedSinkArg = QString::fromUtf8("sink_name=") + QString::fromUtf8(kSinkName);
    const QString expectedDeviceArg = QString::fromUtf8("device=") + dspPath;
    const QString expectedSourceArg = QString::fromUtf8("source_name=") + QString::fromUtf8(kSourceName);
    const QString expectedRecord0Arg = QString::fromUtf8("record=0");

    const QStringList lines = modsOut.split(QChar::fromLatin1('\n'), Qt::SkipEmptyParts);
    for (const QString& line : lines) {
      if (!line.contains(QString::fromUtf8(kSinkName))) {
        continue;
      }
      const QStringList cols = line.split(QChar::fromLatin1('\t'), Qt::SkipEmptyParts);
      if (cols.isEmpty()) {
        continue;
      }
      bool ok = false;
      const int modId = cols.first().trimmed().toInt(&ok);
      if (!ok || modId < 0) {
        continue;
      }
      const bool isModuleOss = (cols.size() >= 2 && cols.at(1).trimmed() == QString::fromUtf8("module-oss"));
      const QString argsStr = (cols.size() >= 3) ? cols.mid(2).join(QChar::fromLatin1(' ')) : QString();
      const QStringList tokens = splitModuleArgs(argsStr);
      const bool hasSink = tokens.contains(expectedSinkArg);
      const bool hasDevice = tokens.contains(expectedDeviceArg);
      const bool hasRecord0 = tokens.contains(expectedRecord0Arg);
      const bool hasMicSource = tokens.contains(expectedSourceArg);
      const bool modeMatches = isA2dp ? (hasRecord0 && !hasMicSource) : (hasMicSource && !hasRecord0);

      if (matchedId < 0 && isModuleOss && hasSink && hasDevice && modeMatches) {
        matchedId = modId;
      } else {
        staleIds.append(modId);
        if (hasMicSource || !hasRecord0) {
          staleHasSource = true;
        }
      }
    }

    if (!staleIds.isEmpty()) {
      const QString fallbackSink = !m_prevSink.isEmpty()
          ? m_prevSink
          : findFallbackNode(QString::fromUtf8("sinks"), QString::fromUtf8(kSinkName));
      if (!fallbackSink.isEmpty()) {
        moveAllStreams(QString::fromUtf8("sink-inputs"), QString::fromUtf8("move-sink-input"), fallbackSink);
      }
      if (staleHasSource) {
        const QString fallbackSource = !m_prevSource.isEmpty()
            ? m_prevSource
            : findFallbackNode(QString::fromUtf8("sources"), QString::fromUtf8(kSourceName));
        if (!fallbackSource.isEmpty()) {
          moveAllStreams(QString::fromUtf8("source-outputs"), QString::fromUtf8("move-source-output"), fallbackSource);
        }
      }
      for (const int id : staleIds) {
        (void)m_pactlRunnerFn({QString::fromUtf8("unload-module"), QString::number(id)}, nullptr, nullptr);
      }
    }
    return matchedId;
  }

  void PulseAudioRouter::moveAllStreams(const QString& listKind, const QString& moveCmd, const QString& targetName) {
    if (targetName.isEmpty()) {
      return;
    }
    QString out;
    if (!m_pactlRunnerFn({QString::fromUtf8("list"), QString::fromUtf8("short"), listKind}, &out, nullptr)) {
      return;
    }
    const QStringList lines = out.split(QChar::fromLatin1('\n'), Qt::SkipEmptyParts);
    for (const QString& line : lines) {
      const QStringList cols = line.split(QChar::fromLatin1('\t'), Qt::SkipEmptyParts);
      if (!cols.isEmpty()) {
        (void)m_pactlRunnerFn({moveCmd, cols.first().trimmed(), targetName}, nullptr, nullptr);
      }
    }
  }

  QString PulseAudioRouter::findFallbackNode(const QString& listKind, const QString& excludePrefix) {
    QString out;
    if (!m_pactlRunnerFn({QString::fromUtf8("list"), QString::fromUtf8("short"), listKind}, &out, nullptr)) {
      return {};
    }
    const QStringList lines = out.split(QChar::fromLatin1('\n'), Qt::SkipEmptyParts);
    for (const QString& line : lines) {
      const QStringList cols = line.split(QChar::fromLatin1('\t'), Qt::SkipEmptyParts);
      if (cols.size() >= 2) {
        const QString name = cols.at(1).trimmed();
        if (!name.isEmpty() && !name.startsWith(excludePrefix) && !name.endsWith(QString::fromUtf8(".monitor"))) {
          return name;
        }
      }
    }
    return {};
  }

  void PulseAudioRouter::syncAudioRoute(const AudioRouteTarget& target) {
    if (target.profile == "off" || target.dspDevice.empty() || target.sampleRate == 0U || target.channels == 0U) {
      onAudioDeviceDisconnected();
      return;
    }
    if (m_activeRequested
        && m_target == target
        && (m_moduleId >= 0 || m_waitTimer.isActive() || m_switchSettleTimer.isActive())) {
      return;
    }
    const bool switchingActiveProfile = (m_moduleId >= 0 || m_switchSettleTimer.isActive());
    m_waitTimer.stop();
    m_switchSettleTimer.stop();
    if (m_moduleId >= 0) {
      restoreDefaultRoute();
    }
    m_target = target;
    m_activeDeviceName = QString::fromStdString(target.deviceName);
    m_activeRequested = true;
    m_attempts = 0;
    if (switchingActiveProfile) {
      m_switchSettleTimer.start();
    } else {
      beginAttach();
    }
  }

  void PulseAudioRouter::beginAttach() {
    if (!m_activeRequested || m_moduleId >= 0) {
      return;
    }
    tryAttachDevice();
    if (m_activeRequested && m_moduleId < 0 && !m_waitTimer.isActive()) {
      m_waitTimer.start();
    }
  }

  void PulseAudioRouter::onConnectedAudioDevice(const QString& deviceName) {
    syncAudioRoute(
        AudioRouteTarget{
            .deviceName = deviceName.toStdString(),
            .profile = "hfp_hf",
            .dspDevice = kDefaultDspPath,
            .sampleRate = 16000U,
            .channels = 1U,
        }
    );
  }

  void PulseAudioRouter::onAudioDeviceDisconnected() {
    m_activeRequested = false;
    m_waitTimer.stop();
    m_switchSettleTimer.stop();
    m_attempts = 0;
    m_target = AudioRouteTarget{};
    if (m_moduleId >= 0) {
      restoreDefaultRoute();
    }
  }

  void PulseAudioRouter::tryAttachDevice() {
    if (!m_activeRequested || m_moduleId >= 0) {
      m_waitTimer.stop();
      return;
    }
    const QString dspPath =
        QString::fromStdString(m_target.dspDevice.empty() ? std::string(kDefaultDspPath) : m_target.dspDevice);
    if (!m_devicePathReadyFn(dspPath)) {
      ++m_attempts;
      if (m_attempts >= 20) {
        m_waitTimer.stop();
        Q_EMIT audioRouteChanged(
            QString::fromUtf8("Connected %1, but %2 was not ready in time").arg(m_activeDeviceName, dspPath), true
        );
      }
      return;
    }

    m_waitTimer.stop();

    const bool isA2dp = (m_target.profile == "a2dp_sink");
    QString curSink;
    if (m_pactlRunnerFn({QString::fromUtf8("get-default-sink")}, &curSink, nullptr)
        && !curSink.isEmpty()
        && !curSink.startsWith(QString::fromUtf8(kSinkName))) {
      m_prevSink = std::move(curSink);
    }
    if (!isA2dp) {
      QString curSource;
      if (m_pactlRunnerFn({QString::fromUtf8("get-default-source")}, &curSource, nullptr)
          && !curSource.isEmpty()
          && !curSource.startsWith(QString::fromUtf8(kSourceName))) {
        m_prevSource = std::move(curSource);
      }
    } else {
      m_prevSource.clear();
    }

    const int reusedId = findMatchingOrUnloadStaleModules(dspPath, isA2dp);

    const std::uint32_t defaultRate = isA2dp ? 48000U : 16000U;
    const std::uint32_t rate = m_target.sampleRate != 0U ? m_target.sampleRate : defaultRate;
    const std::uint8_t defaultChannels = isA2dp ? 2U : 1U;
    const std::uint8_t channels = m_target.channels != 0U ? m_target.channels : defaultChannels;

    if (reusedId >= 0) {
      m_moduleId = reusedId;
    } else {
      QString modOut;
      QString modErr;
      const QString safeDesc = sanitizeProplistValue(m_activeDeviceName);
      QStringList loadArgs{
          QString::fromUtf8("load-module"),
          QString::fromUtf8("module-oss"),
          QString::fromUtf8("device=%1").arg(dspPath),
          QString::fromUtf8("sink_name=%1").arg(QString::fromUtf8(kSinkName)),
      };
      if (isA2dp) {
        loadArgs.append(
            QString::fromUtf8("sink_properties='device.description=\"%1\" device.icon_name=audio-headphones'")
                .arg(safeDesc)
        );
        loadArgs.append(QString::fromUtf8("rate=%1").arg(rate));
        loadArgs.append(QString::fromUtf8("channels=%1").arg(channels));
        loadArgs.append(QString::fromUtf8("record=0"));
      } else {
        loadArgs.append(QString::fromUtf8("source_name=%1").arg(QString::fromUtf8(kSourceName)));
        loadArgs.append(
            QString::fromUtf8("sink_properties='device.description=\"%1\" device.icon_name=audio-headset'")
                .arg(safeDesc)
        );
        loadArgs.append(
            QString::fromUtf8("source_properties='device.description=\"%1\" device.icon_name=audio-headset'")
                .arg(safeDesc)
        );
        loadArgs.append(QString::fromUtf8("rate=%1").arg(rate));
        loadArgs.append(QString::fromUtf8("channels=%1").arg(channels));
      }
      if (!m_pactlRunnerFn(loadArgs, &modOut, &modErr)) {
        if (std::getenv("BSDBLUEZ_APPLET_DEBUG") != nullptr) {
          (void)std::fprintf(stderr, "bsdbluez-applet: pactl load-module failed: %s\n", modErr.toUtf8().constData());
          (void)std::fflush(stderr);
        }
        m_prevSink.clear();
        m_prevSource.clear();
        Q_EMIT audioRouteChanged(
            QString::fromUtf8("Failed to switch audio to %1: %2").arg(m_activeDeviceName, modErr), true
        );
        return;
      }

      bool ok = false;
      const int parsedId = modOut.trimmed().toInt(&ok);
      if (!ok || parsedId < 0) {
        if (std::getenv("BSDBLUEZ_APPLET_DEBUG") != nullptr) {
          (void)std::fprintf(
              stderr, "bsdbluez-applet: pactl load-module returned invalid module id: '%s'\n",
              modOut.toUtf8().constData()
          );
          (void)std::fflush(stderr);
        }
        m_prevSink.clear();
        m_prevSource.clear();
        Q_EMIT audioRouteChanged(
            QString::fromUtf8("Failed to switch audio to %1: invalid pactl module id").arg(m_activeDeviceName), true
        );
        return;
      }
      m_moduleId = parsedId;
    }

    (void)m_pactlRunnerFn({QString::fromUtf8("set-default-sink"), QString::fromUtf8(kSinkName)}, nullptr, nullptr);
    moveAllStreams(
        QString::fromUtf8("sink-inputs"), QString::fromUtf8("move-sink-input"), QString::fromUtf8(kSinkName)
    );
    if (!isA2dp) {
      (void)m_pactlRunnerFn(
          {QString::fromUtf8("set-default-source"), QString::fromUtf8(kSourceName)}, nullptr, nullptr
      );
      moveAllStreams(
          QString::fromUtf8("source-outputs"), QString::fromUtf8("move-source-output"), QString::fromUtf8(kSourceName)
      );
    }

    if (std::getenv("BSDBLUEZ_APPLET_DEBUG") != nullptr) {
      (void)std::fprintf(
          stderr, "bsdbluez-applet: audio switched to %s (profile=%s dsp=%s module=%d rate=%u ch=%u)\n",
          m_activeDeviceName.toUtf8().constData(), m_target.profile.c_str(), dspPath.toUtf8().constData(), m_moduleId,
          rate, channels
      );
      (void)std::fflush(stderr);
    }
    Q_EMIT audioRouteChanged(QString::fromUtf8("Audio switched to %1").arg(m_activeDeviceName), false);
  }

  void PulseAudioRouter::restoreDefaultRoute() {
    if (m_moduleId < 0) {
      return;
    }
    const int loadedId = m_moduleId;
    m_moduleId = -1;
    const bool hadSource = (m_target.profile != "a2dp_sink");

    if (m_prevSink.isEmpty()) {
      m_prevSink = findFallbackNode(QString::fromUtf8("sinks"), QString::fromUtf8(kSinkName));
    }
    if (hadSource && m_prevSource.isEmpty()) {
      m_prevSource = findFallbackNode(QString::fromUtf8("sources"), QString::fromUtf8(kSourceName));
    }

    if (!m_prevSink.isEmpty()) {
      (void)m_pactlRunnerFn({QString::fromUtf8("set-default-sink"), m_prevSink}, nullptr, nullptr);
      moveAllStreams(QString::fromUtf8("sink-inputs"), QString::fromUtf8("move-sink-input"), m_prevSink);
    }
    if (hadSource && !m_prevSource.isEmpty()) {
      (void)m_pactlRunnerFn({QString::fromUtf8("set-default-source"), m_prevSource}, nullptr, nullptr);
      moveAllStreams(QString::fromUtf8("source-outputs"), QString::fromUtf8("move-source-output"), m_prevSource);
    }
    (void)m_pactlRunnerFn({QString::fromUtf8("unload-module"), QString::number(loadedId)}, nullptr, nullptr);

    if (std::getenv("BSDBLUEZ_APPLET_DEBUG") != nullptr) {
      (void)std::fprintf(
          stderr, "bsdbluez-applet: audio restored to %s (unloaded module=%d)\n", m_prevSink.toUtf8().constData(),
          loadedId
      );
      (void)std::fflush(stderr);
    }
    m_prevSink.clear();
    m_prevSource.clear();
    Q_EMIT audioRouteChanged(QString::fromUtf8("Audio restored to system output"), false);
  }

} // namespace bsdbluez::applet
