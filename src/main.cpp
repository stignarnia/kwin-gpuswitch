/*
    SPDX-FileCopyrightText: 2026 stignarnia

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "gpuswitch.h"

#include <kwin/plugin.h>

namespace KWin
{

class KWIN_EXPORT GpuSwitchFactory : public PluginFactory
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID PluginFactory_iid FILE "metadata.json")
    Q_INTERFACES(KWin::PluginFactory)

public:
    explicit GpuSwitchFactory() = default;

    std::unique_ptr<Plugin> create() const override
    {
        return std::make_unique<GpuSwitch>();
    }
};

} // namespace KWin

#include "main.moc"
