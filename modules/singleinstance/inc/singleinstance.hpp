#pragma once

#include <memory>

#include <QByteArray>
#include <QObject>
#include <QString>

class QLocalServer;
class QLockFile;
class QWidget;

class SingleInstance : public QObject
{
    Q_OBJECT

public:
    explicit SingleInstance(const QString &progName, QObject *parent = nullptr);
    ~SingleInstance(void) override;

    bool isAlreadyRunning(bool raiseExisting = true);
    static void raiseWindow(QWidget *window, const QByteArray &activationToken = QByteArray());

signals:
    void activationRequested(const QByteArray &activationToken);

private:
    bool notifyExistingInstance(bool sendRaise) const;

    QString serverName;
    std::unique_ptr<QLockFile> lockFile;
    QLocalServer *server = nullptr;
};
