#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QSignalSpy>
#include <QString>
#include <QThread>
#include <functional>

namespace TestUtils {

inline void setIsolatedHome(const QString& path) {
    qputenv("HOME", QDir::cleanPath(path).toUtf8());
    qputenv("USERPROFILE", QDir::cleanPath(path).toUtf8());
    qputenv("XDG_CONFIG_HOME", QDir(path).filePath(".config").toUtf8());
    qputenv("AIDE_CONFIG_HOME", QDir(path).filePath(".aide").toUtf8());
}

inline bool writeFile(const QString& path, const QByteArray& content) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(content) == content.size();
}

inline QByteArray readFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

inline bool waitUntil(const std::function<bool()>& condition, int timeoutMs = 10000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return condition();
}

inline bool waitForSignal(QSignalSpy& spy, int timeoutMs = 10000) {
    if (!spy.isEmpty()) return true;
    return spy.wait(timeoutMs);
}

class EnvironmentGuard {
public:
    explicit EnvironmentGuard(const QByteArray& name)
        : m_name(name), m_hadValue(qEnvironmentVariableIsSet(name.constData())),
          m_value(qgetenv(name.constData())) {}
    ~EnvironmentGuard() {
        if (m_hadValue) qputenv(m_name.constData(), m_value);
        else qunsetenv(m_name.constData());
    }
    void set(const QByteArray& value) { qputenv(m_name.constData(), value); }
    void unset() { qunsetenv(m_name.constData()); }

private:
    QByteArray m_name;
    bool m_hadValue;
    QByteArray m_value;
};

} // namespace TestUtils
