// src/editor/SafeTextEdit.cpp
#include "SafeTextEdit.h"
#include <QMimeData>

bool SafePlainTextEdit::canInsertFromMimeData(const QMimeData* source) const {
    return source && !source->formats().isEmpty() && QPlainTextEdit::canInsertFromMimeData(source);
}

void SafePlainTextEdit::insertFromMimeData(const QMimeData* source) {
    if (!source || source->formats().isEmpty()) return;
    QPlainTextEdit::insertFromMimeData(source);
}

bool SafeTextEdit::canInsertFromMimeData(const QMimeData* source) const {
    return source && !source->formats().isEmpty() && QTextEdit::canInsertFromMimeData(source);
}

void SafeTextEdit::insertFromMimeData(const QMimeData* source) {
    if (!source || source->formats().isEmpty()) return;
    QTextEdit::insertFromMimeData(source);
}
