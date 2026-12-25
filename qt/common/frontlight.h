// Frontlight singleton (QML: Frontlight) of the shared module B6Ui. Env (tests): B6_LIGHT, B6LIGHT_STATE.
#pragma once
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtQml/qqmlregistration.h>

class Frontlight : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool on READ on NOTIFY changed)
    Q_PROPERTY(int level READ level NOTIFY changed)          // 0..100 %
    Q_PROPERTY(int warmth READ warmth NOTIFY changed)        // 0 cold .. 100 warm
    Q_PROPERTY(QString preset READ preset NOTIFY changed)    // day, evening, night, custom or ""

public:
    explicit Frontlight(QObject *parent = nullptr);
    bool on() const { return m_on; }
    int level() const { return m_level; }
    int warmth() const { return m_warmth; }
    QString preset() const { return m_preset; }

    Q_INVOKABLE void read();
    Q_INVOKABLE void toggle();
    Q_INVOKABLE void setLevel(int level);                    // 0 = off
    Q_INVOKABLE void setWarmth(int warmth);
    Q_INVOKABLE void setPreset(const QString &name);

signals:
    void changed();

private:
    void run(const QStringList &args);
    void lightSet(int level, int warmth);
    bool m_on = false;
    int m_level = 21, m_warmth = 50;
    QString m_preset;
    bool m_busy = false;                                     // b6light runs
    QList<QStringList> m_queue;                              // calls waiting for its end
};
