#include <memory>

#include <QDebug>
#include <QDir>
#include <QGuiApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QStandardPaths>
#include <QThread>
#include <QWidget>

#include "singleinstance.hpp"

// X11/Windows headers define macros (None, Bool, ...) that clash with Qt,
// so they must come after all Qt includes.
#if defined(Q_OS_WIN)
#include <windows.h>
#elif !defined(Q_OS_MACOS) && defined(DOER_HAS_X11)
#include <X11/Xlib.h>
#endif

static const int CONNECT_TIMEOUT_MS = 500;
static const int CONNECT_RETRY_COUNT = 10;
static const int CONNECT_RETRY_DELAY_MS = 50;
static const qint64 MAX_IPC_MSG_BYTES = 4096;
static const QByteArray RAISE_MSG = QByteArrayLiteral("raise");

static QString resolveRuntimeDir(void)
{
    QString dir;
#if defined(Q_OS_UNIX) && !defined(Q_OS_MACOS)
    dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
#endif
    if (dir.isEmpty()) {
        dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    }
    if (dir.isEmpty()) {
        dir = QDir::tempPath();
    }

    QDir().mkpath(dir);
    return dir;
}

SingleInstance::SingleInstance(const QString &progName, QObject *parent)
    : QObject(parent)
{
    const QString runtimeDir = resolveRuntimeDir();
    const QString lockPath = runtimeDir + QLatin1Char('/') + progName + QStringLiteral(".lock");
    lockFile.reset(new QLockFile(lockPath));
    lockFile->setStaleLockTime(0);

#if defined(Q_OS_WIN)
    // Windows named pipes require a flat name rather than a filesystem path.
    serverName = progName + QLatin1Char('-') + QDir::home().dirName();
#else
    // Keep the Unix domain socket in the per-user runtime/config directory
    // when it fits comfortably within sun_path (104 bytes on macOS, 108 on Linux).
    const QString sockPath = runtimeDir + QLatin1Char('/') + progName + QStringLiteral(".sock");
    if (sockPath.toUtf8().size() < 100) {
        serverName = sockPath;
    } else {
        serverName = progName + QLatin1Char('-') + QDir::home().dirName();
    }
#endif
}

SingleInstance::~SingleInstance(void)
{
    if (server) {
        server->close();
    }
    if (lockFile && lockFile->isLocked()) {
        lockFile->unlock();
    }
}

bool SingleInstance::notifyExistingInstance(const bool sendRaise) const
{
    QByteArray payload;
    if (sendRaise) {
        payload = RAISE_MSG;
        const QByteArray token = qgetenv("XDG_ACTIVATION_TOKEN").trimmed();
        if (!token.isEmpty() && !token.contains('\n') && !token.contains('\r')) {
            payload.append(' ');
            payload.append(token);
        }
        payload.append('\n');
    }

    // Retry briefly in case the primary instance just acquired the lock
    // and has not called QLocalServer::listen() yet.
    for (int attempt = 0; attempt < CONNECT_RETRY_COUNT; ++attempt) {
        QLocalSocket socket;
        socket.connectToServer(serverName);

        if (socket.waitForConnected(CONNECT_TIMEOUT_MS)) {
            if (sendRaise) {
                socket.write(payload);
                socket.waitForBytesWritten(CONNECT_TIMEOUT_MS);
            }
            socket.disconnectFromServer();
            if (socket.state() != QLocalSocket::UnconnectedState) {
                socket.waitForDisconnected(CONNECT_TIMEOUT_MS);
            }
            return true;
        }

        if (attempt + 1 < CONNECT_RETRY_COUNT) {
            QThread::msleep(CONNECT_RETRY_DELAY_MS);
        }
    }

    return false;
}

bool SingleInstance::isAlreadyRunning(const bool raiseExisting)
{
    if (lockFile->isLocked()) {
        return false;
    }

    if (!lockFile->tryLock(0)) {
        if (lockFile->error() == QLockFile::LockFailedError) {
            if (raiseExisting) {
                notifyExistingInstance(true);
            }
            return true;
        }

        // Unexpected lock error (e.g. unwritable directory): fall back to
        // probing whether another instance is already listening.
        qWarning() << "Failed to acquire lock file:" << lockFile->error();
        if (notifyExistingInstance(raiseExisting)) {
            return true;
        }
    }

    // We hold the lock, so any leftover socket file is guaranteed stale.
    QLocalServer::removeServer(serverName);

    server = new QLocalServer(this);
    server->setSocketOptions(QLocalServer::UserAccessOption);

    connect(server, &QLocalServer::newConnection, this, [this]() {
        while (QLocalSocket *client = server->nextPendingConnection()) {
            auto buffer = std::make_shared<QByteArray>();
            auto handled = std::make_shared<bool>(false);

            auto processBuffer = [this, buffer, handled]() {
                if (*handled) {
                    return;
                }

                const int newlineIdx = buffer->indexOf('\n');
                const QByteArray line = (newlineIdx >= 0)
                    ? buffer->left(newlineIdx).trimmed()
                    : buffer->trimmed();

                if (line == RAISE_MSG) {
                    *handled = true;
                    emit activationRequested(QByteArray());
                } else if (line.startsWith(RAISE_MSG)
                           && line.size() > RAISE_MSG.size()
                           && line.at(RAISE_MSG.size()) == ' ') {
                    *handled = true;
                    emit activationRequested(line.mid(RAISE_MSG.size() + 1).trimmed());
                }
            };

            auto readAvailable = [client, buffer, processBuffer]() {
                const qint64 remaining = MAX_IPC_MSG_BYTES - buffer->size();
                if (remaining > 0) {
                    buffer->append(client->read(remaining));
                } else {
                    client->readAll();
                }

                if (buffer->contains('\n')) {
                    processBuffer();
                }
            };

            connect(client, &QLocalSocket::readyRead, this, readAvailable);
            connect(client, &QLocalSocket::disconnected, this, [client, readAvailable, processBuffer]() {
                if (client->bytesAvailable() > 0) {
                    readAvailable();
                }
                processBuffer();
                client->deleteLater();
            });

            if (client->bytesAvailable() > 0) {
                readAvailable();
            }
            if (client->state() == QLocalSocket::UnconnectedState) {
                processBuffer();
                client->deleteLater();
            }
        }
    });

    if (!server->listen(serverName)) {
        qWarning() << "Failed to listen on single-instance socket"
                   << serverName << ":" << server->errorString();
    }

    return false;
}

void SingleInstance::raiseWindow(QWidget *window, const QByteArray &activationToken)
{
    if (!window) {
        return;
    }

#if defined(Q_OS_WIN)
    window->setWindowState((window->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    window->show();

    HWND winId = reinterpret_cast<HWND>(window->effectiveWinId());
    if (winId) {
        SetWindowPos(winId, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetWindowPos(winId, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    }

    window->raise();
    window->activateWindow();
#elif defined(Q_OS_MACOS)
    window->setWindowState((window->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    window->show();
    window->raise();
    window->activateWindow();
#else
    const bool isWayland = QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));

    if (isWayland && !activationToken.isEmpty()) {
        qputenv("XDG_ACTIVATION_TOKEN", activationToken);
    }

    window->setWindowState((window->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    window->show();
    window->raise();
    window->activateWindow();

    if (isWayland && !activationToken.isEmpty()) {
        qunsetenv("XDG_ACTIVATION_TOKEN");
    }

#if defined(DOER_HAS_X11)
    if (QGuiApplication::platformName() == QStringLiteral("xcb")) {
        const WId wid = window->effectiveWinId();
        if (wid > 0) {
            Display *disp = XOpenDisplay(nullptr);
            if (disp) {
                const Atom atom = XInternAtom(disp, "_NET_ACTIVE_WINDOW", True);
                if (atom != None) {
                    XEvent xev = {};
                    xev.xclient.type = ClientMessage;
                    xev.xclient.send_event = True;
                    xev.xclient.message_type = atom;
                    xev.xclient.display = disp;
                    xev.xclient.window = static_cast<Window>(wid);
                    xev.xclient.format = 32;
                    xev.xclient.data.l[0] = 1; // source indication: application
                    xev.xclient.data.l[1] = CurrentTime;

                    XSendEvent(disp, DefaultRootWindow(disp), False,
                               SubstructureRedirectMask | SubstructureNotifyMask, &xev);
                    XFlush(disp);
                }
                XCloseDisplay(disp);
            }
        }
    }
#endif
#endif
}
