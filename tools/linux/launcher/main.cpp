#include "NativeServerPanel.h"
#include <QTabWidget>
#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QInputDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>
#include <QWidget>

class Launcher final : public QWidget
{
public:
    explicit Launcher(const QString &toolsDirectory)
        : tools(QDir(toolsDirectory).absolutePath())
    {
        setWindowTitle("SA:COOP — Linux Launcher");
        resize(800, 640);

        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(24, 24, 24, 24);
        layout->setSpacing(16);

        auto *heading = new QLabel("SA:COOP");
        heading->setStyleSheet(
            "font-size: 32px; font-weight: 700;"
        );

        layout->addWidget(heading);
        layout->addWidget(
            new QLabel("Linux Launcher · v0.7.0 alpha")
        );

        auto *tabs = new QTabWidget;
        auto *gamePage = new QWidget;
        auto *gameLayout = new QVBoxLayout(gamePage);

        serverPanel = new NativeServerPanel(settings);

        tabs->addTab(gamePage, "Game");
        tabs->addTab(serverPanel, "Native Server");

        layout->addWidget(tabs, 1);

        controls = new QWidget;
        auto *controlLayout = new QVBoxLayout(controls);
        controlLayout->setContentsMargins(0, 0, 0, 0);

        auto *configuration = new QGroupBox("Configuration");
        auto *form = new QFormLayout(configuration);

        game = addDirectoryField(
            form,
            "Game directory",
            settings.value("game").toString()
        );

        prefix = addDirectoryField(
            form,
            "Wine prefix",
            settings.value("prefix").toString()
        );

        controlLayout->addWidget(configuration);

        auto *actions = new QHBoxLayout;

        auto *diagnose = new QPushButton("Diagnostics");
        auto *verify = new QPushButton("Verify installation");

        actions->addWidget(diagnose);
        actions->addWidget(verify);

        controlLayout->addLayout(actions);

        auto *management = new QGroupBox("Mod management");
        auto *managementLayout = new QHBoxLayout(management);

        auto *installButton = new QPushButton("Install");
        auto *updateButton = new QPushButton("Update");
        auto *uninstallButton = new QPushButton("Uninstall");
        auto *restoreButton = new QPushButton("Restore");

        managementLayout->addWidget(installButton);
        managementLayout->addWidget(updateButton);
        managementLayout->addWidget(uninstallButton);
        managementLayout->addWidget(restoreButton);

        controlLayout->addWidget(management);

        connect(
            installButton,
            &QPushButton::clicked,
            this,
            [this] { manageArchive(false); }
        );

        connect(
            updateButton,
            &QPushButton::clicked,
            this,
            [this] { manageArchive(true); }
        );

        connect(
            uninstallButton,
            &QPushButton::clicked,
            this,
            [this] {
                if (!validatePaths(false))
                    return;

                maintenance(
                    "Uninstall SA:COOP",
                    "The mod and its player data will be moved "
                    "into a local backup. GTA files are preserved.",
                    {
                        script("uninstall.py"),
                        "--game", game->text()
                    }
                );
            }
        );

        connect(
            restoreButton,
            &QPushButton::clicked,
            this,
            [this] { restoreBackup(); }
        );

        auto *play = new QPushButton("Launch game");
        play->setMinimumHeight(48);
        play->setStyleSheet(
            "font-size: 15px; font-weight: 600;"
        );

        controlLayout->addWidget(play);
        gameLayout->addWidget(controls);

        status = new QLabel("Ready");
        gameLayout->addWidget(status);

        output = new QPlainTextEdit;
        output->setReadOnly(true);
        output->setMaximumBlockCount(5000);
        output->setPlaceholderText(
            "Diagnostics and game output will appear here."
        );

        gameLayout->addWidget(output, 1);

        process.setProcessChannelMode(
            QProcess::MergedChannels
        );

        connect(
            &process,
            &QProcess::readyReadStandardOutput,
            this,
            [this] {
                output->moveCursor(QTextCursor::End);

                output->insertPlainText(
                    QString::fromLocal8Bit(
                        process.readAllStandardOutput()
                    )
                );

                output->moveCursor(QTextCursor::End);
            }
        );

        connect(
            &process,
            &QProcess::finished,
            this,
            [this](int code, QProcess::ExitStatus result) {
                controls->setEnabled(true);

                if (result == QProcess::CrashExit) {
                    status->setText("Process crashed");
                } else {
                    status->setText(
                        QString("Process finished — exit code %1")
                            .arg(code)
                    );
                }
            }
        );

        connect(
            &process,
            &QProcess::errorOccurred,
            this,
            [this](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart) {
                    controls->setEnabled(true);
                    status->setText("Failed to start process");
                    output->appendPlainText(
                        process.errorString()
                    );
                }
            }
        );

        connect(
            diagnose,
            &QPushButton::clicked,
            this,
            [this] {
                if (!validatePaths(false))
                    return;

                QStringList arguments{
                    script("doctor.py"),
                    "--game", game->text(),
                    "--installed"
                };

                if (!prefix->text().isEmpty()) {
                    arguments << "--prefix" << prefix->text();
                }

                execute("python3", arguments);
            }
        );

        connect(
            verify,
            &QPushButton::clicked,
            this,
            [this] {
                if (!validatePaths(false))
                    return;

                execute("python3", {
                    script("verify.py"),
                    "--game", game->text()
                });
            }
        );

        connect(
            play,
            &QPushButton::clicked,
            this,
            [this] {
                if (!validatePaths(true))
                    return;

                execute("bash", {
                    script("run.sh"),
                    game->text(),
                    prefix->text()
                });
            }
        );
    }

protected:
    void closeEvent(QCloseEvent *event) override
    {
        if (serverPanel->running()) {
            QMessageBox::information(
                this,
                "Native server running",
                "Stop the native server before closing the launcher."
            );

            event->ignore();
            return;
        }

        serverPanel->saveSettings();

        if (process.state() != QProcess::NotRunning) {
            QMessageBox::information(
                this,
                "Process running",
                "Close the game or wait for the operation to finish."
            );

            event->ignore();
            return;
        }

        saveSettings();
        event->accept();
    }

private:
    QString tools;

    QSettings settings;
    NativeServerPanel *serverPanel = nullptr;
    QProcess process;

    QWidget *controls = nullptr;
    QLineEdit *game = nullptr;
    QLineEdit *prefix = nullptr;
    QLabel *status = nullptr;
    QPlainTextEdit *output = nullptr;

    QString script(const QString &name) const
    {
        return QDir(tools).filePath(name);
    }

    QLineEdit *addDirectoryField(
        QFormLayout *form,
        const QString &label,
        const QString &initial
    )
    {
        auto *field = new QLineEdit(initial);
        auto *browse = new QPushButton("Browse");

        auto *row = new QHBoxLayout;
        row->addWidget(field, 1);
        row->addWidget(browse);

        form->addRow(label, row);

        connect(
            browse,
            &QPushButton::clicked,
            this,
            [this, field] {
                QString selected =
                    QFileDialog::getExistingDirectory(
                        this,
                        "Select directory",
                        field->text().isEmpty()
                            ? QDir::homePath()
                            : field->text()
                    );

                if (!selected.isEmpty())
                    field->setText(selected);
            }
        );

        return field;
    }

    void maintenance(
        const QString &title,
        const QString &description,
        QStringList arguments
    )
    {
        QMessageBox dialog(this);

        dialog.setWindowTitle(title);
        dialog.setIcon(QMessageBox::Question);
        dialog.setText(description);
        dialog.setInformativeText(
            "Close GTA and its multiplayer server before continuing."
        );

        auto *preview = dialog.addButton(
            "Preview",
            QMessageBox::ActionRole
        );

        auto *apply = dialog.addButton(
            "Apply",
            QMessageBox::AcceptRole
        );

        auto *cancel = dialog.addButton(QMessageBox::Cancel);

        dialog.setDefaultButton(cancel);
        dialog.exec();

        if (dialog.clickedButton() == apply) {
            auto answer = QMessageBox::warning(
                this,
                "Confirm operation",
                "Apply this operation to the selected game directory?",
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No
            );

            if (answer != QMessageBox::Yes)
                return;

            arguments << "--apply";
        } else if (dialog.clickedButton() != preview) {
            return;
        }

        arguments.prepend("-u");

        execute("python3", arguments);
    }

    void manageArchive(bool updating)
    {
        if (!validatePaths(false))
            return;

        const QString archive = QFileDialog::getOpenFileName(
            this,
            "Select SA:COOP release archive",
            settings.value(
                "archiveDirectory",
                QDir::homePath()
            ).toString(),
            "ZIP archives (*.zip)"
        );

        if (archive.isEmpty())
            return;

        settings.setValue(
            "archiveDirectory",
            QFileInfo(archive).absolutePath()
        );

        QStringList arguments{
            script(updating ? "update.py" : "install.py"),
            "--game", game->text(),
            "--archive", archive
        };

        if (!updating) {
            const auto answer = QMessageBox::question(
                this,
                "Existing ASI loader",
                "Does this GTA installation already have "
                "a working ASI loader?",
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No
            );

            if (answer != QMessageBox::Yes)
                return;

            arguments << "--existing-loader";
        }

        maintenance(
            updating ? "Update SA:COOP" : "Install SA:COOP",
            updating
                ? "Update the managed installation and create a backup."
                : "Install SA:COOP while preserving the existing ASI loader.",
            arguments
        );
    }

    void restoreBackup()
    {
        if (!validatePaths(false))
            return;

        const QDir backups(
            QDir(game->text()).filePath(".sa-coop-backups")
        );

        if (QFileInfo(backups.absolutePath()).isSymLink()) {
            QMessageBox::warning(
                this,
                "Backups",
                "Unsafe backup directory."
            );
            return;
        }

        QStringList validBackups;

        const auto entries = backups.entryInfoList(
            QStringList{"backup-*"},
            QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
            QDir::Time
        );

        for (const auto &entry : entries) {
            const QDir backup(entry.absoluteFilePath());

            const QFileInfo plugin(
                backup.filePath("coop.asi")
            );

            const QFileInfo directory(
                backup.filePath("coop")
            );

            const QFileInfo manifest(
                backup.filePath("coop/.sa-coop-linux.json")
            );

            if (
                plugin.isFile() && !plugin.isSymLink()
                && directory.isDir() && !directory.isSymLink()
                && manifest.isFile() && !manifest.isSymLink()
            ) {
                validBackups << entry.fileName();
            }
        }

        if (validBackups.isEmpty()) {
            QMessageBox::information(
                this,
                "Backups",
                "No restorable backups found."
            );
            return;
        }

        bool accepted = false;

        const QString selected = QInputDialog::getItem(
            this,
            "Restore backup",
            "Select a backup:",
            validBackups,
            0,
            false,
            &accepted
        );

        if (!accepted || selected.isEmpty())
            return;

        maintenance(
            "Restore SA:COOP",
            "Restore the selected backup. "
            "Remove the active installation first.",
            {
                script("uninstall.py"),
                "--game", game->text(),
                "--restore", selected
            }
        );
    }

    void saveSettings()
    {
        settings.setValue("game", game->text());
        settings.setValue("prefix", prefix->text());
        settings.sync();
    }

    bool validatePaths(bool requirePrefix)
    {
        if (
            game->text().trimmed().isEmpty()
            || !QDir(game->text()).exists()
        ) {
            QMessageBox::warning(
                this,
                "Invalid directory",
                "Select a valid game directory."
            );

            return false;
        }

        if (
            requirePrefix
            && prefix->text().trimmed().isEmpty()
        ) {
            QMessageBox::warning(
                this,
                "Wine prefix required",
                "Select or enter a Wine prefix directory."
            );

            return false;
        }

        return true;
    }

    void execute(
        const QString &program,
        const QStringList &arguments
    )
    {
        if (process.state() != QProcess::NotRunning)
            return;

        saveSettings();

        output->clear();
        controls->setEnabled(false);
        status->setText("Process running...");

        auto environment = QProcessEnvironment::systemEnvironment();

        if (environment.contains("APPIMAGE")) {
            environment.remove("LD_LIBRARY_PATH");
            environment.remove("QT_PLUGIN_PATH");
            environment.remove("QT_QPA_PLATFORM_PLUGIN_PATH");
            environment.remove("QML2_IMPORT_PATH");
            environment.remove("QML_IMPORT_PATH");
            environment.remove("APPIMAGE");
            environment.remove("APPDIR");
        }

        process.setProcessEnvironment(environment);
        process.setProgram(program);
        process.setArguments(arguments);
        process.start();
    }
};

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    QApplication::setOrganizationName("SACoopLinux");
    QApplication::setApplicationName("Launcher");

    if (app.arguments().size() > 2) {
        QMessageBox::critical(
            nullptr,
            "Invalid arguments",
            "Usage: sa-coop-launcher [tools-directory]"
        );

        return 1;
    }

    const QString tools =
        app.arguments().size() == 2
            ? app.arguments().at(1)
            : QDir(QApplication::applicationDirPath()).filePath(
                QString::fromUtf8(SA_COOP_TOOLS_RELATIVE)
            );

    for (const QString &name : {
        QString("run.sh"),
        QString("doctor.py"),
        QString("verify.py"),
        QString("install.py"),
        QString("update.py"),
        QString("uninstall.py")
    }) {
        if (!QFileInfo(QDir(tools).filePath(name)).isFile()) {
            QMessageBox::critical(
                nullptr,
                "Missing component",
                name
            );

            return 1;
        }
    }

    Launcher launcher(tools);
    launcher.show();

    return app.exec();
}
