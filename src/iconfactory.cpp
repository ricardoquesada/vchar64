/****************************************************************************
Copyright 2026 Ricardo Quesada

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
****************************************************************************/

// HiDPI symbolic vector icon renderer using QPainter paths tinted from QPalette.

#include "iconfactory.h"

#include <QColor>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QPointF>
#include <QRectF>

namespace {

using vchar64::icons::Glyph;

// Draws `glyph` inside a normalized 24x24 coordinate space using `color`.
void DrawGlyph(QPainter& painter, Glyph glyph, const QColor& color)
{
    QPen pen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);

    switch (glyph) {
    case Glyph::NewDocument: {
        QPainterPath page;
        page.moveTo(6, 3);
        page.lineTo(14, 3);
        page.lineTo(19, 8);
        page.lineTo(19, 21);
        page.lineTo(6, 21);
        page.closeSubpath();
        painter.drawPath(page);
        painter.drawLine(QPointF(14, 3), QPointF(14, 8));
        painter.drawLine(QPointF(14, 8), QPointF(19, 8));
        break;
    }
    case Glyph::OpenDocument: {
        QPainterPath folder;
        folder.moveTo(3, 7);
        folder.lineTo(9, 7);
        folder.lineTo(11, 9);
        folder.lineTo(21, 9);
        folder.lineTo(21, 19);
        folder.lineTo(3, 19);
        folder.closeSubpath();
        painter.drawPath(folder);
        break;
    }
    case Glyph::SaveDocument: {
        painter.drawRoundedRect(QRectF(4, 4, 16, 16), 2.0, 2.0);
        painter.drawRect(QRectF(8, 4, 8, 6));
        painter.drawRect(QRectF(7, 13, 10, 7));
        break;
    }
    case Glyph::Undo: {
        QPainterPath arc;
        arc.moveTo(6, 10);
        arc.lineTo(14, 10);
        arc.cubicTo(19, 10, 20, 18, 13, 18);
        arc.lineTo(9, 18);
        painter.drawPath(arc);
        painter.drawLine(QPointF(6, 10), QPointF(10, 6));
        painter.drawLine(QPointF(6, 10), QPointF(10, 14));
        break;
    }
    case Glyph::Redo: {
        QPainterPath arc;
        arc.moveTo(18, 10);
        arc.lineTo(10, 10);
        arc.cubicTo(5, 10, 4, 18, 11, 18);
        arc.lineTo(15, 18);
        painter.drawPath(arc);
        painter.drawLine(QPointF(18, 10), QPointF(14, 6));
        painter.drawLine(QPointF(18, 10), QPointF(14, 14));
        break;
    }
    case Glyph::Cut: {
        painter.drawEllipse(QPointF(7.5, 17.5), 2.5, 2.5);
        painter.drawEllipse(QPointF(16.5, 17.5), 2.5, 2.5);
        painter.drawLine(QPointF(9, 15.5), QPointF(17, 5));
        painter.drawLine(QPointF(15, 15.5), QPointF(7, 5));
        break;
    }
    case Glyph::Copy: {
        painter.drawRoundedRect(QRectF(8, 7, 11, 13), 1.5, 1.5);
        QPainterPath back;
        back.moveTo(15, 7);
        back.lineTo(15, 4);
        back.lineTo(5, 4);
        back.lineTo(5, 17);
        back.lineTo(8, 17);
        painter.drawPath(back);
        break;
    }
    case Glyph::Paste: {
        painter.drawRoundedRect(QRectF(5, 5, 14, 16), 1.5, 1.5);
        painter.drawRoundedRect(QRectF(9, 3, 6, 3.5), 1.0, 1.0);
        painter.drawLine(QPointF(8.5, 11), QPointF(15.5, 11));
        painter.drawLine(QPointF(8.5, 15), QPointF(15.5, 15));
        break;
    }
    case Glyph::Clear: {
        painter.drawLine(QPointF(5, 7), QPointF(19, 7));
        painter.drawLine(QPointF(9, 7), QPointF(10, 4));
        painter.drawLine(QPointF(10, 4), QPointF(14, 4));
        painter.drawLine(QPointF(14, 4), QPointF(15, 7));
        painter.drawRoundedRect(QRectF(7, 7, 10, 13), 1.2, 1.2);
        painter.drawLine(QPointF(10.5, 10.5), QPointF(10.5, 16.5));
        painter.drawLine(QPointF(13.5, 10.5), QPointF(13.5, 16.5));
        break;
    }
    case Glyph::SelectRect: {
        QPen dashed = pen;
        dashed.setStyle(Qt::DashLine);
        painter.setPen(dashed);
        painter.drawRect(QRectF(4.5, 4.5, 15, 15));
        break;
    }
    case Glyph::PaintBrush: {
        QPainterPath pencil;
        pencil.moveTo(5, 19);
        pencil.lineTo(6.5, 13.5);
        pencil.lineTo(15.5, 4.5);
        pencil.lineTo(19.5, 8.5);
        pencil.lineTo(10.5, 17.5);
        pencil.closeSubpath();
        painter.drawPath(pencil);
        painter.drawLine(QPointF(13.5, 6.5), QPointF(17.5, 10.5));
        break;
    }
    case Glyph::BucketFill: {
        QPainterPath bucket;
        bucket.moveTo(5, 12);
        bucket.lineTo(12, 5);
        bucket.lineTo(18, 11);
        bucket.lineTo(11, 18);
        bucket.closeSubpath();
        painter.drawPath(bucket);
        painter.setBrush(color);
        painter.setPen(Qt::NoPen);
        QPainterPath drop;
        drop.moveTo(19, 13);
        drop.cubicTo(21.5, 16.5, 21.5, 19.5, 19, 19.5);
        drop.cubicTo(16.5, 19.5, 16.5, 16.5, 19, 13);
        painter.drawPath(drop);
        break;
    }
    case Glyph::TextCursor: {
        painter.drawLine(QPointF(5, 5), QPointF(19, 5));
        painter.drawLine(QPointF(5, 5), QPointF(5, 7.5));
        painter.drawLine(QPointF(19, 5), QPointF(19, 7.5));
        painter.drawLine(QPointF(12, 5), QPointF(12, 19));
        painter.drawLine(QPointF(9, 19), QPointF(15, 19));
        break;
    }
    case Glyph::Grid: {
        painter.drawRect(QRectF(4, 4, 16, 16));
        painter.drawLine(QPointF(9.3, 4), QPointF(9.3, 20));
        painter.drawLine(QPointF(14.7, 4), QPointF(14.7, 20));
        painter.drawLine(QPointF(4, 9.3), QPointF(20, 9.3));
        painter.drawLine(QPointF(4, 14.7), QPointF(20, 14.7));
        break;
    }
    case Glyph::ScreenGrid: {
        painter.drawRect(QRectF(3.5, 4.5, 17, 15));
        QPen bold = pen;
        bold.setWidthF(2.2);
        painter.setPen(bold);
        painter.drawLine(QPointF(12, 4.5), QPointF(12, 19.5));
        painter.drawLine(QPointF(3.5, 12), QPointF(20.5, 12));
        break;
    }
    case Glyph::Minimap: {
        painter.drawRoundedRect(QRectF(3.5, 4.5, 17, 15), 1.5, 1.5);
        QColor fill = color;
        fill.setAlpha(70);
        painter.setBrush(fill);
        painter.drawRect(QRectF(11.5, 11.5, 6.5, 5.5));
        break;
    }
    case Glyph::ComposeTile: {
        painter.drawRect(QRectF(4, 4, 6.5, 6.5));
        painter.drawRect(QRectF(13.5, 4, 6.5, 6.5));
        painter.drawRect(QRectF(4, 13.5, 6.5, 6.5));
        QColor fill = color;
        fill.setAlpha(90);
        painter.setBrush(fill);
        painter.drawRect(QRectF(13.5, 13.5, 6.5, 6.5));
        break;
    }
    case Glyph::RectShape: {
        QColor fill = color;
        fill.setAlpha(65);
        painter.setBrush(fill);
        painter.drawRect(QRectF(4, 5.5, 16, 13));
        break;
    }
    case Glyph::TerrainBrush: {
        painter.drawRect(QRectF(3.5, 12.5, 6, 6.5));
        painter.drawRect(QRectF(9.5, 9, 6, 10));
        QColor fill = color;
        fill.setAlpha(90);
        painter.setBrush(fill);
        painter.drawRect(QRectF(15.5, 5.5, 5, 13.5));
        break;
    }
    case Glyph::RandomDice: {
        painter.drawRoundedRect(QRectF(4, 4, 16, 16), 2.5, 2.5);
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawEllipse(QPointF(8.5, 8.5), 1.4, 1.4);
        painter.drawEllipse(QPointF(15.5, 8.5), 1.4, 1.4);
        painter.drawEllipse(QPointF(12.0, 12.0), 1.4, 1.4);
        painter.drawEllipse(QPointF(8.5, 15.5), 1.4, 1.4);
        painter.drawEllipse(QPointF(15.5, 15.5), 1.4, 1.4);
        break;
    }
    case Glyph::MaterialVision: {
        QPainterPath eye;
        eye.moveTo(2.5, 12);
        eye.quadTo(12, 4.5, 21.5, 12);
        eye.quadTo(12, 19.5, 2.5, 12);
        painter.drawPath(eye);
        QColor fill = color;
        fill.setAlpha(85);
        painter.setBrush(fill);
        painter.drawEllipse(QPointF(12, 12), 3.3, 3.3);
        break;
    }
    case Glyph::BrushSize2: {
        QColor fill = color;
        fill.setAlpha(95);
        painter.setBrush(fill);
        painter.drawRect(QRectF(5, 5, 6.5, 6.5));
        painter.drawRect(QRectF(12.5, 5, 6.5, 6.5));
        painter.drawRect(QRectF(5, 12.5, 6.5, 6.5));
        painter.drawRect(QRectF(12.5, 12.5, 6.5, 6.5));
        break;
    }
    case Glyph::EntityPin: {
        QPainterPath pin;
        pin.moveTo(12, 20.5);
        pin.cubicTo(7.5, 15.5, 6, 12.5, 6, 9.5);
        pin.arcTo(QRectF(6, 3.5, 12, 12), 180.0, -180.0);
        pin.cubicTo(18, 12.5, 16.5, 15.5, 12, 20.5);
        pin.closeSubpath();
        painter.drawPath(pin);
        painter.setBrush(color);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(QPointF(12, 9.5), 2.1, 2.1);
        break;
    }
    case Glyph::CrtScreen: {
        painter.drawRoundedRect(QRectF(3.5, 4.5, 17, 13), 2.5, 2.5);
        painter.drawLine(QPointF(8.5, 20), QPointF(15.5, 20));
        painter.drawLine(QPointF(12, 17.5), QPointF(12, 20));
        QPen scan_pen = pen;
        scan_pen.setWidthF(1.1);
        painter.setPen(scan_pen);
        painter.drawLine(QPointF(6.5, 9), QPointF(17.5, 9));
        painter.drawLine(QPointF(6.5, 13), QPointF(17.5, 13));
        break;
    }
    case Glyph::PlayCommand: {
        QPainterPath tri;
        tri.moveTo(7, 5);
        tri.lineTo(19, 12);
        tri.lineTo(7, 19);
        tri.closeSubpath();
        QColor fill = color;
        fill.setAlpha(95);
        painter.setBrush(fill);
        painter.drawPath(tri);
        break;
    }
    case Glyph::PlayAnim: {
        painter.drawRoundedRect(QRectF(3.5, 4.5, 17, 15), 2.5, 2.5);
        QPainterPath tri;
        tri.moveTo(10, 8.5);
        tri.lineTo(16, 12);
        tri.lineTo(10, 15.5);
        tri.closeSubpath();
        painter.setBrush(color);
        painter.drawPath(tri);
        break;
    }
    case Glyph::HardwareSprite: {
        // Stylized 8-bit invader sprite silhouette.
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawRect(QRectF(6, 7, 12, 8));
        painter.drawRect(QRectF(4, 10, 16, 4));
        painter.drawRect(QRectF(7, 4.5, 2.5, 2.5));
        painter.drawRect(QRectF(14.5, 4.5, 2.5, 2.5));
        painter.drawRect(QRectF(5, 15, 2.5, 3));
        painter.drawRect(QRectF(16.5, 15, 2.5, 3));
        painter.setCompositionMode(QPainter::CompositionMode_Clear);
        painter.drawRect(QRectF(8.5, 9.5, 2, 2));
        painter.drawRect(QRectF(13.5, 9.5, 2, 2));
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        break;
    }
    }
}

[[nodiscard]] QPixmap RenderPixmap(Glyph glyph, const QColor& color, int logical_size, qreal dpr)
{
    const int pixel_size = static_cast<int>(static_cast<qreal>(logical_size) * dpr);
    QPixmap pixmap(pixel_size, pixel_size);
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal scale = static_cast<qreal>(logical_size) / 24.0;
    painter.scale(scale, scale);
    DrawGlyph(painter, glyph, color);
    return pixmap;
}

} // namespace

namespace vchar64::icons {

QIcon CreateSymbolicIcon(Glyph glyph, const QPalette& palette, int logical_size)
{
    const QColor normal_color = palette.color(QPalette::Active, QPalette::WindowText);
    const QColor disabled_color = palette.color(QPalette::Disabled, QPalette::WindowText);

    QIcon icon;
    icon.addPixmap(RenderPixmap(glyph, normal_color, logical_size, 1.0), QIcon::Normal, QIcon::Off);
    icon.addPixmap(RenderPixmap(glyph, normal_color, logical_size, 2.0), QIcon::Normal, QIcon::Off);
    icon.addPixmap(RenderPixmap(glyph, disabled_color, logical_size, 1.0), QIcon::Disabled, QIcon::Off);
    icon.addPixmap(RenderPixmap(glyph, disabled_color, logical_size, 2.0), QIcon::Disabled, QIcon::Off);
    return icon;
}

} // namespace vchar64::icons
