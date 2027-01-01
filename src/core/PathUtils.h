#pragma once

#include <QDir>
#include <QString>

namespace PathUtils {

inline Qt::CaseSensitivity caseSensitivity() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    return Qt::CaseInsensitive;
#else
    return Qt::CaseSensitive;
#endif
}

inline QString clean(const QString& path) {
    return QDir::cleanPath(path).replace(QLatin1Char('\\'), QLatin1Char('/'));
}

inline QString normalizedKey(const QString& path) {
    QString key = clean(path);
    if (caseSensitivity() == Qt::CaseInsensitive) key = key.toLower();
    return key;
}

inline bool equal(const QString& first, const QString& second) {
    return clean(first).compare(clean(second), caseSensitivity()) == 0;
}

inline bool startsWith(const QString& path, const QString& prefix) {
    return clean(path).startsWith(clean(prefix), caseSensitivity());
}

inline bool isInside(const QString& path, const QString& root, bool allowEqual = true) {
    const QString cleanPath = clean(path);
    const QString cleanRoot = clean(root);
    if (cleanPath.isEmpty() || cleanRoot.isEmpty()) return false;
    if (cleanPath.compare(cleanRoot, caseSensitivity()) == 0) return allowEqual;
    const QString prefix = cleanRoot.endsWith(QLatin1Char('/'))
                               ? cleanRoot
                               : cleanRoot + QLatin1Char('/');
    return cleanPath.startsWith(prefix, caseSensitivity());
}

} // namespace PathUtils
