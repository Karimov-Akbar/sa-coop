#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTextCursor>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <memory>

class NativeServerPanel final : public QWidget
{
public:
    explicit NativeServerPanel(QSettings &settings, QWidget *parent = nullptr)
        : QWidget(parent), settings(settings)
    {
        auto *layout = new QVBoxLayout(this);

        layout->addWidget(new QLabel(
            "Host a native Linux server without Wine."
        ));

        fields = new QWidget;
        auto *form = new QFormLayout(fields);

        QString defaultBinary = QDir(
            QCoreApplication::applicationDirPath()
        ).filePath("coop-server");

        if (!QFileInfo(defaultBinary).isExecutable())
            defaultBinary = QStandardPaths::findExecutable("coop-server");

        executable = addPath(
            form,
            "Server executable",
            qEnvironmentVariableIsSet("APPIMAGE")
                ? QDir(QCoreApplication::applicationDirPath()).filePath("coop-server")
                : settings.value("server/executable", defaultBinary).toString(),
            false
        );

        data = addPath(
            form,
            "Data directory",
            settings.value(
                "server/data",
                QStandardPaths::writableLocation(
                    QStandardPaths::AppLocalDataLocation
                ) + "/native-server"
            ).toString(),
            true
        );

        name = new QLineEdit(
            settings.value("server/name", "SA:COOP Linux Server").toString()
        );

        host = new QLineEdit(
            settings.value("server/host").toString()
        );
        host->setPlaceholderText("Optional host nickname");

        password = new QLineEdit;
        password->setEchoMode(QLineEdit::Password);

        port = new QSpinBox;
        port->setRange(1024, 65535);
        port->setValue(settings.value("server/port", 7788).toInt());

        form->addRow("Server name", name);
        form->addRow("UDP port", port);
        form->addRow("Host nickname", host);
        form->addRow("Password", password);

        layout->addWidget(fields);

        auto *notice = new QLabel(
            "Two players. Internet discovery disabled. "
            "The server may accept connections from your local network."
        );

        notice->setWordWrap(true);
        layout->addWidget(notice);

        auto *buttons = new QHBoxLayout;

        startButton = new QPushButton("Start server");
        stopButton = new QPushButton("Stop server");

        startButton->setMinimumHeight(40);
        stopButton->setMinimumHeight(40);
        stopButton->setEnabled(false);

        buttons->addWidget(startButton);
        buttons->addWidget(stopButton);
        layout->addLayout(buttons);

        status = new QLabel("Server stopped");
        status->setWordWrap(true);
        layout->addWidget(status);

        output = new QPlainTextEdit;
        output->setReadOnly(true);
        output->setMaximumBlockCount(5000);
        output->setPlaceholderText(
            "Native server output will appear here."
        );

        layout->addWidget(output, 1);

        process.setProcessChannelMode(QProcess::MergedChannels);

        connect(startButton, &QPushButton::clicked,
            this, [this] { startServer(); });

        connect(stopButton, &QPushButton::clicked,
            this, [this] { stopServer(); });

        connect(&process, &QProcess::readyReadStandardOutput,
            this, [this] { readOutput(); });

        connect(&process, &QProcess::stateChanged,
            this, [this](QProcess::ProcessState state) {
                const bool idle = state == QProcess::NotRunning;
                fields->setEnabled(idle);
                startButton->setEnabled(idle);
                stopButton->setEnabled(state == QProcess::Running);
            });

        connect(&process, &QProcess::started,
            this, [this] {
                status->setText(
                    QString("Server process running. Join 127.0.0.1:%1 in F9.")
                        .arg(port->value())
                );
            });

        connect(&process, &QProcess::finished,
            this, [this](int code, QProcess::ExitStatus result) {
                readOutput();
                stopTimer.stop();
                lock.reset();

                status->setText(
                    result == QProcess::NormalExit
                        ? QString("Server stopped — exit code %1").arg(code)
                        : QString("Server process crashed")
                );
            });

        connect(&process, &QProcess::errorOccurred,
            this, [this](QProcess::ProcessError error) {
                output->appendPlainText(process.errorString());

                if (error == QProcess::FailedToStart) {
                    stopTimer.stop();
                    lock.reset();
                    status->setText("Failed to start native server");
                }
            });

        stopTimer.setSingleShot(true);

        connect(&stopTimer, &QTimer::timeout,
            this, [this] {
                if (running()) {
                    status->setText(
                        "Server is still shutting down. Check its console."
                    );
                    stopButton->setEnabled(true);
                }
            });
    }

    bool running() const
    {
        return process.state() != QProcess::NotRunning;
    }

    void saveSettings()
    {
        if (!qEnvironmentVariableIsSet("APPIMAGE"))
            settings.setValue("server/executable", executable->text());
        settings.setValue("server/data", data->text());
        settings.setValue("server/name", name->text());
        settings.setValue("server/host", host->text());
        settings.setValue("server/port", port->value());
        settings.sync();
    }

private:
    QSettings &settings;

    QProcess process;
    QTimer stopTimer;
    std::unique_ptr<QLockFile> lock;

    QWidget *fields = nullptr;

    QLineEdit *executable = nullptr;
    QLineEdit *data = nullptr;
    QLineEdit *name = nullptr;
    QLineEdit *host = nullptr;
    QLineEdit *password = nullptr;

    QSpinBox *port = nullptr;

    QPushButton *startButton = nullptr;
    QPushButton *stopButton = nullptr;

    QLabel *status = nullptr;
    QPlainTextEdit *output = nullptr;

    QLineEdit *addPath(
        QFormLayout *form,
        const QString &label,
        const QString &initial,
        bool directory
    )
    {
        auto *field = new QLineEdit(initial);
        auto *browse = new QPushButton("Browse");
        auto *row = new QHBoxLayout;

        row->addWidget(field, 1);
        row->addWidget(browse);

        form->addRow(label, row);

        connect(browse, &QPushButton::clicked,
            this, [this, field, directory] {
                QString selected;

                if (directory) {
                    selected = QFileDialog::getExistingDirectory(
                        this, "Select data directory", field->text()
                    );
                } else {
                    selected = QFileDialog::getOpenFileName(
                        this, "Select native server", field->text()
                    );
                }

                if (!selected.isEmpty())
                    field->setText(selected);
            });

        return field;
    }

    static bool validIniValue(const QString &value)
    {
        return !value.contains(QChar(0))
            && !value.contains(QChar(10))
            && !value.contains(QChar(13))
            && !value.contains("#")
            && !value.contains(";");
    }

    void fail(const QString &message)
    {
        lock.reset();

        QMessageBox::warning(
            this, "Native server", message
        );
    }

    void readOutput()
    {
        output->moveCursor(QTextCursor::End);

        output->insertPlainText(
            QString::fromUtf8(process.readAllStandardOutput())
        );

        output->moveCursor(QTextCursor::End);
    }

    void startServer()
    {
        if (running())
            return;

        const QFileInfo binary(executable->text().trimmed());

        if (!binary.isFile() || !binary.isExecutable()) {
            fail("Select a valid native server executable.");
            return;
        }

        const QString serverName = name->text().trimmed();
        const QString hostName = host->text().trimmed();
        const QString secret = password->text().trimmed();

        if (serverName.isEmpty()
            || !validIniValue(serverName)
            || !validIniValue(hostName)
            || !validIniValue(secret)) {
            fail("Invalid server configuration.");
            return;
        }

        const QString requestedData = data->text().trimmed();

        if (requestedData.isEmpty()
            || !QDir().mkpath(requestedData)) {
            fail("Could not create the server data directory.");
            return;
        }

        const QString dataPath =
            QFileInfo(requestedData).canonicalFilePath();

        if (dataPath.isEmpty()) {
            fail("Invalid server data directory.");
            return;
        }

        const QDir directory(dataPath);

        lock = std::make_unique<QLockFile>(
            directory.filePath(".launcher-server.lock")
        );

        lock->setStaleLockTime(0);

        if (!lock->tryLock(0)) {
            fail("Another launcher is using this data directory.");
            return;
        }

        const QString configPath =
            directory.filePath("launcher-server.ini");

        if (QFileInfo(configPath).isSymLink()) {
            fail("Unsafe server configuration path.");
            return;
        }

        QString contents =
            "[server]\n"
            "name = " + serverName + "\n"
            "port = " + QString::number(port->value()) + "\n"
            "max_players = 2\n"
            "password = " + secret + "\n"
            "host = " + hostName + "\n"
            "friendly_fire = 0\n"
            "partner_teleport = 1\n"
            "shared_life = 0\n"
            "partner_cheats = 1\n"
            "internet = 0\n"
            "turn =\n";

        QSaveFile config(configPath);

        if (!config.open(QIODevice::WriteOnly)) {
            fail(config.errorString());
            return;
        }

        if (!config.setPermissions(
            QFileDevice::ReadOwner | QFileDevice::WriteOwner
        )) {
            config.cancelWriting();
            fail("Could not secure server configuration permissions.");
            return;
        }

        const QByteArray bytes = contents.toUtf8();

        if (config.write(bytes) != bytes.size() || !config.commit()) {
            fail("Could not save server configuration.");
            return;
        }

        saveSettings();

        output->clear();
        status->setText("Starting native server...");

        process.setWorkingDirectory(dataPath);
        process.setProgram(binary.absoluteFilePath());

        process.setArguments({
            "--config", configPath,
            "--data", dataPath,
            "--port", QString::number(port->value())
        });

        process.start();
    }

    void stopServer()
    {
        if (process.state() != QProcess::Running)
            return;

        status->setText("Stopping native server...");
        stopButton->setEnabled(false);

        process.terminate();
        stopTimer.start(10000);
    }
};
