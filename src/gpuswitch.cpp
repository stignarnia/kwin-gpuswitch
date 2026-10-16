/*
    SPDX-FileCopyrightText: 2026 stignarnia

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "gpuswitch.h"

#include <kwin/compositor.h>
#include <kwin/core/backendoutput.h>
#include <kwin/core/drmdevice.h>
#include <kwin/core/gpumanager.h>
#include <kwin/core/outputbackend.h>
#include <kwin/core/renderdevice.h>
#include <kwin/main.h>
#include <kwin/wayland/clientconnection.h>
#include <kwin/wayland/display.h>
#include <kwin/wayland_server.h>
#include <kwin/workspace.h>

#include <KConfigGroup>

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QStandardPaths>

#include <sys/stat.h>
#include <unistd.h>
#include <xf86drm.h>

Q_LOGGING_CATEGORY(KWIN_GPUSWITCH, "kwin_gpuswitch", QtInfoMsg)

namespace KWin
{

namespace
{

constexpr uint16_t s_vendorAmd = 0x1002;
constexpr uint16_t s_vendorIntel = 0x8086;
constexpr uint16_t s_vendorNvidia = 0x10de;

constexpr int s_defaultSettleDelayMs = 1500;
constexpr qint64 s_shellRestartSpacingMs = 31000;
const QString s_configName = QStringLiteral("kwingpuswitchrc");

// Compositor::m_primaryDevice is protected. A pointer-to-member taken through a
// derived class gives access to it on any Compositor instance.
struct CompositorAccess : Compositor
{
    using Compositor::m_primaryDevice;
};
constexpr RenderDevice *Compositor::*s_primaryDevice = &CompositorAccess::m_primaryDevice;

QString pciAddress(const RenderDevice *device)
{
    DrmDevice *drm = device->drmDevice();
    if (!drm || !drm->libdrmDevice() || drm->libdrmDevice()->bustype != DRM_BUS_PCI) {
        return QString();
    }
    const drmPciBusInfo *bus = drm->libdrmDevice()->businfo.pci;
    return QString::asprintf("%04x:%02x:%02x.%x", bus->domain, bus->bus, bus->dev, bus->func);
}

QString vendorName(const RenderDevice *device)
{
    DrmDevice *drm = device->drmDevice();
    if (!drm) {
        return QStringLiteral("software");
    }
    if (const auto info = drm->pciDeviceInfo()) {
        switch (info->vendor_id) {
        case s_vendorAmd:
            return QStringLiteral("amd");
        case s_vendorIntel:
            return QStringLiteral("intel");
        case s_vendorNvidia:
            return QStringLiteral("nvidia");
        }
    }
    return QString::fromUtf8(drm->driverName());
}

QString describe(const RenderDevice *device)
{
    if (!device) {
        return QStringLiteral("(none)");
    }
    const QString pci = pciAddress(device);
    return QStringLiteral("%1 %2 (%3)").arg(vendorName(device), pci.isEmpty() ? device->path() : pci, device->name());
}

QList<RenderDevice *> hardwareDevices()
{
    QList<RenderDevice *> ret;
    for (const auto &device : GpuManager::self()->renderDevices()) {
        if (device->drmDevice() && !device->isSoftwareDevice()) {
            ret.append(device.get());
        }
    }
    return ret;
}

RenderDevice *integratedDevice(const QList<RenderDevice *> &devices)
{
    for (RenderDevice *device : devices) {
        if (device->isInternal()) {
            return device;
        }
    }
    for (RenderDevice *device : devices) {
        if (!device->isNvidia()) {
            return device;
        }
    }
    return nullptr;
}

QList<BackendOutput *> enabledDesktopOutputs()
{
    QList<BackendOutput *> ret;
    for (BackendOutput *output : kwinApp()->outputBackend()->outputs()) {
        if (output->isEnabled() && !output->isNonDesktop()) {
            ret.append(output);
        }
    }
    return ret;
}

RenderDevice *deviceOf(BackendOutput *output)
{
    DrmDevice *scanout = output->scanoutDevice();
    return scanout ? GpuManager::self()->compatibleRenderDevice(scanout) : nullptr;
}

uid_t firstUserUid()
{
    QFile file(QStringLiteral("/etc/login.defs"));
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!file.atEnd()) {
            const QStringList fields = QString::fromUtf8(file.readLine()).simplified().split(QLatin1Char(' '));
            if (fields.size() == 2 && fields[0] == QLatin1String("UID_MIN")) {
                bool ok = false;
                const uint value = fields[1].toUInt(&ok);
                if (ok) {
                    return value;
                }
            }
        }
    }
    return 1000;
}

// Login screens (Plasma Login Manager, SDDM, ...) run their own KWin, which
// loads this plugin too. It only acts in the KWin of a logged-in user.
bool isUserSession(QString *why)
{
    if (!kwinApp()->supportsLockScreen()) {
        *why = QStringLiteral("KWin runs without a lock screen, as login screens do");
        return false;
    }
    const uid_t uid = getuid();
    const uid_t minimum = firstUserUid();
    if (uid < minimum) {
        *why = QStringLiteral("KWin runs as system account %1 (user accounts start at %2)").arg(uid).arg(minimum);
        return false;
    }
    return true;
}

} // namespace

GpuSwitch::GpuSwitch()
    : m_config(KSharedConfig::openConfig(s_configName, KConfig::SimpleConfig))
    , m_configPath(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QLatin1Char('/') + s_configName)
{
    QString why;
    if (!isUserSession(&why)) {
        qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: inactive, %s", qPrintable(why));
        return;
    }
    m_active = true;

    qDBusRegisterMetaType<GpuInfo>();
    qDBusRegisterMetaType<QList<GpuInfo>>();
    if (!QDBusConnection::sessionBus().registerObject(QStringLiteral("/GpuSwitch"), this, QDBusConnection::ExportScriptableContents)) {
        qCWarning(KWIN_GPUSWITCH, "kwin-gpuswitch: /GpuSwitch is already registered, is another copy of the plugin loaded?");
    }

    loadConfig();
    m_configModified = QFileInfo(m_configPath).lastModified();
    m_configWatcher.addPath(QFileInfo(m_configPath).absolutePath());
    if (QFileInfo::exists(m_configPath)) {
        m_configWatcher.addPath(m_configPath);
    }
    connect(&m_configWatcher, &QFileSystemWatcher::directoryChanged, this, &GpuSwitch::handleConfigFileEvent);
    connect(&m_configWatcher, &QFileSystemWatcher::fileChanged, this, &GpuSwitch::handleConfigFileEvent);

    m_settleTimer.setSingleShot(true);
    connect(&m_settleTimer, &QTimer::timeout, this, &GpuSwitch::evaluate);
    connect(workspace(), &Workspace::outputsChanged, this, &GpuSwitch::scheduleEvaluation);
    connect(kwinApp()->outputBackend(), &OutputBackend::outputAdded, this, &GpuSwitch::scheduleEvaluation);
    connect(kwinApp()->outputBackend(), &OutputBackend::outputRemoved, this, &GpuSwitch::scheduleEvaluation);

    connect(GpuManager::self(), &GpuManager::renderDeviceRemoved, this, [this](RenderDevice *device) {
        if (m_manualTarget == device) {
            m_manualTarget = nullptr;
            m_manualOverride = false;
        }
        if (m_shellDevice == device) {
            m_shellDevice = nullptr;
        }
    });

    // A client is given the compositing GPU when it connects and keeps it, so
    // plasmashell's GPU is the one KWin composited on when it last connected.
    // When the plugin is loaded into a running session plasmashell is already
    // connected; it was started on the GPU KWin is on, since every switch
    // restarts it.
    m_shellDevice = Compositor::self() ? Compositor::self()->primaryDevice() : nullptr;
    connect(waylandServer()->display(), &Display::clientConnected, this, [this](ClientConnection *client) {
        // plasmashell opens several connections; they all get the same GPU.
        if (QFileInfo(client->executablePath()).fileName() == QLatin1String("plasmashell") && Compositor::self()
            && m_shellDevice != Compositor::self()->primaryDevice()) {
            m_shellDevice = Compositor::self()->primaryDevice();
            qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: plasmashell connected, it renders on %s", qPrintable(describe(m_shellDevice)));
        }
    });
    m_shellRestartTimer.setSingleShot(true);
    connect(&m_shellRestartTimer, &QTimer::timeout, this, &GpuSwitch::updatePlasmaShell);

    qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: loaded, compositing on %s, automatic switching %s",
           qPrintable(describe(Compositor::self() ? Compositor::self()->primaryDevice() : nullptr)),
           m_autoSwitch ? "on" : "off");

    // Plugins are created before compositing starts; the first decision goes
    // through the settle timer like every later one.
    scheduleEvaluation();
}

GpuSwitch::~GpuSwitch()
{
    if (!m_active) {
        return;
    }
    QDBusConnection::sessionBus().unregisterObject(QStringLiteral("/GpuSwitch"));
}

QString GpuSwitch::current() const
{
    const Compositor *compositor = Compositor::self();
    if (!compositor || !compositor->primaryDevice()) {
        return QString();
    }
    const QString pci = pciAddress(compositor->primaryDevice());
    return pci.isEmpty() ? compositor->primaryDevice()->path() : pci;
}

QList<GpuInfo> GpuSwitch::gpus() const
{
    QList<GpuInfo> ret;
    for (RenderDevice *device : hardwareDevices()) {
        ret.append(GpuInfo{pciAddress(device), vendorName(device), device->path()});
    }
    return ret;
}

bool GpuSwitch::autoSwitch() const
{
    return m_autoSwitch;
}

void GpuSwitch::setAutoSwitch(bool enabled)
{
    m_autoSwitch = enabled;
    KConfigGroup group(m_config, QStringLiteral("General"));
    group.writeEntry("AutoSwitch", enabled);
    m_config->sync();
    m_configModified = QFileInfo(m_configPath).lastModified();
    if (!m_configWatcher.files().contains(m_configPath)) {
        m_configWatcher.addPath(m_configPath);
    }
    qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: automatic switching %s", enabled ? "on" : "off");
    if (enabled) {
        // Turning it on hands the decision back to the automatic rule.
        m_manualOverride = false;
        m_manualTarget = nullptr;
        scheduleEvaluation();
    }
}

bool GpuSwitch::SwitchTo(const QString &gpu)
{
    RenderDevice *target = resolve(gpu);
    if (!target) {
        qCWarning(KWIN_GPUSWITCH, "kwin-gpuswitch: no GPU matches \"%s\"", qPrintable(gpu));
        return false;
    }
    m_settleTimer.stop();
    const bool switched = switchTo(target, QStringLiteral("manual"));
    if (switched) {
        // Holds until the set of enabled screens changes.
        m_manualOverride = true;
        m_manualTarget = target;
        m_overrideSignature = outputSignature();
    }
    return switched;
}

RenderDevice *GpuSwitch::resolve(const QString &gpu) const
{
    const QList<RenderDevice *> devices = hardwareDevices();
    const QString name = gpu.trimmed().toLower();

    if (name == QLatin1String("integrated")) {
        return integratedDevice(devices);
    }
    if (name == QLatin1String("discrete")) {
        RenderDevice *integrated = integratedDevice(devices);
        for (RenderDevice *device : devices) {
            if (device != integrated) {
                return device;
            }
        }
        return nullptr;
    }
    if (name == QLatin1String("nvidia") || name == QLatin1String("amd") || name == QLatin1String("intel")) {
        for (RenderDevice *device : devices) {
            if (vendorName(device) == name) {
                return device;
            }
        }
        return nullptr;
    }
    if (name.startsWith(QLatin1Char('/'))) {
        struct stat buf;
        if (stat(qPrintable(gpu.trimmed()), &buf) == -1) {
            return nullptr;
        }
        RenderDevice *device = GpuManager::self()->compatibleRenderDevice(buf.st_rdev);
        return devices.contains(device) ? device : nullptr;
    }
    for (RenderDevice *device : devices) {
        const QString pci = pciAddress(device);
        if (!pci.isEmpty() && (pci == name || pci.endsWith(QLatin1Char(':') + name))) {
            return device;
        }
    }
    return nullptr;
}

bool GpuSwitch::switchTo(RenderDevice *target, const QString &reason)
{
    Compositor *compositor = Compositor::self();
    if (!compositor || !compositor->isActive()) {
        qCWarning(KWIN_GPUSWITCH, "kwin-gpuswitch: compositor is not running, not switching");
        return false;
    }

    RenderDevice *previous = compositor->primaryDevice();
    if (target == previous) {
        return true;
    }

    qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: switching from %s to %s (%s)",
           qPrintable(describe(previous)), qPrintable(describe(target)), qPrintable(reason));

    // Same sequence KWin runs when the primary GPU is unplugged. The renderer is
    // created before start(), because start() quits KWin if it has to create one
    // itself and fails.
    compositor->stop();
    compositor->*s_primaryDevice = target;
    compositor->createRenderer();
    if (!compositor->backend()) {
        qCWarning(KWIN_GPUSWITCH, "kwin-gpuswitch: could not render on %s, staying on %s",
                  qPrintable(describe(target)), qPrintable(describe(previous)));
        compositor->*s_primaryDevice = previous;
        compositor->createRenderer();
    }
    if (!compositor->backend()) {
        qCWarning(KWIN_GPUSWITCH, "kwin-gpuswitch: could not render on %s either, letting KWin choose", qPrintable(describe(previous)));
        compositor->*s_primaryDevice = nullptr;
        compositor->createRenderer();
    }
    compositor->start();

    RenderDevice *now = compositor->primaryDevice();
    if (now != previous) {
        Q_EMIT compositor->primaryGpuChanged();
        qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: compositing on %s", qPrintable(describe(now)));
        updatePlasmaShell();
        Q_EMIT Switched(current(), reason);
    }
    return now == target;
}

void GpuSwitch::updatePlasmaShell()
{
    if (!Compositor::self()) {
        return;
    }
    RenderDevice *primary = Compositor::self()->primaryDevice();
    if (m_shellDevice == primary) {
        qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: plasmashell already renders on %s, not restarting it", qPrintable(describe(primary)));
        return;
    }
    // plasma-plasmashell.service allows 3 starts per minute, and login uses
    // one. Restarts spaced by more than half a minute stay within that limit;
    // an earlier one is postponed and re-checked when it is due.
    if (m_lastShellRestart.isValid() && m_lastShellRestart.elapsed() < s_shellRestartSpacingMs) {
        const qint64 wait = s_shellRestartSpacingMs - m_lastShellRestart.elapsed();
        if (!m_shellRestartTimer.isActive()) {
            m_shellRestartTimer.start(int(wait));
            qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: plasmashell restart postponed by %lld s to respect systemd's restart limit", wait / 1000 + 1);
        }
        return;
    }
    m_shellRestartTimer.stop();
    m_lastShellRestart.start();
    restartPlasmaShell();
}

void GpuSwitch::restartPlasmaShell()
{
    // Connected apps keep the GPU they were given when they connected, and KWin
    // copies every update of their windows to the compositing GPU. plasmashell
    // draws the wallpaper and panels under everything else, so it is restarted
    // to reconnect on the new GPU. TryRestartUnit only restarts a running
    // service: when plasmashell is not running (login screen, logout) nothing
    // is started.
    QDBusMessage message = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.systemd1"),
                                                          QStringLiteral("/org/freedesktop/systemd1"),
                                                          QStringLiteral("org.freedesktop.systemd1.Manager"),
                                                          QStringLiteral("TryRestartUnit"));
    message << QStringLiteral("plasma-plasmashell.service") << QStringLiteral("replace");
    auto watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [](QDBusPendingCallWatcher *watcher) {
        if (watcher->isError()) {
            qCWarning(KWIN_GPUSWITCH, "kwin-gpuswitch: could not restart plasmashell: %s", qPrintable(watcher->error().message()));
        } else {
            qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: restarting plasmashell on the new GPU");
        }
        watcher->deleteLater();
    });
}

void GpuSwitch::loadConfig()
{
    m_config->reparseConfiguration();
    const KConfigGroup group(m_config, QStringLiteral("General"));

    m_autoSwitch = group.readEntry("AutoSwitch", true);
    m_fallbackGpu = group.readEntry("FallbackGpu", QStringLiteral("auto"));
    m_settleTimer.setInterval(std::max(0, group.readEntry("SettleDelayMs", s_defaultSettleDelayMs)));
}

void GpuSwitch::handleConfigFileEvent()
{
    // Editors often replace the file instead of writing into it, which drops
    // it from the watcher, so the directory is watched too and the file is
    // re-added whenever it exists.
    if (QFileInfo::exists(m_configPath) && !m_configWatcher.files().contains(m_configPath)) {
        m_configWatcher.addPath(m_configPath);
    }
    const QDateTime modified = QFileInfo(m_configPath).lastModified();
    if (modified == m_configModified) {
        return;
    }
    m_configModified = modified;

    const bool wasAuto = m_autoSwitch;
    loadConfig();
    qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: configuration reloaded, automatic switching %s", m_autoSwitch ? "on" : "off");
    if (m_autoSwitch && !wasAuto) {
        m_manualOverride = false;
        m_manualTarget = nullptr;
    }
    if (m_autoSwitch) {
        scheduleEvaluation();
    }
}

void GpuSwitch::scheduleEvaluation()
{
    m_settleTimer.start();
}

QString GpuSwitch::outputSignature() const
{
    QStringList parts;
    for (BackendOutput *output : enabledDesktopOutputs()) {
        RenderDevice *device = deviceOf(output);
        parts.append(output->name() + QLatin1Char('@') + (device ? pciAddress(device) : QString()));
    }
    parts.sort();
    return parts.join(QLatin1Char(','));
}

RenderDevice *GpuSwitch::fallbackDevice() const
{
    if (!m_fallbackGpu.isEmpty() && m_fallbackGpu != QLatin1String("auto")) {
        if (RenderDevice *device = resolve(m_fallbackGpu)) {
            return device;
        }
        qCWarning(KWIN_GPUSWITCH, "kwin-gpuswitch: FallbackGpu=%s matches no GPU, using the integrated one", qPrintable(m_fallbackGpu));
    }
    return integratedDevice(hardwareDevices());
}

RenderDevice *GpuSwitch::autoTarget(QString *why) const
{
    QList<RenderDevice *> devices;
    QStringList names;
    for (BackendOutput *output : enabledDesktopOutputs()) {
        RenderDevice *device = deviceOf(output);
        if (!device) {
            continue;
        }
        if (!devices.contains(device)) {
            devices.append(device);
        }
        names.append(output->name());
    }
    if (devices.isEmpty()) {
        *why = QStringLiteral("no screen is on");
        return nullptr;
    }
    if (devices.size() == 1) {
        *why = QStringLiteral("every screen that is on (%1) is driven by it").arg(names.join(QStringLiteral(", ")));
        return devices.first();
    }
    *why = QStringLiteral("screens (%1) are spread across GPUs, using the fallback GPU").arg(names.join(QStringLiteral(", ")));
    return fallbackDevice();
}

void GpuSwitch::evaluate()
{
    Compositor *compositor = Compositor::self();
    if (!compositor || !compositor->isActive()) {
        m_settleTimer.start();
        return;
    }

    if (m_manualOverride) {
        if (outputSignature() == m_overrideSignature) {
            return;
        }
        qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: screens changed, releasing the manual choice");
        m_manualOverride = false;
        m_manualTarget = nullptr;
    }
    if (!m_autoSwitch) {
        return;
    }

    QString why;
    RenderDevice *target = autoTarget(&why);
    if (!target || target == compositor->primaryDevice()) {
        return;
    }
    qCInfo(KWIN_GPUSWITCH, "kwin-gpuswitch: automatic choice %s: %s", qPrintable(describe(target)), qPrintable(why));
    switchTo(target, QStringLiteral("auto"));
}

} // namespace KWin

QDBusArgument &operator<<(QDBusArgument &argument, const KWin::GpuInfo &info)
{
    argument.beginStructure();
    argument << info.pciAddress << info.vendor << info.node;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, KWin::GpuInfo &info)
{
    argument.beginStructure();
    argument >> info.pciAddress >> info.vendor >> info.node;
    argument.endStructure();
    return argument;
}

#include "moc_gpuswitch.cpp"
