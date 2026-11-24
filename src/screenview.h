// Source: original work for Omaneon; draw a screen frame on either Qt Quick backend.
#pragma once

#include <QImage>
#include <QQuickPaintedItem>

class ScreenView : public QQuickPaintedItem
{
    Q_OBJECT
    Q_PROPERTY(QVariant frame READ frame WRITE setFrame NOTIFY frameChanged)
    Q_PROPERTY(double time MEMBER m_time NOTIFY timeChanged)
    Q_PROPERTY(double saturation MEMBER m_saturation NOTIFY saturationChanged)
    Q_PROPERTY(double smoothing MEMBER m_smoothing NOTIFY smoothingChanged)

public:
    explicit ScreenView(QQuickItem *parent = nullptr);
    QVariant frame() const { return m_frame; }
    void setFrame(const QVariant &value);
    void paint(QPainter *painter) override;

signals:
    void frameChanged();
    void timeChanged();
    void saturationChanged();
    void smoothingChanged();

protected:
    void updatePolish() override;

private:
    QImage m_frame;
    QImage m_target;
    QImage m_base;
    QImage m_output;
    double m_time = 0;
    double m_saturation = 1;
    double m_smoothing = 0;
    double m_lastTime = 0;
    double m_transitionTime = 0;
    bool m_targetDirty = false;
};
