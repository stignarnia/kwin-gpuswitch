/*
    SPDX-FileCopyrightText: 2026 stignarnia

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <kwin/plugin.h>

#include <KSharedConfig>

#include <QDBusArgument>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTimer>

namespace KWin
{

class RenderDevice;

struct GpuInfo
{
    QString pciAddress;
    QString vendor;
    QString node;
};

class GpuSwitch : public Plugin
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.KWin.GpuSwitch")
    Q_PROPERTY(QString Current READ current)
    Q_PROPERTY(QList<KWin::GpuInfo> Gpus READ gpus)
    Q_PROPERTY(bool AutoSwitch READ autoSwitch WRITE setAutoSwitch)

public:
    GpuSwitch();
    ~GpuSwitch() override;

    QString current() const;
    QList<GpuInfo> gpus() const;
    bool autoSwitch() const;
    void setAutoSwitch(bool enabled);

public Q_SLOTS:
    Q_SCRIPTABLE bool SwitchTo(const QString &gpu);

Q_SIGNALS:
    Q_SCRIPTABLE void Switched(const QString &gpu, const QString &reason);

private:
    RenderDevice *resolve(const QString &gpu) const;
    bool switchTo(RenderDevice *target, const QString &reason);
    void noteRunningApps();
    void updateApps();
    void restartApps(const QStringList &apps);

    void loadConfig();
    void handleConfigFileEvent();
    void scheduleEvaluation();
    void evaluate();
    RenderDevice *autoTarget(QString *why) const;
    RenderDevice *fallbackDevice() const;
    QString outputSignature() const;

    bool m_active = false;

    KSharedConfigPtr m_config;
    QString m_configPath;
    QDateTime m_configModified;
    QFileSystemWatcher m_configWatcher;
    bool m_autoSwitch = true;
    QString m_fallbackGpu;

    QTimer m_settleTimer;
    bool m_manualOverride = false;
    RenderDevice *m_manualTarget = nullptr;
    QString m_overrideSignature;

    QStringList m_restartApps;
    QHash<QString, RenderDevice *> m_appDevices;
    QElapsedTimer m_lastRestart;
    QTimer m_restartTimer;
};

} // namespace KWin

Q_DECLARE_METATYPE(KWin::GpuInfo)

QDBusArgument &operator<<(QDBusArgument &argument, const KWin::GpuInfo &info);
const QDBusArgument &operator>>(const QDBusArgument &argument, KWin::GpuInfo &info);
