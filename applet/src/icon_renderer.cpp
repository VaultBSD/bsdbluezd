/* SPDX-License-Identifier: BSD-3-Clause */
module;

#include <QCheckBox> // Keep before <QColor> for Clang 23 clangd module ODR checks.
#include <QColor>
#include <QIcon>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPointF>
#include <Qt>
#include <cstddef>
#include <cstdint>

module bsdbluez.applet.qt;

namespace bsdbluez::applet {

  SniPixmap imageToSniPixmap(const QImage& img) {
    const QImage argb = img.convertToFormat(QImage::Format_ARGB32);
    SniPixmap out{};
    out.width = argb.width();
    out.height = argb.height();
    out.data.resize(static_cast<qsizetype>(out.width) * static_cast<qsizetype>(out.height) * 4);
    auto* dst = reinterpret_cast<std::uint8_t*>(out.data.data());
    for (int y = 0; y < out.height; ++y) {
      const auto* row = reinterpret_cast<const QRgb*>(argb.constScanLine(y));
      for (int x = 0; x < out.width; ++x) {
        const QRgb px = row[x];
        const std::size_t off =
            ((static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width)) + static_cast<std::size_t>(x)) * 4U;
        dst[off + 0U] = static_cast<std::uint8_t>(qAlpha(px));
        dst[off + 1U] = static_cast<std::uint8_t>(qRed(px));
        dst[off + 2U] = static_cast<std::uint8_t>(qGreen(px));
        dst[off + 3U] = static_cast<std::uint8_t>(qBlue(px));
      }
    }
    return out;
  }

  QImage renderBluetoothImage(TrayVisualState state, int size, TrayIconStyle style, bool darkTheme) {
    const int safeSize = size > 8 ? size : 22;
    QImage img(safeSize, safeSize, QImage::Format_ARGB32);
    img.fill(Qt::transparent);

    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);

    const auto s = static_cast<qreal>(safeSize);
    const qreal mid = s * 0.50;
    const qreal strokeW = s * 0.085;

    QColor glyphColor;
    QColor slashColor;
    QColor badgeColor;
    const bool useColor = (style == TrayIconStyle::Color);
    if (useColor) {
      glyphColor = QColor(0x52, 0x94, 0xE2);
      if (state == TrayVisualState::Connected) {
        glyphColor = QColor(0x3B, 0x82, 0xF6);
      } else if (state == TrayVisualState::Discovering) {
        glyphColor = QColor(0x38, 0xBD, 0xF8);
      } else if (state == TrayVisualState::Disabled) {
        glyphColor = QColor(0x94, 0xA3, 0xB8);
      } else if (state == TrayVisualState::Unavailable) {
        glyphColor = QColor(0xEF, 0x44, 0x44, 210);
      }
      badgeColor = (state == TrayVisualState::Connected) ? QColor(0x22, 0xC5, 0x5E) : QColor(0xFA, 0xCC, 0x15);
      slashColor = QColor(0xEF, 0x44, 0x44);
    } else {
      const bool lightGlyph =
          (style == TrayIconStyle::MonochromeLight) || (style != TrayIconStyle::MonochromeDark && darkTheme);
      const int v = lightGlyph ? 0xF2 : 0x22;
      int alpha = 235;
      if (state == TrayVisualState::Connected || state == TrayVisualState::Discovering) {
        alpha = 255;
      } else if (state == TrayVisualState::Disabled || state == TrayVisualState::Unavailable) {
        alpha = 115;
      }
      glyphColor = QColor(v, v, v, alpha);
      badgeColor = QColor(v, v, v, 245);
      slashColor = QColor(v, v, v, 200);
    }

    const QPen pen(glyphColor, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);

    // Classic Bluetooth rune centered inside the square canvas.
    const qreal cx = s * 0.48;
    const qreal top = s * 0.16;
    const qreal bot = s * 0.84;
    const qreal upperMid = s * 0.33;
    const qreal lowerMid = s * 0.67;
    const qreal wingLeft = s * 0.27;
    const qreal wingRight = s * 0.72;

    p.drawLine(QPointF(cx, top), QPointF(cx, bot));
    p.drawLine(QPointF(cx, top), QPointF(wingRight, upperMid));
    p.drawLine(QPointF(wingRight, upperMid), QPointF(wingLeft, lowerMid));
    p.drawLine(QPointF(wingLeft, upperMid), QPointF(wingRight, lowerMid));
    p.drawLine(QPointF(wingRight, lowerMid), QPointF(cx, bot));

    // Status indicator for Connected / Discovering / Disabled / Unavailable.
    if (state == TrayVisualState::Connected) {
      p.setPen(Qt::NoPen);
      p.setBrush(badgeColor);
      if (useColor) {
        const qreal r = s * 0.14;
        p.drawEllipse(QPointF(s * 0.80, mid + (s * 0.28)), r, r);
      } else {
        const qreal r = s * 0.068;
        p.drawEllipse(QPointF(s * 0.19, mid), r, r);
        p.drawEllipse(QPointF(s * 0.80, mid), r, r);
      }
    } else if (state == TrayVisualState::Discovering) {
      if (useColor) {
        p.setPen(Qt::NoPen);
        p.setBrush(badgeColor);
        const qreal r = s * 0.14;
        p.drawEllipse(QPointF(s * 0.80, mid + (s * 0.28)), r, r);
      } else {
        const QPen ringPen(badgeColor, strokeW * 0.75, Qt::SolidLine, Qt::RoundCap);
        p.setPen(ringPen);
        p.setBrush(Qt::NoBrush);
        const qreal r = s * 0.12;
        p.drawEllipse(QPointF(s * 0.79, mid + (s * 0.26)), r, r);
      }
    } else if (state == TrayVisualState::Disabled || state == TrayVisualState::Unavailable) {
      const QPen slashPen(slashColor, strokeW * 0.9, Qt::SolidLine, Qt::RoundCap);
      p.setPen(slashPen);
      p.drawLine(QPointF(s * 0.20, s * 0.20), QPointF(s * 0.80, s * 0.80));
    }

    return img;
  }

  SniPixmapList renderTraySniPixmaps(TrayVisualState state, TrayIconStyle style, bool darkTheme) {
    SniPixmapList list;
    list.append(imageToSniPixmap(renderBluetoothImage(state, 22, style, darkTheme)));
    list.append(imageToSniPixmap(renderBluetoothImage(state, 48, style, darkTheme)));
    return list;
  }

  QIcon buildWindowIcon(TrayVisualState state, TrayIconStyle style, bool darkTheme) {
    QIcon icon;
    icon.addPixmap(QPixmap::fromImage(renderBluetoothImage(state, 22, style, darkTheme)));
    icon.addPixmap(QPixmap::fromImage(renderBluetoothImage(state, 48, style, darkTheme)));
    return icon;
  }

} // namespace bsdbluez::applet
