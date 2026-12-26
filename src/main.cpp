#include <QApplication>
#include <QDebug>
#ifndef QT_NO_SESSIONMANAGER
#include <QSessionManager>
#endif

#if defined(Q_OS_UNIX)
#include <csignal>
#include <fcntl.h>
#include <functional>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

#include <QEvent>
#include <QSocketNotifier>
#endif

#include "mainwindow.hpp"
#include "singleinstance.hpp"

#if defined(Q_OS_UNIX)
static int signalFd[2] = { -1, -1 };

static void unixSignalHandler(int signum)
{
    // Async-signal-safe: only write the signal number into the self-pipe.
    const ssize_t ignored = ::write(signalFd[0], &signum, sizeof(signum));
    (void)ignored;
}

static void cleanupUnixSignalHandlers(void)
{
    const int signalsToReset[] = { SIGHUP, SIGINT, SIGTERM };
    for (int sig : signalsToReset) {
        std::signal(sig, SIG_DFL);
    }

    for (int i = 0; i < 2; ++i) {
        if (signalFd[i] >= 0) {
            ::close(signalFd[i]);
            signalFd[i] = -1;
        }
    }
}

static bool setupUnixSignalHandlers(void)
{
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, signalFd) != 0) {
        return false;
    }

    for (int i = 0; i < 2; ++i) {
        ::fcntl(signalFd[i], F_SETFD, FD_CLOEXEC);
        const int flags = ::fcntl(signalFd[i], F_GETFL, 0);
        if (flags != -1) {
            ::fcntl(signalFd[i], F_SETFL, flags | O_NONBLOCK);
        }
    }

    // Ignore SIGPIPE so a dropped IPC peer never terminates the process.
    std::signal(SIGPIPE, SIG_IGN);

    struct sigaction sa = {};
    sa.sa_handler = unixSignalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;

    // Only intercept graceful termination signals; leave fatal crash signals
    // (SIGSEGV, SIGABRT, SIGBUS, etc.) at their OS defaults.
    const int signalsToHandle[] = { SIGHUP, SIGINT, SIGTERM };
    for (int sig : signalsToHandle) {
        if (::sigaction(sig, &sa, nullptr) != 0) {
            cleanupUnixSignalHandlers();
            return false;
        }
    }

    return true;
}

// Intercepts QEvent::SockAct directly to avoid Qt 5.15's QSocketNotifier::activated
// overload + QPrivateSignal mismatch with qOverload across Qt 5 and Qt 6.
class UnixSignalNotifier : public QSocketNotifier
{
public:
    UnixSignalNotifier(int fd, std::function<void()> callback, QObject *parent = nullptr)
        : QSocketNotifier(fd, QSocketNotifier::Read, parent),
          onActivated(std::move(callback))
    {
    }

protected:
    bool event(QEvent *e) override
    {
        if (e->type() == QEvent::SockAct) {
            setEnabled(false);
            if (onActivated) {
                onActivated();
            }
            return true;
        }
        return QSocketNotifier::event(e);
    }

private:
    std::function<void()> onActivated;
};
#endif

int main(int argc, char *argv[])
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 6, 0) && QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    // Account for running on high-DPI displays
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif

    QApplication app(argc, argv);

    const QString progName = QString::fromLatin1(PROG_NAME);

    QApplication::setApplicationName(progName);
    QApplication::setApplicationDisplayName(QStringLiteral("Doer"));
    QApplication::setApplicationVersion(QString::fromLatin1(VERSION));
    QApplication::setOrganizationDomain(QStringLiteral("y2z.github.io"));
    QApplication::setOrganizationName(QStringLiteral("Y2Z"));
#if QT_VERSION >= QT_VERSION_CHECK(5, 7, 0)
    // Match doer.desktop on Wayland so dock icon, grouping, and activation work.
    QGuiApplication::setDesktopFileName(progName);
#endif

    SingleInstance singleInstance(progName);
    if (singleInstance.isAlreadyRunning(true)) {
        return 0;
    }

    MainWindow mainWindow;

    QObject::connect(&singleInstance, &SingleInstance::activationRequested,
                     &mainWindow, [&mainWindow](const QByteArray &activationToken) {
        SingleInstance::raiseWindow(&mainWindow, activationToken);
    });

#ifndef QT_NO_SESSIONMANAGER
    QObject::connect(&app, &QGuiApplication::commitDataRequest,
                     &mainWindow, [&mainWindow](QSessionManager &) {
        mainWindow.flushState();
    });
#endif

#if defined(Q_OS_UNIX)
    int exitSignal = 0;
    if (setupUnixSignalHandlers()) {
        new UnixSignalNotifier(signalFd[1], [&mainWindow, &exitSignal]() {
            int signum = 0;
            if (::read(signalFd[1], &signum, sizeof(signum)) == sizeof(signum)) {
                exitSignal = signum;
                qDebug() << "Terminated with signal" << signum;
            }
            mainWindow.quitApplication();
        }, &app);
    }
#endif

    mainWindow.show();

    const int ret = app.exec();

#if defined(Q_OS_UNIX)
    cleanupUnixSignalHandlers();
    if (exitSignal != 0) {
        return 128 + exitSignal;
    }
#endif

    return ret;
}
