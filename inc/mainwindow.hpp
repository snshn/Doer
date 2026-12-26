#pragma once

#include <QMainWindow>
#include <QString>
#include <QTimer>

class QSettings;

namespace Ui {
    class MainWindow;
}

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow(void) override;

    void flushState(void);

public slots:
    void quitApplication(void);

protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;

private slots:
    void onCursorPositionChanged(void);
    void onTextChanged(void);

    void saveState(void);
    void exitFullScreen(void);
    void toggleFullScreen(void);

private:
    void applyStyle(void);
    void bindShortcuts(void);
    void loadSettings(void);
    bool writeNotesFile(const QString &text) const;
    void saveStateInternal(bool includeGeometry);

    Ui::MainWindow *ui;
    QSettings *settings = nullptr;
    QString notesFilePath;
    QTimer saveTimer;

    bool ready = false;
    bool textDirty = false;
    bool cursorDirty = false;
    bool initialShow = true;
    bool shuttingDown = false;
};
