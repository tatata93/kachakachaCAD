#pragma once

#include <QCoreApplication>
#include <QDialog>
#include <QEvent>
#include <QObject>

#include <functional>
#include <utility>

// Modeless drawing dialogs can outlive a change of plane. Listen on the
// viewport so changes from the tree, a face and the mode bar follow one path.
class V2PlanePreview final : public QObject {
public:
    static void Notify(QObject& viewport)
    {
        QEvent changed(PlaneChanged());
        QCoreApplication::sendEvent(&viewport, &changed);
    }

    static void Watch(QObject& viewport, QDialog& dialog, std::function<void()> refresh)
    {
        viewport.installEventFilter(new V2PlanePreview(dialog, std::move(refresh)));
    }

private:
    V2PlanePreview(QDialog& dialog, std::function<void()> refresh)
        : QObject(&dialog), dialog_(dialog), refresh_(std::move(refresh)) {}

    static QEvent::Type PlaneChanged()
    {
        static const auto type = static_cast<QEvent::Type>(QEvent::registerEventType());
        return type;
    }

    bool eventFilter(QObject*, QEvent* event) override
    {
        if (event->type() == PlaneChanged() && dialog_.isVisible()) refresh_();
        return false;
    }

    QDialog& dialog_;
    std::function<void()> refresh_;
};
