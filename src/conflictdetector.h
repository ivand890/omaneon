#pragma once
#include <QJsonArray>
#include <QObject>
#include <QTimer>

class ConflictDetector : public QObject
{
    Q_OBJECT
public:
    explicit ConflictDetector(const QString &procRoot = "/proc", QObject *parent = nullptr);
    static QJsonArray scan(const QString &procRoot);
    QJsonArray conflicts() const { return m_conflicts; }
    void refresh();
    void setProcRoot(const QString &root)
    {
        m_root = root;
        refresh();
    }
private:
    QString m_root;
    QJsonArray m_conflicts;
    QTimer m_timer;
};
