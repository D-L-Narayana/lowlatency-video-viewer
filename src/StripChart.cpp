#include "StripChart.h"

#include <QSGGeometryNode>
#include <QSGVertexColorMaterial>

#include <algorithm>

StripChart::StripChart(QQuickItem* parent) : QQuickItem(parent) {
    setFlag(ItemHasContents, true);
    connect(this, &StripChart::styleChanged, this, &QQuickItem::update);
}

void StripChart::setSamples(const QList<qreal>& samples) {
    samples_ = samples;
    // The axis ends on a round number above what the samples usually are (2.5 times the 90th
    // percentile), not above the largest one: a single spike must not flatten everything else. A
    // sample beyond the axis is drawn full height.
    qreal typical = 0.0;
    if (!samples_.isEmpty()) {
        QList<qreal> sorted = samples_;
        const qsizetype k = (sorted.size() - 1) * 9 / 10;
        std::nth_element(sorted.begin(), sorted.begin() + k, sorted.end());
        typical = sorted[k];
    }
    static constexpr qreal steps[] = {10, 20, 50, 100, 200, 500, 1000, 2000, 5000};
    qreal top = steps[std::size(steps) - 1];
    for (const qreal s : steps) {
        if (typical * 2.5 <= s) {
            top = s;
            break;
        }
    }
    if (!qFuzzyCompare(top, scaleMax_)) {
        scaleMax_ = top;
        emit scaleChanged();
    }
    emit samplesChanged();
    update();
}

QSGNode* StripChart::updatePaintNode(QSGNode* old, UpdatePaintNodeData*) {
    auto* node = static_cast<QSGGeometryNode*>(old);
    if (node == nullptr) {
        node = new QSGGeometryNode;
        auto* geometry = new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(), 0);
        geometry->setDrawingMode(QSGGeometry::DrawTriangles);
        geometry->setVertexDataPattern(QSGGeometry::DynamicPattern);
        node->setGeometry(geometry);
        node->setMaterial(new QSGVertexColorMaterial);
        node->setFlags(QSGNode::OwnsGeometry | QSGNode::OwnsMaterial);
    }

    const auto w = static_cast<float>(width()), h = static_cast<float>(height());
    const int capacity = std::max(capacity_, 2);
    const int count = static_cast<int>(std::min<qsizetype>(samples_.size(), capacity));
    QSGGeometry* geometry = node->geometry();
    geometry->allocate(w > 1.0f && h > 1.0f ? count * 6 : 0);
    if (geometry->vertexCount() > 0) {
        QSGGeometry::ColoredPoint2D* v = geometry->vertexDataAsColoredPoint2D();
        const float step = w / static_cast<float>(capacity);
        const float gap = step >= 3.0f ? 1.0f : 0.0f;
        // Vertex colours are premultiplied: solid at the top of a bar, fading towards the baseline.
        const auto channel = [](int c, float a) { return static_cast<uchar>(static_cast<float>(c) * a); };
        const float top = 0.95f, bottom = 0.35f;
        const qsizetype first = samples_.size() - count;
        for (int i = 0; i < count; ++i) {
            const float value = static_cast<float>(std::clamp(samples_[first + i] / scaleMax_, 0.0, 1.0));
            const float x0 = w - static_cast<float>(count - i) * step, x1 = x0 + step - gap;
            const float y0 = h - std::max(1.0f, value * h), y1 = h;
            const uchar tr = channel(color_.red(), top), tg = channel(color_.green(), top), tb = channel(color_.blue(), top),
                        ta = channel(255, top);
            const uchar br = channel(color_.red(), bottom), bg = channel(color_.green(), bottom), bb = channel(color_.blue(), bottom),
                        ba = channel(255, bottom);
            v[0].set(x0, y0, tr, tg, tb, ta);
            v[1].set(x1, y0, tr, tg, tb, ta);
            v[2].set(x0, y1, br, bg, bb, ba);
            v[3].set(x1, y0, tr, tg, tb, ta);
            v[4].set(x1, y1, br, bg, bb, ba);
            v[5].set(x0, y1, br, bg, bb, ba);
            v += 6;
        }
    }
    node->markDirty(QSGNode::DirtyGeometry);
    return node;
}
