// Source: original work for Omaneon; xdg-desktop-portal ScreenCast and PipeWire/SPA public APIs.
#pragma once

#include "screensource.h"
#include <memory>

class PortalScreenSource final : public ScreenSource
{
public:
    explicit PortalScreenSource(const QString &tokenPath = {});
    ~PortalScreenSource() override;
    bool start(Callback callback, QString *error) override;
    void stop() override;
    Status status() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
