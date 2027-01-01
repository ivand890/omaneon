#pragma once

#include <QByteArray>
#include <QString>

struct SmbusResult
{
    bool ok = false;
    int value = 0;
    QString error;
};

// The deliberately small operation set is part of the host's safety boundary.
// Implementations must bound every call, including adapter setup.
// SmbusTransport serializes calls across every device sharing an adapter.
class SmbusBus
{
public:
    virtual ~SmbusBus() = default;
    // A timed-out helper can still own a kernel request. Only replace it once retired.
    enum class State { Ready, Retiring, Failed };
    virtual State state() const { return State::Ready; }
    virtual SmbusResult readByteData(int address, int command) = 0;
    virtual SmbusResult writeByteData(int address, int command, int value) = 0;
    virtual SmbusResult writeWordData(int address, int command, int word) = 0;
    virtual SmbusResult writeBlockData(int address, int command, const QByteArray &bytes) = 0;
};
