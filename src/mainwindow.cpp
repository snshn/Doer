#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSettings>
#include <QShowEvent>
#include <QTextCursor>
#include <QTextDocument>

#include "mainwindow.hpp"
#include "ui_mainwindow.h"

// Write state to disk at most once per this interval while editing
static const int SAVE_INTERVAL_MS = 1000;

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent), ui(new Ui::MainWindow)
{
    ui->setupUi(this);

    saveTimer.setSingleShot(true);
    saveTimer.setInterval(SAVE_INTERVAL_MS);
    connect(&saveTimer, &QTimer::timeout, this, &MainWindow::saveState);

    connect(ui->textArea, &QPlainTextEdit::cursorPositionChanged,
            this, &MainWindow::onCursorPositionChanged);
    connect(ui->textArea, &QPlainTextEdit::textChanged,
            this, &MainWindow::onTextChanged);

    loadSettings();

    setMinimumSize(240, 360);
    setWindowIcon(QIcon(QString::fromLatin1(":/images/" PROG_NAME ".svg")));

    applyStyle();
    ui->textArea->setFrameStyle(QFrame::NoFrame);

    bindShortcuts();

    ready = true;
}

MainWindow::~MainWindow(void)
{
    delete ui;
}

void MainWindow::applyStyle(void)
{
    QString styleSheet;

    QFile styleFile(QString::fromLatin1(":/stylesheets/" PROG_NAME ".qss"));
    if (styleFile.open(QFile::ReadOnly)) {
        styleSheet = QString::fromUtf8(styleFile.readAll());
    }

    const QFileInfo settingsFileInfo(settings->fileName());
    QFile customStyleFile(settingsFileInfo.absolutePath()
                          + QLatin1Char('/')
                          + QString::fromLatin1(PROG_NAME ".qss"));
    if (customStyleFile.open(QFile::ReadOnly)) {
        styleSheet += QString::fromUtf8(customStyleFile.readAll());
    }

    ui->textArea->setStyleSheet(styleSheet);
}

bool MainWindow::writeNotesFile(const QString &text) const
{
    const QFileInfo notesInfo(notesFilePath);
    QDir().mkpath(notesInfo.absolutePath());

    QSaveFile file(notesFilePath);
    if (!file.open(QIODevice::WriteOnly)) {
        qWarning() << "Failed to open notes file for writing:"
                   << notesFilePath << file.errorString();
        return false;
    }

    const QByteArray utf8 = text.toUtf8();
    if (file.write(utf8) != utf8.size()) {
        qWarning() << "Failed to write notes file:"
                   << notesFilePath << file.errorString();
        file.cancelWriting();
        return false;
    }

    if (!file.commit()) {
        qWarning() << "Failed to commit notes file:"
                   << notesFilePath << file.errorString();
        return false;
    }

    return true;
}

void MainWindow::loadSettings(void)
{
    // Parented to this window, so it is cleaned up automatically
    settings = new QSettings(QSettings::IniFormat,
                             QSettings::UserScope,
                             QString::fromLatin1(PROG_NAME),
                             QString::fromLatin1(PROG_NAME),
                             this);

    const QFileInfo settingsInfo(settings->fileName());
    notesFilePath = settingsInfo.absolutePath()
                    + QLatin1Char('/')
                    + QStringLiteral("notes.txt");

    QFile notesFile(notesFilePath);
    if (notesFile.exists()) {
        if (notesFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            ui->textArea->setPlainText(QString::fromUtf8(notesFile.readAll()));
        } else {
            qWarning() << "Failed to open notes file for reading:"
                       << notesFilePath << notesFile.errorString();
        }
    } else if (settings->contains(QStringLiteral("text"))) {
        // One-time migration from legacy doer.ini text key to plain UTF-8 notes.txt
        const QString legacyText = settings->value(QStringLiteral("text")).toString();
        ui->textArea->setPlainText(legacyText);
        if (writeNotesFile(legacyText)) {
            settings->remove(QStringLiteral("text"));
            settings->sync();
        }
    }

    if (settings->contains(QStringLiteral("geometry"))) {
        restoreGeometry(QByteArray::fromHex(settings->value(QStringLiteral("geometry")).toByteArray()));
    }

    if (settings->contains(QStringLiteral("cursor"))) {
        const int maxPos = qMax(0, ui->textArea->document()->characterCount() - 1);
        const int anchor = qBound(0, settings->value(QStringLiteral("cursor")).toInt(), maxPos);
        QTextCursor newCursor = ui->textArea->textCursor();
        newCursor.setPosition(anchor);

        if (settings->contains(QStringLiteral("cursor_end"))) {
            const int pos = qBound(0, settings->value(QStringLiteral("cursor_end")).toInt(), maxPos);
            newCursor.setPosition(pos, QTextCursor::KeepAnchor);
        }

        ui->textArea->setTextCursor(newCursor);
    }
}

void MainWindow::bindShortcuts(void)
{
    struct Binding {
        QKeySequence key;
        void (MainWindow::*slot)(void);
    };

    const Binding bindings[] = {
        { QKeySequence(QStringLiteral("Ctrl+F")), &MainWindow::toggleFullScreen },
        { QKeySequence(Qt::Key_F11),              &MainWindow::toggleFullScreen },
        { QKeySequence(Qt::Key_Escape),           &MainWindow::exitFullScreen   },
        { QKeySequence(QStringLiteral("Ctrl+Q")), &MainWindow::quitApplication  },
    };

    for (const auto &b : bindings) {
        QAction *action = new QAction(this);
        action->setShortcut(b.key);
        addAction(action);
        connect(action, &QAction::triggered, this, b.slot);
    }
}

void MainWindow::exitFullScreen(void)
{
    setWindowState(windowState() & ~Qt::WindowFullScreen);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    quitApplication();

    QMainWindow::closeEvent(event);
}

void MainWindow::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);

    if (initialShow) {
        initialShow = false;
        ui->textArea->ensureCursorVisible();
    }
}

// Both handlers only mark state as changed and arm the timer: no disk I/O here.
// The timer is not restarted if already running, so continuous typing still
// gets saved every SAVE_INTERVAL_MS (throttle, not debounce).

void MainWindow::onCursorPositionChanged(void)
{
    if (ready) {
        cursorDirty = true;
        if (!saveTimer.isActive()) {
            saveTimer.start();
        }
    }
}

void MainWindow::onTextChanged(void)
{
    if (ready) {
        textDirty = true;
        if (!saveTimer.isActive()) {
            saveTimer.start();
        }
    }
}

void MainWindow::saveState(void)
{
    saveStateInternal(false);
}

void MainWindow::flushState(void)
{
    saveTimer.stop();
    saveStateInternal(true);
}

void MainWindow::saveStateInternal(const bool includeGeometry)
{
    if (textDirty) {
        if (writeNotesFile(ui->textArea->toPlainText())) {
            textDirty = false;
        }
    }

    bool settingsChanged = false;
    if (cursorDirty || includeGeometry) {
        const QTextCursor cursor = ui->textArea->textCursor();
        settings->setValue(QStringLiteral("cursor"), cursor.anchor());
        settings->setValue(QStringLiteral("cursor_end"), cursor.position());
        cursorDirty = false;
        settingsChanged = true;
    }

    if (includeGeometry) {
        settings->setValue(QStringLiteral("geometry"), QString::fromLatin1(saveGeometry().toHex()));
        settingsChanged = true;
    }

    if (settingsChanged) {
        settings->sync();
    }
}

void MainWindow::quitApplication(void)
{
    if (shuttingDown) {
        return;
    }
    shuttingDown = true;

    flushState();
    QApplication::quit();
}

void MainWindow::toggleFullScreen(void)
{
    setWindowState(windowState() ^ Qt::WindowFullScreen);
}
