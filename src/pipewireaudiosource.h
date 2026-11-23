// Source: original work for Omaneon; PipeWire's public MIT-licensed API.
#pragma once

#include "audiosource.h"
#include <memory>

class PipeWireAudioSource final : public AudioSource
{
public:
    PipeWireAudioSource();
    ~PipeWireAudioSource() override;
    bool start(Callback callback, QString *error) override;
    void stop() override;
    Status status() const override;
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
