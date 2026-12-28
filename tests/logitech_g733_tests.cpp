#include "devicemanager.h"
#include "pluginhost.h"
#include "transport.h"
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QQueue>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
#include <memory>

namespace {
QString pluginPath() { return QFINDTESTDATA("../plugins/logitech-g733.js"); }

QVariantMap validEndpoint()
{
    return {
        {"bus", "hid"},
        {"vendorId", 0x046d},
        {"productId", 0x0ab5},
        {"interface", 3},
        {"usagePage", 0x000c},
        {"usage", 0x0001},
        {"collection", 0},
        {"path", "fake-g733"},
        {"serial", ""},
        {"name", "G733 Gaming Headset"},
        {"featureReports", QVariantList{QVariantMap{{"id", 0xff}, {"length", 20}}}}
    };
}

bool validate(PluginHost &host, const QVariantMap &endpoint = validEndpoint())
{
    bool accepted = false;
    return host.validateEndpoint(endpoint, &accepted) && accepted;
}

QJSValue module(PluginHost &host)
{
    return host.findChild<QJSEngine *>()->importModule(pluginPath());
}

QList<QRgb> sampleFrame()
{
    return {qRgb(0x11, 0x22, 0x33), qRgb(0x44, 0x55, 0x66)};
}

enum class HeadsetMode {
    Online,
    // The headset is off and its receiver answers root, device-info and name queries
    // itself; lighting queries get an error reply (seen on the owner's receiver).
    ReceiverOnly,
    ErrorReply,
    Timeout
};

struct ZoneSpec {
    quint16 location = 0;
    QList<quint16> effects;
    int echoZone = -1;
    int echoEffectIndex = -1;
};

struct FakeHeadsetState {
    QMutex mutex;

    HeadsetMode mode = HeadsetMode::Online;
    uchar errorCode = 0x05;

    uchar protocolMajor = 4;
    uchar protocolMinor = 2;
    bool echoPing = true;
    uchar badPing = 0x00;

    uchar deviceInfoIndex = 0x02;
    uchar deviceNameIndex = 0x03;
    uchar lightingIndex = 0x04;

    QByteArray unitId = QByteArray::fromHex("de4d73a1");
    quint16 modelId = 0x0ab5;
    uchar deviceType = 8;
    QByteArray deviceName = "G733 Gaming Headset";
    int reportedNameLength = -1;

    uchar zoneCount = 2;
    quint16 extendedCaps = 0x0003;
    QList<ZoneSpec> zones{
        {0x0002, {0x0000, 0x0001, 0x000a, 0x0003}, -1, -1},
        {0x0001, {0x0000, 0x0001, 0x000a, 0x0003}, -1, -1}
    };

    int truncateReplyAtWrite = -1;
    int truncatedLength = 10;

    HeadsetMode swControlModeOverride = HeadsetMode::Online;
    bool badSwControlReply = false;
    uchar badSwControlP0 = 0x00;
    uchar badSwControlP1 = 0x00;

    int zoneEffectFailAfterWrites = -1;
    HeadsetMode zoneEffectFaultMode = HeadsetMode::ErrorReply;
    int zoneEffectWriteCount = 0;

    QQueue<QByteArray> injectedBeforeReply;
    QQueue<QByteArray> pendingReplies;

    QList<QByteArray> writes;
    int reads = 0;
    int featureWrites = 0;
    int featureReads = 0;
    int unreadRepliesOnWrite = 0;
    bool writeShortNext = false;

    static QByteArray makeReport(uchar feat, uchar fnSwId)
    {
        QByteArray report(20, '\0');
        report[0] = char(0x11);
        report[1] = char(0xff);
        report[2] = char(feat);
        report[3] = char(fnSwId);
        return report;
    }

    QByteArray buildFaultReplyLocked(HeadsetMode faultMode, uchar feat, uchar fnSwId) const
    {
        if (faultMode == HeadsetMode::Timeout) {
            return {};
        }
        QByteArray err(20, '\0');
        err[0] = char(0x11);
        err[1] = char(0xff);
        err[2] = char(0xff);
        err[3] = char(feat);
        err[4] = char(fnSwId);
        err[5] = char(errorCode);
        return err;
    }

    QByteArray buildReplyLocked(const QByteArray &request)
    {
        const uchar feat = uchar(request[2]);
        const uchar fnSwId = uchar(request[3]);
        const uchar fn = (fnSwId >> 4) & 0x0f;

        const bool lightingRequest = feat == lightingIndex && lightingIndex != 0;
        if (mode != HeadsetMode::Online && (mode != HeadsetMode::ReceiverOnly || lightingRequest)) {
            return buildFaultReplyLocked(mode, feat, fnSwId);
        }

        auto reply = makeReport(feat, fnSwId);
        if (feat == 0x00) {
            if (fn == 1) {
                // getProtocolVersion
                reply[4] = char(protocolMajor);
                reply[5] = char(protocolMinor);
                reply[6] = char(echoPing ? uchar(request[6]) : badPing);
                return reply;
            }
            if (fn == 0) {
                // getFeature
                const quint16 featureId = (quint16(uchar(request[4])) << 8) | uchar(request[5]);
                if (featureId == 0x0003) {
                    reply[4] = char(deviceInfoIndex);
                    reply[6] = char(2);
                } else if (featureId == 0x0005) {
                    reply[4] = char(deviceNameIndex);
                } else if (featureId == 0x8070) {
                    reply[4] = char(lightingIndex);
                    reply[6] = char(3);
                }
                return reply;
            }
        } else if (feat == deviceInfoIndex && deviceInfoIndex != 0 && fn == 0) {
            // getDeviceInfo: P[0]=entityCount, P[1..4]=unitId, P[5..6]=transport, P[7..8]=modelId
            reply[4] = char(1);
            for (int i = 0; i < 4 && i < unitId.size(); ++i) {
                reply[5 + i] = unitId[i];
            }
            reply[9] = char(0x00);
            reply[10] = char(0x08);
            reply[11] = char((modelId >> 8) & 0xff);
            reply[12] = char(modelId & 0xff);
            return reply;
        } else if (feat == deviceNameIndex && deviceNameIndex != 0) {
            if (fn == 2) {
                // getDeviceType
                reply[4] = char(deviceType);
                return reply;
            }
            if (fn == 0) {
                // getDeviceNameCount
                const int len = reportedNameLength >= 0 ? reportedNameLength : int(deviceName.size());
                reply[4] = char(len & 0xff);
                return reply;
            }
            if (fn == 1) {
                // getDeviceName(offset)
                const int offset = uchar(request[4]);
                for (int i = 0; i < 16 && offset + i < deviceName.size(); ++i) {
                    reply[4 + i] = deviceName[offset + i];
                }
                return reply;
            }
        } else if (feat == lightingIndex && lightingIndex != 0) {
            if (fn == 0) {
                // getInfo
                reply[4] = char(zoneCount);
                reply[5] = char(0x00);
                reply[6] = char(0x01);
                reply[7] = char((extendedCaps >> 8) & 0xff);
                reply[8] = char(extendedCaps & 0xff);
                return reply;
            }
            if (fn == 1) {
                // getZoneInfo(zone)
                const int zone = uchar(request[4]);
                if (zone < zones.size()) {
                    const auto &spec = zones[zone];
                    reply[4] = char(spec.echoZone >= 0 ? spec.echoZone : zone);
                    reply[5] = char((spec.location >> 8) & 0xff);
                    reply[6] = char(spec.location & 0xff);
                    reply[7] = char(spec.effects.size() & 0xff);
                    reply[8] = char(0x00);
                }
                return reply;
            }
            if (fn == 2) {
                // getZoneEffectInfo(zone, effectIndex)
                const int zone = uchar(request[4]);
                const int effectIndex = uchar(request[5]);
                if (zone < zones.size() && effectIndex < zones[zone].effects.size()) {
                    const auto &spec = zones[zone];
                    const quint16 effectId = spec.effects[effectIndex];
                    reply[4] = char(spec.echoZone >= 0 ? spec.echoZone : zone);
                    reply[5] = char(spec.echoEffectIndex >= 0 ? spec.echoEffectIndex : effectIndex);
                    reply[6] = char((effectId >> 8) & 0xff);
                    reply[7] = char(effectId & 0xff);
                }
                return reply;
            }
            if (fn == 3) {
                // setZoneEffect
                if (zoneEffectFailAfterWrites >= 0 && zoneEffectWriteCount >= zoneEffectFailAfterWrites) {
                    ++zoneEffectWriteCount;
                    return buildFaultReplyLocked(zoneEffectFaultMode, feat, fnSwId);
                }
                ++zoneEffectWriteCount;
                for (int i = 4; i < 20; ++i) {
                    reply[i] = request[i];
                }
                return reply;
            }
            if (fn == 8) {
                // setSwControl
                if (swControlModeOverride != HeadsetMode::Online) {
                    return buildFaultReplyLocked(swControlModeOverride, feat, fnSwId);
                }
                if (badSwControlReply) {
                    reply[4] = char(badSwControlP0);
                    reply[5] = char(badSwControlP1);
                } else {
                    reply[4] = request[4];
                    reply[5] = request[5];
                }
                return reply;
            }
        }
        return {};
    }

    QList<QByteArray> snapshotWrites()
    {
        QMutexLocker lock(&mutex);
        return writes;
    }

    int writeCount()
    {
        QMutexLocker lock(&mutex);
        return int(writes.size());
    }

    void setMode(HeadsetMode next)
    {
        QMutexLocker lock(&mutex);
        mode = next;
    }
};

class FakeG733Transport final : public Transport
{
public:
    explicit FakeG733Transport(std::shared_ptr<FakeHeadsetState> state)
        : m_state(std::move(state)) {}

    qint64 write(const QByteArray &bytes, QString *error) override
    {
        error->clear();
        QMutexLocker lock(&m_state->mutex);
        if (!m_state->pendingReplies.isEmpty()) {
            ++m_state->unreadRepliesOnWrite;
        }
        m_state->writes.append(bytes);
        if (m_state->writeShortNext) {
            m_state->writeShortNext = false;
            return qMax<qint64>(0, bytes.size() - 1);
        }
        if (bytes.size() == 20 && uchar(bytes[0]) == 0x11 && uchar(bytes[1]) == 0xff) {
            auto reply = m_state->buildReplyLocked(bytes);
            if (m_state->truncateReplyAtWrite >= 0
                && m_state->writes.size() - 1 == m_state->truncateReplyAtWrite
                && !reply.isEmpty()) {
                reply = reply.left(m_state->truncatedLength);
            }
            if (!reply.isEmpty()) {
                m_state->pendingReplies.enqueue(reply);
            }
        }
        return bytes.size();
    }

    QByteArray read(int length, int, QString *error) override
    {
        error->clear();
        QMutexLocker lock(&m_state->mutex);
        ++m_state->reads;
        if (!m_state->injectedBeforeReply.isEmpty()) {
            return m_state->injectedBeforeReply.dequeue().left(length);
        }
        if (m_state->pendingReplies.isEmpty()) {
            return {};
        }
        return m_state->pendingReplies.dequeue().left(length);
    }

    qint64 sendFeatureReport(const QByteArray &, QString *error) override
    {
        QMutexLocker lock(&m_state->mutex);
        ++m_state->featureWrites;
        *error = "Feature writes must not be used by the Logitech G733 plugin";
        return -1;
    }

    QByteArray getFeatureReport(int, int, QString *error) override
    {
        QMutexLocker lock(&m_state->mutex);
        ++m_state->featureReads;
        *error = "Feature reads must not be used by the Logitech G733 plugin";
        return {};
    }

private:
    std::shared_ptr<FakeHeadsetState> m_state;
};

class FakeG733Enumerator final : public DeviceEnumerator
{
public:
    explicit FakeG733Enumerator(std::shared_ptr<FakeHeadsetState> state)
        : m_state(std::move(state))
    {
        m_endpoint.bus = "hid";
        m_endpoint.vendorId = 0x046d;
        m_endpoint.productId = 0x0ab5;
        m_endpoint.interface = 3;
        m_endpoint.usagePage = 0x000c;
        m_endpoint.usage = 0x0001;
        m_endpoint.collection = 0;
        m_endpoint.path = "fake-g733";
        m_endpoint.name = "G733 Gaming Headset";
    }

    QList<DeviceEndpoint> endpoints() const override { return {m_endpoint}; }
    QString endpointId() const { return m_endpoint.id(); }

    std::unique_ptr<Transport> open(const DeviceEndpoint &endpoint, QString *error) override
    {
        if (endpoint.id() != m_endpoint.id()) {
            *error = "Unexpected endpoint";
            return {};
        }
        return std::make_unique<FakeG733Transport>(m_state);
    }

private:
    std::shared_ptr<FakeHeadsetState> m_state;
    DeviceEndpoint m_endpoint;
};

bool isLightingWrite(const QByteArray &packet, const FakeHeadsetState &state)
{
    if (packet.size() < 4 || uchar(packet[2]) != state.lightingIndex || state.lightingIndex == 0) {
        return false;
    }
    const uchar fn = (uchar(packet[3]) >> 4) & 0x0f;
    return fn == 3 || fn == 8;
}

bool isSetZoneEffect(const QByteArray &packet, const FakeHeadsetState &state)
{
    if (packet.size() != 20 || uchar(packet[2]) != state.lightingIndex || state.lightingIndex == 0) {
        return false;
    }
    return ((uchar(packet[3]) >> 4) & 0x0f) == 3;
}

QByteArray expectedSwControlPacket(uchar lightingIndex, uchar owner, uchar flags)
{
    QByteArray expected(20, '\0');
    expected[0] = char(0x11);
    expected[1] = char(0xff);
    expected[2] = char(lightingIndex);
    expected[3] = char(0x8a);
    expected[4] = char(owner);
    expected[5] = char(flags);
    return expected;
}

QByteArray expectedZoneEffectPacket(uchar lightingIndex, uchar zone, uchar effectIndex,
                                    uchar r, uchar g, uchar b)
{
    QByteArray expected(20, '\0');
    expected[0] = char(0x11);
    expected[1] = char(0xff);
    expected[2] = char(lightingIndex);
    expected[3] = char(0x3a);
    expected[4] = char(zone);
    expected[5] = char(effectIndex);
    expected[6] = char(r);
    expected[7] = char(g);
    expected[8] = char(b);
    expected[9] = char(0x02);
    // B[10..19] stay zero, including B[16] (P[12] persistence = 0x00).
    return expected;
}

void verifyAllowedPackets(const QList<QByteArray> &writes, const FakeHeadsetState &state)
{
    QCOMPARE(state.featureWrites, 0);
    QCOMPARE(state.featureReads, 0);
    QCOMPARE(state.unreadRepliesOnWrite, 0);
    for (const auto &packet : writes) {
        QCOMPARE(packet.size(), 20);
        QCOMPARE(uchar(packet[0]), uchar(0x11));
        QCOMPARE(uchar(packet[1]), uchar(0xff));
        const uchar feat = uchar(packet[2]);
        const uchar fnSwId = uchar(packet[3]);
        const uchar fn = (fnSwId >> 4) & 0x0f;
        const uchar swId = fnSwId & 0x0f;
        QCOMPARE(swId, uchar(0x0a));

        if (feat == 0x00) {
            QVERIFY2(fn == 0 || fn == 1, qPrintable(QString("Unexpected root fn %1").arg(fn)));
            if (fn == 0) {
                const quint16 featureId = (quint16(uchar(packet[4])) << 8) | uchar(packet[5]);
                // Never query section-8 features (0x8010, 0x8300, 0x8310, 0x1F20) or others.
                QVERIFY2(featureId == 0x0003 || featureId == 0x0005 || featureId == 0x8070,
                         qPrintable(QString("Unexpected getFeature(0x%1)").arg(featureId, 4, 16, QChar('0'))));
                for (int i = 6; i < 20; ++i) {
                    QCOMPARE(uchar(packet[i]), uchar(0x00));
                }
            } else {
                QCOMPARE(uchar(packet[4]), uchar(0x00));
                QCOMPARE(uchar(packet[5]), uchar(0x00));
                for (int i = 7; i < 20; ++i) {
                    QCOMPARE(uchar(packet[i]), uchar(0x00));
                }
            }
        } else if (feat == state.deviceInfoIndex && state.deviceInfoIndex != 0) {
            QCOMPARE(fn, uchar(0));
            for (int i = 4; i < 20; ++i) {
                QCOMPARE(uchar(packet[i]), uchar(0x00));
            }
        } else if (feat == state.deviceNameIndex && state.deviceNameIndex != 0) {
            QVERIFY2(fn == 0 || fn == 1 || fn == 2,
                     qPrintable(QString("Unexpected 0x0005 fn %1").arg(fn)));
            for (int i = (fn == 1 ? 5 : 4); i < 20; ++i) {
                QCOMPARE(uchar(packet[i]), uchar(0x00));
            }
        } else if (feat == state.lightingIndex && state.lightingIndex != 0) {
            // Section 8: never send 0x8070 functions 4, 7, 12, 13 or any function outside {0,1,2,3,8}.
            QVERIFY2(fn == 0 || fn == 1 || fn == 2 || fn == 3 || fn == 8,
                     qPrintable(QString("Forbidden 0x8070 fn %1").arg(fn)));
            if (fn == 0) {
                for (int i = 4; i < 20; ++i) {
                    QCOMPARE(uchar(packet[i]), uchar(0x00));
                }
            } else if (fn == 1) {
                QVERIFY(uchar(packet[4]) < 2);
                for (int i = 5; i < 20; ++i) {
                    QCOMPARE(uchar(packet[i]), uchar(0x00));
                }
            } else if (fn == 2) {
                QVERIFY(uchar(packet[4]) < 2);
                for (int i = 6; i < 20; ++i) {
                    QCOMPARE(uchar(packet[i]), uchar(0x00));
                }
            } else if (fn == 3) {
                const int zone = uchar(packet[4]);
                const int effectIndex = uchar(packet[5]);
                QVERIFY(zone < state.zones.size());
                QVERIFY(effectIndex < state.zones[zone].effects.size());
                QCOMPARE(state.zones[zone].effects[effectIndex], quint16(0x0001));
                QCOMPARE(uchar(packet[9]), uchar(0x02));
                QCOMPARE(uchar(packet[16]), uchar(0x00)); // Persistence must always be 0x00.
                for (int i = 10; i < 20; ++i) {
                    QCOMPARE(uchar(packet[i]), uchar(0x00));
                }
            } else if (fn == 8) {
                QVERIFY(uchar(packet[4]) == 0x00 || uchar(packet[4]) == 0x01);
                for (int i = 5; i < 20; ++i) {
                    QCOMPARE(uchar(packet[i]), uchar(0x00));
                }
            }
        } else {
            QFAIL(qPrintable(QString("Unexpected feature index 0x%1").arg(feat, 2, 16, QChar('0'))));
        }
    }
}

void verifyOnlyGateQueries(const QList<QByteArray> &writes, const FakeHeadsetState &state)
{
    verifyAllowedPackets(writes, state);
    for (const auto &packet : writes) {
        QVERIFY2(!isLightingWrite(packet, state), "Lighting write sent before gate passed");
    }
}

void verifyUnitIdNotLeaked(const QStringList &messages, const QString &error, const QByteArray &unitId)
{
    const QString fullHex = QString::fromLatin1(unitId.toHex());
    const QString halfA = fullHex.left(4);
    const QString halfB = fullHex.mid(4, 4);
    QStringList all = messages;
    if (!error.isEmpty()) {
        all.append(error);
    }
    for (const auto &text : all) {
        const QString lower = text.toLower();
        QVERIFY2(!lower.contains(fullHex), qPrintable("Unit ID leaked in: " + text));
        QVERIFY2(!lower.contains(halfA), qPrintable("Unit ID prefix leaked in: " + text));
        QVERIFY2(!lower.contains(halfB), qPrintable("Unit ID suffix leaked in: " + text));
    }
}

// An absent poll looks the lighting feature up and, if that is answered, queries it.
void verifyAbsentPoll(const QList<QByteArray> &poll, const FakeHeadsetState &state)
{
    const bool lookupAnswered = state.mode == HeadsetMode::Online
        || state.mode == HeadsetMode::ReceiverOnly;
    QCOMPARE(int(poll.size()), lookupAnswered ? 2 : 1);
    QCOMPARE(poll[0].left(6), QByteArray::fromHex("11ff000a8070"));
    if (lookupAnswered) {
        QCOMPARE(uchar(poll[1][2]), state.lightingIndex);
        QCOMPARE(uchar(poll[1][3]), uchar(0x0a));
    }
}

int fullGateEndIndex(const QList<QByteArray> &writes, const FakeHeadsetState &state)
{
    int stage = 0;
    for (int i = 0; i < writes.size(); ++i) {
        const auto &p = writes[i];
        const uchar feat = uchar(p[2]);
        const uchar fn = (uchar(p[3]) >> 4) & 0x0f;
        const quint16 featureId = (quint16(uchar(p[4])) << 8) | uchar(p[5]);
        switch (stage) {
        case 0: if (feat == 0x00 && fn == 1) ++stage; break;
        case 1: if (feat == 0x00 && fn == 0 && featureId == 0x0003) ++stage; break;
        case 2: if (feat == state.deviceInfoIndex && fn == 0) ++stage; break;
        case 3: if (feat == 0x00 && fn == 0 && featureId == 0x0005) ++stage; break;
        case 4: if (feat == state.deviceNameIndex && fn == 2) ++stage; break;
        case 5: if (feat == state.deviceNameIndex && fn == 0) ++stage; break;
        case 6: if (feat == state.deviceNameIndex && fn == 1 && uchar(p[4]) == 0) ++stage; break;
        case 7: if (feat == state.deviceNameIndex && fn == 1 && uchar(p[4]) == 16) ++stage; break;
        case 8: if (feat == 0x00 && fn == 0 && featureId == 0x8070) ++stage; break;
        case 9: if (feat == state.lightingIndex && fn == 0) ++stage; break;
        case 10: if (feat == state.lightingIndex && fn == 1 && uchar(p[4]) == 0) ++stage; break;
        case 11: if (feat == state.lightingIndex && fn == 1 && uchar(p[4]) == 1) ++stage; break;
        case 12: if (feat == state.lightingIndex && fn == 2 && uchar(p[4]) == 0) ++stage; break;
        case 13:
            if (feat == state.lightingIndex && fn == 2 && uchar(p[4]) == 1) {
                const int effectIdx = uchar(p[5]);
                if (effectIdx < state.zones[1].effects.size()
                    && state.zones[1].effects[effectIdx] == 0x0001) {
                    return i;
                }
            }
            break;
        default: break;
        }
    }
    return -1;
}

bool driveUntilSwControlAndBothZones(PluginHost &host, const std::shared_ptr<FakeHeadsetState> &state,
                                     const QList<QRgb> &frame, int maxCalls = 20)
{
    for (int call = 0; call < maxCalls; ++call) {
        const int before = int(state->writes.size());
        if (!host.renderFrame(frame)) {
            return false;
        }
        const int delta = int(state->writes.size()) - before;
        if (delta > 2) {
            return false;
        }
        bool sawZone0 = false;
        bool sawZone1 = false;
        for (const auto &p : state->writes) {
            if (isSetZoneEffect(p, *state)) {
                if (uchar(p[4]) == 0) {
                    sawZone0 = true;
                } else if (uchar(p[4]) == 1) {
                    sawZone1 = true;
                }
            }
        }
        if (sawZone0 && sawZone1) {
            return true;
        }
    }
    return false;
}
}

class LogitechG733Tests : public QObject
{
    Q_OBJECT
private slots:
    void metadataValidateAndHeader()
    {
        // Criterion 9: source header credits the notes and all third-party sources from THIRD_PARTY_LICENSES.md.
        QFile source(pluginPath());
        QVERIFY(source.open(QIODevice::ReadOnly));
        const QString header = QString::fromUtf8(source.read(600));
        QVERIFY(header.contains("docs/protocols/logitech-g733-hidpp20.md"));
        QVERIFY(header.contains("OpenRGB"));
        QVERIFY(header.contains("GPL-2.0-or-later"));
        QVERIFY(header.contains("HeadsetControl"));
        QVERIFY(header.contains("GPL-3.0"));
        QVERIFY(header.contains("libratbag"));
        QVERIFY(header.contains("MIT"));
        QVERIFY(header.contains("#1235"));
        QVERIFY(header.contains("martinklaus"));
        QVERIFY(header.contains("sysfs"));

        PluginMetadata metadata;
        QString error;
        bool accepted = false;
        QVERIFY2(PluginHost::probe(pluginPath(), &metadata, &error, validEndpoint(), &accepted),
                 qPrintable(error));
        QVERIFY(accepted);
        QCOMPARE(metadata.name, QString("Logitech G733"));
        QCOMPARE(metadata.publisher, QString("Omaneon"));
        QCOMPARE(metadata.type, QString("hid"));
        QCOMPARE(metadata.vendorId, 0x046d);
        QCOMPARE(metadata.productId, 0x0ab5);
        QCOMPARE(metadata.size, QSize(1, 2));
        QCOMPARE(metadata.ledNames, QStringList({"Bottom", "Top"}));
        QCOMPARE(metadata.ledPositions, QList<QPoint>({QPoint(0, 1), QPoint(0, 0)}));
        QVERIFY(metadata.refreshIntervalMs >= 100 && metadata.refreshIntervalMs <= 60000);

        // Criterion 4: only 046d:0ab5 interface 3 is accepted; 0afe, 0b1f and other interfaces are refused.
        const QList<QVariantMap> rejected{
            {{"productId", 0x0afe}},
            {{"productId", 0x0b1f}},
            {{"vendorId", 0x046e}},
            {{"interface", 0}},
            {{"interface", 1}},
            {{"interface", 2}},
            {{"interface", 4}}
        };
        for (const auto &changes : rejected) {
            auto state = std::make_shared<FakeHeadsetState>();
            FakeG733Transport transport(state);
            PluginHost host(&transport);
            QVERIFY(host.load(pluginPath()));
            auto candidate = validEndpoint();
            for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
                candidate.insert(it.key(), it.value());
            }
            QVERIFY(host.validateEndpoint(candidate, &accepted));
            QVERIFY(!accepted);
            QVERIFY(!host.initialize());
            QVERIFY(state->writes.isEmpty());
        }

        // Calling Initialize without Validate also fails without sending anything.
        auto state = std::make_shared<FakeHeadsetState>();
        FakeG733Transport transport(state);
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(!module(host).property("Render").call().isError());
        QVERIFY(!host.initialize());
        QVERIFY(state->writes.isEmpty());
    }

    void gatePassesSpreadOverCallsAndSkipsNoise()
    {
        auto state = std::make_shared<FakeHeadsetState>();
        // Use non-default feature indices and fixed-color positions to verify dynamic discovery.
        state->deviceInfoIndex = 0x05;
        state->deviceNameIndex = 0x07;
        state->lightingIndex = 0x09;
        state->zones = {
            {0x0002, {0x0000, 0x000a, 0x0001, 0x0003}, -1, -1},
            {0x0001, {0x0000, 0x000a, 0x0003, 0x0001}, -1, -1}
        };
        // Inject non-0x11 reports (volume, mute, collection 4), unsolicited swid-0 notifications,
        // and another software ID's reply before the real reply.
        state->injectedBeforeReply.enqueue(QByteArray::fromHex("0101"));
        state->injectedBeforeReply.enqueue(QByteArray::fromHex("0801"));
        state->injectedBeforeReply.enqueue(QByteArray::fromHex("900102030405"));
        state->injectedBeforeReply.enqueue(QByteArray::fromHex("11ff08000e940100000000000000000000000000"));
        state->injectedBeforeReply.enqueue(QByteArray::fromHex("11ff09000009c400000000000000000000000000"));
        state->injectedBeforeReply.enqueue(QByteArray::fromHex("11ff001b04023900000000000000000000000000"));

        FakeG733Transport transport(state);
        PluginHost host(&transport);
        QStringList logs;
        connect(&host, &PluginHost::messageLogged, this, [&](const QString &msg) { logs.append(msg); });

        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));
        QVERIFY(state->writes.isEmpty());

        QElapsedTimer timer;
        timer.start();
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QVERIFY(timer.elapsed() < 250);
        QVERIFY(!host.absent());
        QVERIFY(!host.failed());
        QVERIFY(state->writes.size() >= 1 && state->writes.size() <= 2);

        // Drive the remaining gate steps over Render calls, checking <= 2 requests per call.
        for (int call = 0; call < 15; ++call) {
            if (call == 4) {
                // Inject another burst of noise mid-gate.
                state->injectedBeforeReply.enqueue(QByteArray::fromHex("c4aabbcc"));
                state->injectedBeforeReply.enqueue(QByteArray::fromHex("11ff08000e900100000000000000000000000000"));
            }
            const int before = int(state->writes.size());
            timer.restart();
            QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
            QVERIFY(timer.elapsed() < 250);
            const int delta = int(state->writes.size()) - before;
            QVERIFY2(delta <= 2, qPrintable(QString("Render sent %1 requests (max 2)").arg(delta)));
            QVERIFY(!host.absent());
            QVERIFY(!host.failed());
        }

        // Verify the whole gate ran, including scanning to zone 0 index 2 and zone 1 index 3,
        // and no setSwControl or setZoneEffect happened before the gate completed.
        const int gateEnd = fullGateEndIndex(state->writes, *state);
        QVERIFY(gateEnd >= 0);
        verifyOnlyGateQueries(state->writes.mid(0, gateEnd + 1), *state);

        bool sawZone0Idx2 = false;
        bool sawZone1Idx3 = false;
        for (int i = 0; i <= gateEnd; ++i) {
            const auto &p = state->writes[i];
            if (uchar(p[2]) == state->lightingIndex && ((uchar(p[3]) >> 4) & 0x0f) == 2) {
                if (uchar(p[4]) == 0 && uchar(p[5]) == 2) {
                    sawZone0Idx2 = true;
                }
                if (uchar(p[4]) == 1 && uchar(p[5]) == 3) {
                    sawZone1Idx3 = true;
                }
            }
        }
        QVERIFY(sawZone0Idx2);
        QVERIFY(sawZone1Idx3);

        // Immediately after the gate: setSwControl(1, 0), then zone 0 (index 2) and zone 1 (index 3).
        const auto afterGate = state->writes.mid(gateEnd + 1);
        QCOMPARE(afterGate.size(), 3);
        QCOMPARE(afterGate[0], expectedSwControlPacket(0x09, 0x01, 0x00));
        QCOMPARE(afterGate[1], expectedZoneEffectPacket(0x09, 0, 2, 0x11, 0x22, 0x33));
        QCOMPARE(afterGate[2], expectedZoneEffectPacket(0x09, 1, 3, 0x44, 0x55, 0x66));

        // Shutdown sends exactly one setSwControl(0, 0) and nothing else.
        const int beforeShutdown = int(state->writes.size());
        QVERIFY2(host.shutdown(false), qPrintable(host.error()));
        QCOMPARE(int(state->writes.size()) - beforeShutdown, 1);
        QCOMPARE(state->writes.last(), expectedSwControlPacket(0x09, 0x00, 0x00));

        // Repeated Shutdown or Render after Shutdown sends nothing.
        const int afterShutdown = int(state->writes.size());
        QVERIFY(!module(host).property("Shutdown").call({false}).isError());
        QVERIFY(!module(host).property("Render").call().isError());
        QCOMPARE(int(state->writes.size()), afterShutdown);

        verifyAllowedPackets(state->writes, *state);
        verifyUnitIdNotLeaked(logs, host.error(), state->unitId);
    }

    void burstOfUnrelatedReportsDoesNotMarkAbsent()
    {
        auto state = std::make_shared<FakeHeadsetState>();
        FakeG733Transport transport(state);
        PluginHost host(&transport);

        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));

        // Inject 100 unrelated reports (> old 64 cap) before the very first gate reply.
        for (int i = 0; i < 25; ++i) {
            state->injectedBeforeReply.enqueue(QByteArray::fromHex("0101")); // Consumer volume
            state->injectedBeforeReply.enqueue(QByteArray::fromHex("0801")); // Telephony mute
            state->injectedBeforeReply.enqueue(QByteArray::fromHex("11ff08000e940100000000000000000000000000")); // Battery swid 0
            state->injectedBeforeReply.enqueue(QByteArray::fromHex("11ff001b04023900000000000000000000000000")); // Other swid B
        }
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QVERIFY(!host.absent());
        QVERIFY(!host.failed());
        QCOMPARE(int(state->writes.size()), 2);

        QVERIFY(driveUntilSwControlAndBothZones(host, state, sampleFrame()));
        QVERIFY(!host.absent());
        QVERIFY(!host.failed());

        // Inject another burst of 100 unrelated reports (including an error for another swid)
        // before a setZoneEffect reply.
        for (int i = 0; i < 25; ++i) {
            state->injectedBeforeReply.enqueue(QByteArray::fromHex("900102030405"));
            state->injectedBeforeReply.enqueue(QByteArray::fromHex("11ff04000009c400000000000000000000000000"));
            state->injectedBeforeReply.enqueue(QByteArray::fromHex("11ffff043b050000000000000000000000000000")); // Error for swid B
            state->injectedBeforeReply.enqueue(QByteArray::fromHex("11ff043b00010000000000000000000000000000")); // Reply for swid B
        }
        const int beforeWrite = int(state->writes.size());
        QVERIFY2(host.renderFrame({qRgb(0xaa, 0xbb, 0xcc), qRgb(0x44, 0x55, 0x66)}), qPrintable(host.error()));
        QVERIFY(!host.absent());
        QVERIFY(!host.failed());
        QCOMPARE(int(state->writes.size()) - beforeWrite, 1);
        QCOMPARE(state->writes.last(), expectedZoneEffectPacket(0x04, 0, 1, 0xaa, 0xbb, 0xcc));

        verifyAllowedPackets(state->writes, *state);
    }

    void setSwControlExactBytesAndFailureModes()
    {
        // 1. Non-echoing replies to setSwControl(1, 0) fail the host and send no setZoneEffect.
        const QList<QPair<uchar, uchar>> badEchoes{{0x01, 0x01}, {0x00, 0x00}, {0x02, 0x00}};
        for (const auto &bad : badEchoes) {
            auto state = std::make_shared<FakeHeadsetState>();
            state->lightingIndex = 0x09;
            state->badSwControlReply = true;
            state->badSwControlP0 = bad.first;
            state->badSwControlP1 = bad.second;

            FakeG733Transport transport(state);
            PluginHost host(&transport);
            QStringList logs;
            connect(&host, &PluginHost::messageLogged, this, [&](const QString &msg) { logs.append(msg); });

            QVERIFY(host.load(pluginPath()));
            QVERIFY(validate(host));
            QVERIFY2(host.initialize(), qPrintable(host.error()));

            bool ok = true;
            for (int call = 0; ok && call < 15; ++call) {
                const int before = int(state->writes.size());
                ok = host.renderFrame(sampleFrame());
                QVERIFY(int(state->writes.size()) - before <= 2);
            }
            QVERIFY(!ok);
            QVERIFY(host.failed());
            QVERIFY(!host.absent());
            QVERIFY(host.error().contains("software control rejected"));

            // Last write was exact 20-byte setSwControl(1, 0); zero setZoneEffect writes sent.
            QCOMPARE(state->writes.last(), expectedSwControlPacket(0x09, 0x01, 0x00));
            for (const auto &p : state->writes) {
                QVERIFY(!isSetZoneEffect(p, *state));
            }

            // Shutdown on failed host sends nothing.
            const int failedCount = int(state->writes.size());
            QVERIFY(!host.shutdown(false));
            QCOMPARE(int(state->writes.size()), failedCount);

            verifyAllowedPackets(state->writes, *state);
            verifyUnitIdNotLeaked(logs, host.error(), state->unitId);
        }

        // 2. Error reply or timeout to setSwControl(1, 0) marks absent (not failed), sends no
        // setZoneEffect, and recovery re-runs the full gate before setSwControl and writes.
        for (const auto faultMode : {HeadsetMode::ErrorReply, HeadsetMode::Timeout}) {
            auto state = std::make_shared<FakeHeadsetState>();
            state->lightingIndex = 0x09;
            state->swControlModeOverride = faultMode;

            FakeG733Transport transport(state);
            PluginHost host(&transport);
            QVERIFY(host.load(pluginPath()));
            QVERIFY(validate(host));
            QVERIFY2(host.initialize(), qPrintable(host.error()));

            for (int call = 0; !host.absent() && call < 15; ++call) {
                const int before = int(state->writes.size());
                QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
                QVERIFY(int(state->writes.size()) - before <= 2);
            }
            QVERIFY(host.absent());
            QVERIFY(!host.failed());
            QCOMPARE(state->writes.last(), expectedSwControlPacket(0x09, 0x01, 0x00));
            for (const auto &p : state->writes) {
                QVERIFY(!isSetZoneEffect(p, *state));
            }

            // Restore online replies: recovery polls, then re-runs the full gate, setSwControl, and writes.
            state->swControlModeOverride = HeadsetMode::Online;
            QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
            QVERIFY(!host.absent());
            const int afterPresentIndex = int(state->writes.size());

            QVERIFY(driveUntilSwControlAndBothZones(host, state, sampleFrame()));
            const auto recoveryWrites = state->writes.mid(afterPresentIndex);
            const int gateEnd = fullGateEndIndex(recoveryWrites, *state);
            QVERIFY(gateEnd >= 0);
            verifyOnlyGateQueries(recoveryWrites.mid(0, gateEnd + 1), *state);
            QCOMPARE(recoveryWrites[gateEnd + 1], expectedSwControlPacket(0x09, 0x01, 0x00));
            QCOMPARE(recoveryWrites[gateEnd + 2], expectedZoneEffectPacket(0x09, 0, 1, 0x11, 0x22, 0x33));
            QCOMPARE(recoveryWrites[gateEnd + 3], expectedZoneEffectPacket(0x09, 1, 1, 0x44, 0x55, 0x66));

            verifyAllowedPackets(state->writes, *state);
        }
    }

    void fixedColorWritesChangedZonesOnlyAndPeriodicRewrite()
    {
        auto state = std::make_shared<FakeHeadsetState>();
        // Non-default feature index and non-default fixed-color effect indices (2 and 3).
        // With zone 0 fixed at index 2 (3 queries) and zone 1 fixed at index 3 (4 queries):
        // gate has 12 + 3 + 4 = 19 requests; even-count test uses default zone 0 idx 1 / zone 1 idx 2
        // to test setSwControl + 1 zone in the same call too.
        state->lightingIndex = 0x09;
        state->zones = {
            {0x0002, {0x0000, 0x000a, 0x0001, 0x0003}, -1, -1}, // fixed at index 2 (3 queries)
            {0x0001, {0x0000, 0x0003, 0x0001, 0x000a}, -1, -1}  // fixed at index 2 (3 queries) -> 18 gate requests (even)
        };

        FakeG733Transport transport(state);
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));
        QVERIFY2(host.initialize(), qPrintable(host.error()));

        // Gate has 18 requests: Initialize (2) + 8 Render calls (16).
        for (int call = 0; call < 8; ++call) {
            const int before = int(state->writes.size());
            QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
            QCOMPARE(int(state->writes.size()) - before, 2);
        }
        verifyOnlyGateQueries(state->writes, *state);

        // Next Render call sends setSwControl(1, 0) + zone 0 ONLY (at most 2 requests per call).
        const int beforeSwCtrl = int(state->writes.size());
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QCOMPARE(int(state->writes.size()) - beforeSwCtrl, 2);
        QCOMPARE(state->writes[beforeSwCtrl], expectedSwControlPacket(0x09, 0x01, 0x00));
        QCOMPARE(state->writes[beforeSwCtrl + 1], expectedZoneEffectPacket(0x09, 0, 2, 0x11, 0x22, 0x33));

        // Following Render call writes zone 1 only (zone 0 already acknowledged).
        const int beforeZone1 = int(state->writes.size());
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QCOMPARE(int(state->writes.size()) - beforeZone1, 1);
        QCOMPARE(state->writes[beforeZone1], expectedZoneEffectPacket(0x09, 1, 2, 0x44, 0x55, 0x66));

        // Unchanged colors send nothing.
        const int beforeSame = int(state->writes.size());
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QCOMPARE(int(state->writes.size()), beforeSame);

        // Change only zone 0 -> only zone 0 written.
        const QList<QRgb> zone0Changed{qRgb(0xfe, 0x01, 0x7f), qRgb(0x44, 0x55, 0x66)};
        const int beforeZ0Change = int(state->writes.size());
        QVERIFY2(host.renderFrame(zone0Changed), qPrintable(host.error()));
        QCOMPARE(int(state->writes.size()) - beforeZ0Change, 1);
        QCOMPARE(state->writes.last(), expectedZoneEffectPacket(0x09, 0, 2, 0xfe, 0x01, 0x7f));

        // Change only zone 1 -> only zone 1 written.
        const QList<QRgb> zone1Changed{qRgb(0xfe, 0x01, 0x7f), qRgb(0x10, 0x20, 0x30)};
        const int beforeZ1Change = int(state->writes.size());
        QVERIFY2(host.renderFrame(zone1Changed), qPrintable(host.error()));
        QCOMPARE(int(state->writes.size()) - beforeZ1Change, 1);
        QCOMPARE(state->writes.last(), expectedZoneEffectPacket(0x09, 1, 2, 0x10, 0x20, 0x30));

        // Change both zones -> both zones written in a single call (2 requests).
        const QList<QRgb> bothChanged{qRgb(0x05, 0x06, 0x07), qRgb(0x08, 0x09, 0x0a)};
        const int beforeBoth = int(state->writes.size());
        QVERIFY2(host.renderFrame(bothChanged), qPrintable(host.error()));
        QCOMPARE(int(state->writes.size()) - beforeBoth, 2);
        QCOMPARE(state->writes[beforeBoth], expectedZoneEffectPacket(0x09, 0, 2, 0x05, 0x06, 0x07));
        QCOMPARE(state->writes[beforeBoth + 1], expectedZoneEffectPacket(0x09, 1, 2, 0x08, 0x09, 0x0a));

        // Periodic rewrite: within every 50 Render calls with unchanged colors, both zones are rewritten
        // (verified across two consecutive 50-call windows = full 100-call settle run).
        for (int window = 0; window < 2; ++window) {
            const int windowStart = int(state->writes.size());
            for (int i = 0; i < 50; ++i) {
                const int before = int(state->writes.size());
                QVERIFY2(host.renderFrame(bothChanged), qPrintable(host.error()));
                QVERIFY(int(state->writes.size()) - before <= 2);
                QVERIFY(!host.absent());
                QVERIFY(!host.failed());
            }
            bool rewroteZone0 = false;
            bool rewroteZone1 = false;
            for (int i = windowStart; i < state->writes.size(); ++i) {
                if (state->writes[i] == expectedZoneEffectPacket(0x09, 0, 2, 0x05, 0x06, 0x07)) {
                    rewroteZone0 = true;
                }
                if (state->writes[i] == expectedZoneEffectPacket(0x09, 1, 2, 0x08, 0x09, 0x0a)) {
                    rewroteZone1 = true;
                }
            }
            QVERIFY2(rewroteZone0, "Zone 0 was not rewritten within 50 unchanged Render calls");
            QVERIFY2(rewroteZone1, "Zone 1 was not rewritten within 50 unchanged Render calls");
        }

        verifyAllowedPackets(state->writes, *state);
    }

    void headsetOffMidRunDuringWriteRecoversCleanly_data()
    {
        QTest::addColumn<int>("offMode");
        QTest::addColumn<int>("failOnWriteOffset");
        QTest::newRow("error-on-zone-0") << int(HeadsetMode::ErrorReply) << 0;
        QTest::newRow("timeout-on-zone-0") << int(HeadsetMode::Timeout) << 0;
        QTest::newRow("error-on-zone-1") << int(HeadsetMode::ErrorReply) << 1;
        QTest::newRow("timeout-on-zone-1") << int(HeadsetMode::Timeout) << 1;
        QTest::newRow("receiver-only-on-zone-0") << int(HeadsetMode::ReceiverOnly) << 0;
        QTest::newRow("receiver-only-on-zone-1") << int(HeadsetMode::ReceiverOnly) << 1;
    }

    void headsetOffMidRunDuringWriteRecoversCleanly()
    {
        QFETCH(int, offMode);
        QFETCH(int, failOnWriteOffset);

        auto state = std::make_shared<FakeHeadsetState>();
        state->lightingIndex = 0x09;
        FakeG733Transport transport(state);
        PluginHost host(&transport);
        QStringList logs;
        connect(&host, &PluginHost::messageLogged, this, [&](const QString &msg) { logs.append(msg); });

        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QVERIFY(driveUntilSwControlAndBothZones(host, state, sampleFrame()));
        QVERIFY(!host.absent());
        QVERIFY(!host.failed());

        // Turn headset off mid-run during a setZoneEffect write (either zone 0 or zone 1).
        state->zoneEffectFaultMode = HeadsetMode(offMode);
        state->zoneEffectFailAfterWrites = state->zoneEffectWriteCount + failOnWriteOffset;
        const QList<QRgb> nextColor{qRgb(0xaa, 0x11, 0x22), qRgb(0xbb, 0x33, 0x44)};
        const int beforeOff = int(state->writes.size());
        QVERIFY2(host.renderFrame(nextColor), qPrintable(host.error()));
        QVERIFY(host.absent());
        QVERIFY(!host.failed());
        QCOMPARE(int(state->writes.size()) - beforeOff, failOnWriteOffset + 1);

        // Keep headset fully offline for two absent polls: only gate queries, zero lighting writes.
        state->zoneEffectFailAfterWrites = -1;
        state->mode = HeadsetMode(offMode);
        const int absentStart = int(state->writes.size());
        for (int poll = 0; poll < 2; ++poll) {
            const int before = int(state->writes.size());
            QVERIFY2(host.renderFrame(nextColor), qPrintable(host.error()));
            QVERIFY(host.absent());
            QVERIFY(!host.failed());
            verifyAbsentPoll(state->writes.mid(before), *state);
        }

        // Headset turns back on: recovery detects it, re-runs full gate, setSwControl(1, 0),
        // then writes BOTH zones even if the frame matches the pre-absence color.
        state->mode = HeadsetMode::Online;
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QVERIFY(!host.absent());
        QVERIFY(!host.failed());
        const int recoveryStart = int(state->writes.size());

        // Advance until both zones have been written after recovery.
        bool sawZone0After = false;
        bool sawZone1After = false;
        for (int call = 0; call < 15 && !(sawZone0After && sawZone1After); ++call) {
            const int before = int(state->writes.size());
            QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
            QVERIFY(int(state->writes.size()) - before <= 2);
            QVERIFY(!host.absent());
            QVERIFY(!host.failed());
            for (int i = before; i < state->writes.size(); ++i) {
                if (state->writes[i] == expectedZoneEffectPacket(0x09, 0, 1, 0x11, 0x22, 0x33)) {
                    sawZone0After = true;
                }
                if (state->writes[i] == expectedZoneEffectPacket(0x09, 1, 1, 0x44, 0x55, 0x66)) {
                    sawZone1After = true;
                }
            }
        }
        QVERIFY(sawZone0After);
        QVERIFY(sawZone1After);

        // Verify zero lighting writes between turning off and completing the restarted gate.
        const int recoveryGateEnd = fullGateEndIndex(state->writes.mid(recoveryStart), *state);
        QVERIFY(recoveryGateEnd >= 0);
        const int absoluteGateEnd = recoveryStart + recoveryGateEnd;
        verifyOnlyGateQueries(state->writes.mid(absentStart, absoluteGateEnd - absentStart + 1), *state);

        // Immediately after the restarted gate: setSwControl(1, 0), then both zones written.
        QCOMPARE(state->writes[absoluteGateEnd + 1], expectedSwControlPacket(0x09, 0x01, 0x00));
        QCOMPARE(state->writes[absoluteGateEnd + 2], expectedZoneEffectPacket(0x09, 0, 1, 0x11, 0x22, 0x33));
        QCOMPARE(state->writes[absoluteGateEnd + 3], expectedZoneEffectPacket(0x09, 1, 1, 0x44, 0x55, 0x66));

        verifyAllowedPackets(state->writes, *state);
        verifyUnitIdNotLeaked(logs, host.error(), state->unitId);
    }

    void shutdownReleaseAndEdgeCases()
    {
        // 1. Shutdown(false) and Shutdown(true) after control: send exact 20-byte setSwControl(0, 0) once.
        for (const bool suspending : {false, true}) {
            auto state = std::make_shared<FakeHeadsetState>();
            state->lightingIndex = 0x09;
            FakeG733Transport transport(state);
            PluginHost host(&transport);
            QVERIFY(host.load(pluginPath()));
            QVERIFY(validate(host));
            QVERIFY2(host.initialize(), qPrintable(host.error()));
            QVERIFY(driveUntilSwControlAndBothZones(host, state, sampleFrame()));

            const int beforeShutdown = int(state->writes.size());
            QVERIFY2(host.shutdown(suspending), qPrintable(host.error()));
            QVERIFY(!host.failed());
            QCOMPARE(int(state->writes.size()) - beforeShutdown, 1);
            QCOMPARE(state->writes.last(), expectedSwControlPacket(0x09, 0x00, 0x00));

            // Never sent twice, even if Shutdown is invoked again directly.
            const int afterShutdown = int(state->writes.size());
            QVERIFY(!module(host).property("Shutdown").call({suspending}).isError());
            QCOMPARE(int(state->writes.size()), afterShutdown);
            verifyAllowedPackets(state->writes, *state);
        }

        // 2. Shutdown before software control is acquired (mid-gate): sends nothing.
        {
            auto state = std::make_shared<FakeHeadsetState>();
            FakeG733Transport transport(state);
            PluginHost host(&transport);
            QVERIFY(host.load(pluginPath()));
            QVERIFY(validate(host));
            QVERIFY2(host.initialize(), qPrintable(host.error()));
            QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));

            const int beforeShutdown = int(state->writes.size());
            QVERIFY2(host.shutdown(false), qPrintable(host.error()));
            QCOMPARE(int(state->writes.size()), beforeShutdown);
            verifyOnlyGateQueries(state->writes, *state);
        }

        // 3. Shutdown when headset is absent (even if control was acquired earlier): sends nothing.
        {
            auto state = std::make_shared<FakeHeadsetState>();
            FakeG733Transport transport(state);
            PluginHost host(&transport);
            QVERIFY(host.load(pluginPath()));
            QVERIFY(validate(host));
            QVERIFY2(host.initialize(), qPrintable(host.error()));
            QVERIFY(driveUntilSwControlAndBothZones(host, state, sampleFrame()));

            state->mode = HeadsetMode::Timeout;
            QVERIFY2(host.renderFrame({qRgb(0x99, 0x88, 0x77), qRgb(0x66, 0x55, 0x44)}), qPrintable(host.error()));
            QVERIFY(host.absent());

            const int beforeShutdown = int(state->writes.size());
            QVERIFY2(host.shutdown(false), qPrintable(host.error()));
            QCOMPARE(int(state->writes.size()), beforeShutdown);
            verifyAllowedPackets(state->writes, *state);
        }

        // 4. Shutdown with error reply, timeout, non-echoing reply, or short write does not fail
        // and logs a short message without any unit ID.
        enum class ReleaseFault { ErrorReply, Timeout, BadEcho, ShortWrite };
        for (const auto fault : {ReleaseFault::ErrorReply, ReleaseFault::Timeout,
                                 ReleaseFault::BadEcho, ReleaseFault::ShortWrite}) {
            auto state = std::make_shared<FakeHeadsetState>();
            state->lightingIndex = 0x09;
            FakeG733Transport transport(state);
            PluginHost host(&transport);
            QStringList logs;
            connect(&host, &PluginHost::messageLogged, this, [&](const QString &msg) { logs.append(msg); });

            QVERIFY(host.load(pluginPath()));
            QVERIFY(validate(host));
            QVERIFY2(host.initialize(), qPrintable(host.error()));
            QVERIFY(driveUntilSwControlAndBothZones(host, state, sampleFrame()));

            if (fault == ReleaseFault::ErrorReply) {
                state->swControlModeOverride = HeadsetMode::ErrorReply;
            } else if (fault == ReleaseFault::Timeout) {
                state->swControlModeOverride = HeadsetMode::Timeout;
            } else if (fault == ReleaseFault::BadEcho) {
                state->badSwControlReply = true;
                state->badSwControlP0 = 0x01;
                state->badSwControlP1 = 0x00;
            } else if (fault == ReleaseFault::ShortWrite) {
                state->writeShortNext = true;
            }

            const int logsBefore = logs.size();
            const int beforeShutdown = int(state->writes.size());
            QVERIFY2(host.shutdown(false), qPrintable(host.error()));
            QVERIFY(!host.failed());
            QCOMPARE(int(state->writes.size()) - beforeShutdown, 1);
            QCOMPARE(state->writes.last(), expectedSwControlPacket(0x09, 0x00, 0x00));
            QVERIFY2(logs.size() > logsBefore, "Expected Shutdown to log a short message on release failure");
            verifyAllowedPackets(state->writes, *state);
            verifyUnitIdNotLeaked(logs, host.error(), state->unitId);
        }
    }

    void eachGateStepFailsNotThisDevice_data()
    {
        QTest::addColumn<QString>("fault");
        QTest::addColumn<int>("maxExpectedWrites");
        QTest::newRow("bad-ping") << QString("bad-ping") << 1;
        QTest::newRow("hidpp-1.0") << QString("hidpp-1.0") << 1;
        QTest::newRow("missing-0003") << QString("missing-0003") << 2;
        QTest::newRow("invalid-0003-ff") << QString("invalid-0003-ff") << 2;
        QTest::newRow("wrong-model-id") << QString("wrong-model-id") << 3;
        QTest::newRow("missing-0005") << QString("missing-0005") << 4;
        QTest::newRow("wrong-device-type") << QString("wrong-device-type") << 5;
        QTest::newRow("wrong-name-length") << QString("wrong-name-length") << 6;
        QTest::newRow("wrong-name-chunk-0") << QString("wrong-name-chunk-0") << 7;
        QTest::newRow("wrong-name-chunk-1") << QString("wrong-name-chunk-1") << 8;
        QTest::newRow("missing-8070") << QString("missing-8070") << 9;
        QTest::newRow("wrong-zone-count") << QString("wrong-zone-count") << 10;
        QTest::newRow("missing-ext-cap") << QString("missing-ext-cap") << 10;
        QTest::newRow("wrong-zone-0-location") << QString("wrong-zone-0-location") << 11;
        QTest::newRow("wrong-zone-1-location") << QString("wrong-zone-1-location") << 12;
        QTest::newRow("zone-0-zero-effects") << QString("zone-0-zero-effects") << 11;
        QTest::newRow("zone-0-no-fixed") << QString("zone-0-no-fixed") << 16;
        QTest::newRow("zone-1-no-fixed") << QString("zone-1-no-fixed") << 18;
        QTest::newRow("zone-effect-mismatch") << QString("zone-effect-mismatch") << 13;
        QTest::newRow("truncated-reply") << QString("truncated-reply") << 1;
    }

    void eachGateStepFailsNotThisDevice()
    {
        QFETCH(QString, fault);
        QFETCH(int, maxExpectedWrites);

        auto state = std::make_shared<FakeHeadsetState>();
        if (fault == "bad-ping") {
            state->echoPing = false;
            state->badPing = 0x00;
        } else if (fault == "hidpp-1.0") {
            state->protocolMajor = 1;
        } else if (fault == "missing-0003") {
            state->deviceInfoIndex = 0;
        } else if (fault == "invalid-0003-ff") {
            state->deviceInfoIndex = 0xff;
        } else if (fault == "wrong-model-id") {
            state->modelId = 0x0afe;
        } else if (fault == "missing-0005") {
            state->deviceNameIndex = 0;
        } else if (fault == "wrong-device-type") {
            state->deviceType = 3;
        } else if (fault == "wrong-name-length") {
            state->reportedNameLength = 18;
        } else if (fault == "wrong-name-chunk-0") {
            state->deviceName = "G933 Gaming Headset";
        } else if (fault == "wrong-name-chunk-1") {
            state->deviceName = "G733 Gaming Headxyz";
        } else if (fault == "missing-8070") {
            state->lightingIndex = 0;
        } else if (fault == "wrong-zone-count") {
            state->zoneCount = 1;
        } else if (fault == "missing-ext-cap") {
            state->extendedCaps = 0x0002;
        } else if (fault == "wrong-zone-0-location") {
            state->zones[0].location = 0x0001;
        } else if (fault == "wrong-zone-1-location") {
            state->zones[1].location = 0x0002;
        } else if (fault == "zone-0-zero-effects") {
            state->zones[0].effects.clear();
        } else if (fault == "zone-0-no-fixed") {
            state->zones[0].effects = {0x0000, 0x000a, 0x0003, 0x0002};
        } else if (fault == "zone-1-no-fixed") {
            state->zones[1].effects = {0x0000, 0x000a, 0x0003, 0x0002};
        } else if (fault == "zone-effect-mismatch") {
            state->zones[0].echoEffectIndex = 7;
        } else if (fault == "truncated-reply") {
            state->truncateReplyAtWrite = 0;
        }

        FakeG733Transport transport(state);
        PluginHost host(&transport);
        QStringList logs;
        connect(&host, &PluginHost::messageLogged, this, [&](const QString &msg) { logs.append(msg); });

        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));

        bool ok = host.initialize();
        for (int i = 0; ok && i < 20; ++i) {
            const int before = int(state->writes.size());
            ok = host.renderFrame(sampleFrame());
            QVERIFY(int(state->writes.size()) - before <= 2);
        }

        QVERIFY2(!ok, qPrintable("Expected failure for fault: " + fault));
        QVERIFY(host.failed());
        QVERIFY(!host.absent());
        QVERIFY(!host.error().isEmpty());
        // Gate must stop at the first mismatch without running later steps.
        QCOMPARE(int(state->writes.size()), maxExpectedWrites);

        // Once failed, nothing more may be sent to that endpoint.
        const int failedCount = int(state->writes.size());
        QVERIFY(!host.renderFrame(sampleFrame()));
        QVERIFY(!host.shutdown(false));
        QVERIFY(!module(host).property("Render").call().isError());
        QCOMPARE(int(state->writes.size()), failedCount);

        verifyOnlyGateQueries(state->writes, *state);
        verifyUnitIdNotLeaked(logs, host.error(), state->unitId);
    }

    void absentAtStartThenTurnsOn_data()
    {
        QTest::addColumn<int>("offMode");
        QTest::newRow("hidpp-error-reply") << int(HeadsetMode::ErrorReply);
        QTest::newRow("read-timeout") << int(HeadsetMode::Timeout);
    }

    void absentAtStartThenTurnsOn()
    {
        QFETCH(int, offMode);
        auto state = std::make_shared<FakeHeadsetState>();
        state->mode = HeadsetMode(offMode);
        FakeG733Transport transport(state);
        PluginHost host(&transport);
        QStringList logs;
        connect(&host, &PluginHost::messageLogged, this, [&](const QString &msg) { logs.append(msg); });

        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));

        QElapsedTimer timer;
        timer.start();
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QVERIFY2(timer.elapsed() < 200, "Absent Initialize must stay fast when reads time out");
        QVERIFY(host.absent());
        QVERIFY(!host.failed());
        QCOMPARE(int(state->writes.size()), 1);
        // Only the first gate step (getProtocolVersion) is sent while absent.
        QCOMPARE(uchar(state->writes[0][2]), uchar(0x00));
        QCOMPARE((uchar(state->writes[0][3]) >> 4) & 0x0f, 1);

        // Two absent polls while still off: gate queries only, staying absent and fast.
        for (int poll = 0; poll < 2; ++poll) {
            const int before = int(state->writes.size());
            timer.restart();
            QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
            QVERIFY2(timer.elapsed() < 200, "Absent poll must stay fast when reads time out");
            QVERIFY(host.absent());
            QVERIFY(!host.failed());
            verifyAbsentPoll(state->writes.mid(before), *state);
        }

        // Headset powers on: the next poll detects it and reports present.
        state->mode = HeadsetMode::Online;
        const int beforeRecover = int(state->writes.size());
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QVERIFY(!host.absent());
        QVERIFY(!host.failed());
        verifyAbsentPoll(state->writes.mid(beforeRecover), *state);

        // After returning to present, the entire gate runs from step 1 before completion.
        const int afterPresentIndex = int(state->writes.size());
        for (int call = 0; call < 12; ++call) {
            const int before = int(state->writes.size());
            QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
            QVERIFY(int(state->writes.size()) - before <= 2);
            QVERIFY(!host.absent());
            QVERIFY(!host.failed());
        }

        const auto recoveryWrites = state->writes.mid(afterPresentIndex);
        const int gateEnd = fullGateEndIndex(recoveryWrites, *state);
        QVERIFY(gateEnd >= 0);
        // No lighting write may happen before the full gate passes after recovery.
        verifyOnlyGateQueries(state->writes.mid(0, afterPresentIndex + gateEnd + 1), *state);
        QCOMPARE(recoveryWrites[gateEnd + 1], expectedSwControlPacket(0x04, 0x01, 0x00));
        QCOMPARE(recoveryWrites[gateEnd + 2], expectedZoneEffectPacket(0x04, 0, 1, 0x11, 0x22, 0x33));
        QCOMPARE(recoveryWrites[gateEnd + 3], expectedZoneEffectPacket(0x04, 1, 1, 0x44, 0x55, 0x66));
        verifyAllowedPackets(state->writes, *state);
        verifyUnitIdNotLeaked(logs, host.error(), state->unitId);
    }

    void receiverAnsweringForHeadsetStaysAbsent()
    {
        auto state = std::make_shared<FakeHeadsetState>();
        state->lightingIndex = 0x09;
        state->mode = HeadsetMode::ReceiverOnly;
        FakeG733Transport transport(state);
        PluginHost host(&transport);
        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));

        // Identification is answered by the receiver, so absence shows at the first lighting query.
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        for (int call = 0; !host.absent() && call < 6; ++call) {
            QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        }
        QVERIFY(host.absent());
        QCOMPARE(int(state->writes.size()), 10);

        // It must not flap back to present while the headset stays off.
        const auto verifyStaysAbsent = [&] {
            for (int poll = 0; poll < 5; ++poll) {
                const int before = int(state->writes.size());
                QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
                QVERIFY(host.absent());
                QVERIFY(!host.failed());
                verifyAbsentPoll(state->writes.mid(before), *state);
            }
        };
        verifyStaysAbsent();
        verifyOnlyGateQueries(state->writes, *state);

        state->mode = HeadsetMode::Online;
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QVERIFY(!host.absent());
        const int restart = int(state->writes.size());
        QVERIFY(driveUntilSwControlAndBothZones(host, state, sampleFrame()));
        const auto recovered = state->writes.mid(restart);
        const int gateEnd = fullGateEndIndex(recovered, *state);
        QVERIFY(gateEnd >= 0);
        verifyOnlyGateQueries(recovered.mid(0, gateEnd + 1), *state);

        // Switched off with an unchanged color: the next idle presence query notices it.
        state->mode = HeadsetMode::ReceiverOnly;
        QTest::qWait(2000);
        const int beforeIdle = int(state->writes.size());
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QVERIFY(host.absent());
        QCOMPARE(int(state->writes.size()) - beforeIdle, 1);
        QCOMPARE(state->writes.last().left(4), QByteArray::fromHex("11ff090a"));
        verifyStaysAbsent();
        verifyAllowedPackets(state->writes, *state);
    }

    void absentMidGateRestartsFullGate_data()
    {
        QTest::addColumn<int>("offMode");
        QTest::newRow("hidpp-error-reply") << int(HeadsetMode::ErrorReply);
        QTest::newRow("read-timeout") << int(HeadsetMode::Timeout);
    }

    void absentMidGateRestartsFullGate()
    {
        QFETCH(int, offMode);
        auto state = std::make_shared<FakeHeadsetState>();
        FakeG733Transport transport(state);
        PluginHost host(&transport);

        QVERIFY(host.load(pluginPath()));
        QVERIFY(validate(host));

        // Complete part of the gate (6 requests: through getDeviceNameCount).
        QVERIFY2(host.initialize(), qPrintable(host.error()));
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QVERIFY(!host.absent());
        QCOMPARE(int(state->writes.size()), 6);

        // Headset drops off mid-gate (during getDeviceName).
        state->mode = HeadsetMode(offMode);
        const int beforeDrop = int(state->writes.size());
        QElapsedTimer timer;
        timer.start();
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QVERIFY(timer.elapsed() < 200);
        QVERIFY(host.absent());
        QVERIFY(!host.failed());
        QCOMPARE(int(state->writes.size()) - beforeDrop, 1);

        const int beforePoll = int(state->writes.size());
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QVERIFY(host.absent());
        verifyAbsentPoll(state->writes.mid(beforePoll), *state);

        // Headset turns back on: recovers and restarts the whole gate from step 1.
        state->mode = HeadsetMode::Online;
        QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
        QVERIFY(!host.absent());
        const int restartIndex = int(state->writes.size());
        for (int call = 0; call < 12; ++call) {
            const int before = int(state->writes.size());
            QVERIFY2(host.renderFrame(sampleFrame()), qPrintable(host.error()));
            QVERIFY(int(state->writes.size()) - before <= 2);
            QVERIFY(!host.absent());
            QVERIFY(!host.failed());
        }

        const auto restartWrites = state->writes.mid(restartIndex);
        const int gateEnd = fullGateEndIndex(restartWrites, *state);
        QVERIFY(gateEnd >= 0);
        // No lighting write may happen before the restarted full gate completes.
        verifyOnlyGateQueries(state->writes.mid(0, restartIndex + gateEnd + 1), *state);
        QCOMPARE(restartWrites[gateEnd + 1], expectedSwControlPacket(0x04, 0x01, 0x00));
        QCOMPARE(restartWrites[gateEnd + 2], expectedZoneEffectPacket(0x04, 0, 1, 0x11, 0x22, 0x33));
        QCOMPARE(restartWrites[gateEnd + 3], expectedZoneEffectPacket(0x04, 1, 1, 0x44, 0x55, 0x66));
        verifyAllowedPackets(state->writes, *state);
    }

    void deviceManagerAbsentToPresentAndIdleAbsence()
    {
        QTemporaryDir pluginsDir;
        QVERIFY(QFile::copy(pluginPath(), pluginsDir.filePath("logitech-g733.js")));

        auto state = std::make_shared<FakeHeadsetState>();
        state->mode = HeadsetMode::ErrorReply;
        FakeG733Enumerator enumerator(state);
        DeviceManager manager(&enumerator, {pluginsDir.path()});
        const QString id = enumerator.endpointId();
        const auto deviceState = [&] {
            for (const auto &value : manager.devices()) {
                const auto obj = value.toObject();
                if (obj.value("id").toString() == id) {
                    return obj;
                }
            }
            return QJsonObject{};
        };

        manager.start();
        QTRY_COMPARE(deviceState().value("state").toString(), QString("absent"));
        QCOMPARE(deviceState().value("error").toString(), QString());

        // Frames submitted while absent are discarded by DeviceManager.
        manager.setFrame(id, sampleFrame());
        QCOMPARE(manager.renderedFrames(id), quint64(0));

        // Turn headset on and wait for the absent poll (RefreshInterval = 2000 ms).
        state->setMode(HeadsetMode::Online);
        QTRY_COMPARE_WITH_TIMEOUT(deviceState().value("state").toString(), QString("running"), 5000);
        QCOMPARE(deviceState().value("error").toString(), QString());

        // Deliver frames to advance the full gate, setSwControl(1, 0), and initial zone writes.
        for (int i = 1; i <= 10; ++i) {
            manager.setFrame(id, sampleFrame());
            QTRY_COMPARE(manager.renderedFrames(id), quint64(i));
        }
        const auto runningWrites = state->snapshotWrites();
        const int gateEnd = fullGateEndIndex(runningWrites, *state);
        QVERIFY(gateEnd >= 0);
        verifyOnlyGateQueries(runningWrites.mid(0, gateEnd + 1), *state);
        QVERIFY(runningWrites.size() >= gateEnd + 4);
        QCOMPARE(runningWrites[gateEnd + 1], expectedSwControlPacket(0x04, 0x01, 0x00));
        QCOMPARE(runningWrites[gateEnd + 2], expectedZoneEffectPacket(0x04, 0, 1, 0x11, 0x22, 0x33));
        QCOMPARE(runningWrites[gateEnd + 3], expectedZoneEffectPacket(0x04, 1, 1, 0x44, 0x55, 0x66));
        QCOMPARE(deviceState().value("state").toString(), QString("running"));

        // Switch headset off while idle (no more frames): the running refresh query notices it.
        // The receiver keeps answering identification, as the real one does.
        state->setMode(HeadsetMode::ReceiverOnly);
        QTRY_COMPARE_WITH_TIMEOUT(deviceState().value("state").toString(), QString("absent"), 5000);
        QCOMPARE(deviceState().value("error").toString(), QString());

        const int beforeShutdown = state->writeCount();
        manager.shutdown();
        QCOMPARE(state->writeCount(), beforeShutdown);

        verifyAllowedPackets(state->snapshotWrites(), *state);
    }
};

int runLogitechG733Tests(int argc, char **argv)
{
    LogitechG733Tests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "logitech_g733_tests.moc"
