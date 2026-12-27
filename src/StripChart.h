#pragma once
// A strip chart drawn on Qt Quick's scene graph: one bar per sample, newest on the right. The
// vertices are rebuilt only when the samples change; nothing is painted on the CPU.

#include <QColor>
#include <QList>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

class StripChart : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QList<qreal> samples READ samples WRITE setSamples NOTIFY samplesChanged)
    Q_PROPERTY(int capacity MEMBER capacity_ NOTIFY styleChanged)       ///< samples across the full width
    Q_PROPERTY(QColor color MEMBER color_ NOTIFY styleChanged)
    Q_PROPERTY(qreal scaleMax READ scaleMax NOTIFY scaleChanged)        ///< top of the axis, a round number

public:
    explicit StripChart(QQuickItem* parent = nullptr);

    QList<qreal> samples() const { return samples_; }
    void setSamples(const QList<qreal>& samples);
    qreal scaleMax() const { return scaleMax_; }

signals:
    void samplesChanged();
    void styleChanged();
    void scaleChanged();

protected:
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData*) override;

private:
    QList<qreal> samples_;
    int capacity_ = 240;
    QColor color_{Qt::white};
    qreal scaleMax_ = 50.0;
};
