// Auto-rotate (docs/system-app.md Q7): the accelerometer (SC7A20, mainline st_accel, IIO sysfs) decides the system
// rotation while auto-rotate is on. Phone model (the owner 2026-12-13): on = follow the device, off = keep the current
// orientation. A worker thread reads the sensor every 0.5 s only while auto-rotate is on (each sysfs read wakes the
// sensor for 2 samples: 20 ms at the 100 Hz the udev rule sets); a rotation after 3 matching reads (~1.5 s).
// Upside down and a device lying flat change nothing. Suspend stops the thread's sleeps with the rest of the system.
#pragma once

#include <QObject>
#include <QString>
#include <condition_variable>
#include <mutex>
#include <thread>

class AutoRotate : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)

public:
    explicit AutoRotate(QObject *parent = nullptr);
    ~AutoRotate() override;
    bool available() const { return !m_dir.isEmpty(); }
    bool enabled() const { return m_enabled; }
    void setEnabled(bool on);
    // einkd's current rotation (overlay b6Rotation): a manual change resets the count
    Q_INVOKABLE void setCurrent(int rotation);

    // gravity in device coordinates (x right, y up in portrait, z out of the screen; upright portrait: y > 0)
    // -> EINKD_ROT_UPRIGHT / CW (keys left) / CCW (keys right), or -1 (flat, upside down, between two)
    static int classify(double x, double y, double z);

signals:
    void enabledChanged();
    void rotateRequested(int rotation);

private:
    void run();
    bool read(double v[3]) const;
    void result(int orientation);

    QString m_dir;                 // IIO device directory of the accelerometer ("" = none)
    QString m_stateFile;           // exists = on (survives restarts)
    double m_matrix[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};   // mount_matrix (sensor -> device)
    int m_intervalMs = 500, m_needed = 3;
    bool m_enabled = false;
    int m_current = 0, m_candidate = -1, m_count = 0;

    std::thread m_thread;
    std::mutex m_mx;
    std::condition_variable m_cv;
    bool m_run = false, m_quit = false;
};
