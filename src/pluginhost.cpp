#include "pluginhost.h"
#include "parameters.h"
#include "smbustransport.h"

#include <QDebug>
#include <QFileInfo>
#include <QJSEngine>
#include <QRect>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QSet>
#include <QThread>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {
bool integer(const QJSValue &v, int low, int high)
{
    return v.isNumber() && std::isfinite(v.toNumber()) && v.toNumber() >= low
        && v.toNumber() <= high && std::floor(v.toNumber()) == v.toNumber();
}


}

// One watchdog sleeps between calls; the render loop never creates native threads.
struct PluginHost::Watchdog
{
    std::mutex mutex;
    std::condition_variable changed;
    bool stopping = false;
    bool armed = false;
    bool expired = false;
    quint64 generation = 0;
    std::chrono::steady_clock::time_point deadline;
    std::thread thread;

    explicit Watchdog(QJSEngine *engine) : thread([this, engine] {
        std::unique_lock<std::mutex> lock(mutex);
        while (!stopping) {
            changed.wait(lock, [this] { return stopping || armed; });
            if (stopping) {
                break;
            }
            const auto current = generation;
            const auto due = deadline;
            if (!changed.wait_until(lock, due, [this, current] {
                return stopping || !armed || generation != current;
            })) {
                expired = true;
                armed = false;
                // Qt explicitly permits interruption from another thread.
                engine->setInterrupted(true);
            }
        }
    }) {}

    ~Watchdog()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        changed.notify_one();
        thread.join();
    }
};

PluginHost::PluginHost(Transport *transport, int budgetMs, QObject *parent)
    : QObject(parent), m_engine(new QJSEngine(this)), m_transport(transport),
      m_budgetMs(qBound(1, budgetMs, 60000))
{
    m_watchdog = std::make_unique<Watchdog>(m_engine);
    QJSValue result;
    guarded(QStringLiteral("Setup"), [&] {
        // Capture intrinsics before module evaluation; plugin globals never construct host wrappers.
        m_helpers = m_engine->evaluate(QStringLiteral(R"JS(
        (function() {
            const freeze = Object.freeze;
            const defineProperty = Object.defineProperty;
            const create = Object.create;
            const assign = Object.assign;
            const ProxyType = Proxy;
            const TypeErrorType = TypeError;
            const ErrorType = Error;
            const apply = Reflect.apply;
            const isArray = Array.isArray;
            const Bytes = Uint8Array;
            return {
                device(bridge) {
                    const device = {};
                    for (const key of ['write', 'read', 'sendFeatureReport', 'getFeatureReport',
                                       'color', 'colors', 'setLeds', 'setSize', 'setZones', 'pause', 'log', 'property']) {
                        device[key] = function(...args) { return bridge[key](...args); };
                    }
                    device.setAbsent = absent => bridge.setAbsent(absent);
                    const smbus = freeze({
                        readByteData: command => bridge.smbusOperation(0, command, undefined),
                        writeByteData: (command, value) => bridge.smbusOperation(1, command, value),
                        writeWordData: (command, word) => bridge.smbusOperation(2, command, word),
                        writeBlockData: (command, bytes) => bridge.smbusOperation(3, command, bytes)
                    });
                    defineProperty(device, 'smbus', {
                        get: function() { return bridge.smbusAvailable() ? smbus : undefined; }
                    });
                    defineProperty(device, 'name', {
                        get: function() { return bridge.name; },
                        set: function(value) { bridge.name = value; }
                    });
                    return freeze(device);
                },
                probe(bridge) {
                    return new ProxyType(freeze(assign(create(null), {
                        readByteData: command => bridge.smbusOperation(0, command, undefined)
                    })), {
                        get(target, key) {
                            if (key !== 'readByteData') {
                                throw new TypeErrorType('Probe permits only readByteData');
                            }
                            return target[key];
                        }
                    });
                },
                define(global, bridge, key) {
                    defineProperty(global, key, {
                        get: function() { return bridge.property(key); }, configurable: false
                    });
                },
                invoke(fn, args) {
                    try {
                        return apply(fn, undefined, args);
                    } catch (error) {
                        return error instanceof ErrorType ? error
                            : new ErrorType('Uncaught exception: ' + error);
                    }
                },
                error(message, code) {
                    const err = new ErrorType(message);
                    if (code) {
                        // Null-prototype descriptor avoids inherited Object.prototype getters.
                        const descriptor = create(null);
                        descriptor.value = code;
                        descriptor.enumerable = true;
                        defineProperty(err, 'code', descriptor);
                    }
                    return err;
                },
                isBytes(value) { return isArray(value) || value instanceof Bytes; }
            };
        })()
        )JS"));
        auto factory = m_helpers.property("device");
        m_engine->globalObject().setProperty(QStringLiteral("device"),
                                             factory.call({m_engine->newQObject(this)}));
        return QJSValue();
    }, &result);
}

PluginHost::~PluginHost() = default;

bool PluginHost::fail(const QString &message)
{
    m_failed = true;
    m_error = message;
    return false;
}

QString PluginHost::deviceLabel() const
{
    if (!m_deviceId.isEmpty() && !m_name.isEmpty()) {
        return QStringLiteral("%1 (%2)").arg(m_deviceId, m_name);
    }
    if (!m_deviceId.isEmpty()) {
        return m_deviceId;
    }
    return m_name.isEmpty() ? m_path : m_name;
}

void PluginHost::recordBusOperation(const QString &kind,
                                    std::chrono::steady_clock::time_point started)
{
    const qint64 elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - started).count();
    if (elapsedNs > m_telemetry.slowestNs) {
        m_telemetry.slowestNs = elapsedNs;
        m_telemetry.slowestKind = kind;
    }
}

bool PluginHost::guarded(const QString &callName, const std::function<QJSValue()> &operation,
                         QJSValue *result)
{
    if (m_guardActive) {
        const QString previousCall = m_activeCall;
        if (!callName.isEmpty()) {
            m_activeCall = callName;
        }
        *result = operation();
        if (!m_engine->isInterrupted() && !result->isError() && !m_engine->hasError()) {
            m_activeCall = previousCall;
        }
        if (result->isError()) {
            return fail(tr("%1:%2: %3").arg(m_path)
                        .arg(result->property("lineNumber").toInt()).arg(result->toString()));
        }
        return true;
    }
    m_guardActive = true;
    m_budgetExpired = false;
    m_activeCall = callName;
    m_telemetry = {};
    m_telemetry.started = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(m_watchdog->mutex);
        m_watchdog->expired = false;
        m_watchdog->armed = true;
        ++m_watchdog->generation;
        m_watchdog->deadline = m_telemetry.started + std::chrono::milliseconds(m_budgetMs);
    }
    m_watchdog->changed.notify_one();
    *result = operation();
    bool pendingException = m_engine->hasError();
    if (pendingException) {
        *result = m_engine->catchError();
    }
    QString exception;
    // Error properties can themselves execute JavaScript, so format before disarming the watchdog.
    if (result->isError() || pendingException) {
        QString file = result->property("fileName").toString();
        int line = result->property("lineNumber").toInt();
        exception = tr("%1:%2: %3").arg(file.isEmpty() ? m_path : file).arg(line).arg(result->toString());
    }
    bool expired;
    {
        std::lock_guard<std::mutex> lock(m_watchdog->mutex);
        m_watchdog->armed = false;
        // Native I/O can return after the deadline yet win the race to this mutex.
        expired = m_watchdog->expired || std::chrono::steady_clock::now() >= m_watchdog->deadline;
        if (expired && !m_watchdog->expired) {
            m_engine->setInterrupted(true);
        }
    }
    m_watchdog->changed.notify_one();
    m_guardActive = false;
    if (expired) {
        m_budgetExpired = true;
        const qint64 elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - m_telemetry.started).count();
        const qint64 elapsedMs = (elapsedNs + 500000) / 1000000;
        const QString slowest = m_telemetry.slowestNs >= 0
            ? tr("%1 (%2 ms)").arg(m_telemetry.slowestKind)
                  .arg((m_telemetry.slowestNs + 500000) / 1000000)
            : tr("none");
        // Log timing and operation kind only: never register addresses, values or payloads.
        qWarning().noquote()
            << tr("%1: %2 exceeded %3 ms budget (elapsed %4 ms, bus operations %5, slowest %6)")
                   .arg(deviceLabel(), m_activeCall)
                   .arg(m_budgetMs)
                   .arg(elapsedMs)
                   .arg(m_telemetry.busOperations)
                   .arg(slowest);
        return fail(tr("%1: plugin exceeded %2 ms execution budget").arg(m_path).arg(m_budgetMs));
    }
    if (!exception.isEmpty()) {
        return fail(exception);
    }
    return true;
}

bool PluginHost::call(const QString &exportName, QJSValue *result, const QJSValueList &args)
{
    QJSValue function = m_module.property(exportName);
    if (!function.isCallable()) {
        return fail(tr("%1: missing or non-function export %2").arg(m_path, exportName));
    }
    return guarded(exportName, [&] {
        // QJSValue::call returns a primitive thrown value as an ordinary value.
        // Normalize non-Error throws inside JavaScript so they cannot look like success.
        QJSValue invoke = m_helpers.property("invoke");
        QJSValue arguments = m_engine->newArray(args.size());
        for (qsizetype i = 0; i < args.size(); ++i) {
            arguments.setProperty(uint(i), args[i]);
        }
        const QScopedValueRollback allowAbsent(m_canSetAbsent,
                                               exportName == "Initialize" || exportName == "Render");
        return invoke.call({function, arguments});
    }, result);
}

bool PluginHost::layout(QJSValue size, QJSValue names, QJSValue positions, PluginMetadata *out)
{
    if (!size.isArray() || size.property("length").toUInt() != 2
        || !integer(size.property(0), 1, 65536) || !integer(size.property(1), 1, 65536)) {
        return fail(tr("Size must be [width, height], positive integers up to 65536"));
    }
    if (!names.isArray() || names.property("length").toUInt() > 8192) {
        return fail(tr("LedNames must be an array of at most 8192 strings"));
    }
    if (!positions.isArray() || positions.property("length").toUInt() != names.property("length").toUInt()) {
        return fail(tr("LedNames/LedPositions length mismatch or LedPositions is not an array"));
    }
    PluginMetadata candidate = *out;
    candidate.size = QSize(size.property(0).toInt(), size.property(1).toInt());
    candidate.ledNames.clear();
    candidate.ledPositions.clear();
    for (uint i = 0; i < names.property("length").toUInt(); ++i) {
        if (!names.property(i).isString() || names.property(i).toString().isEmpty()
            || names.property(i).toString().toUtf8().size() > 64) {
            return fail(tr("LedNames[%1] must be a nonempty string of at most 64 UTF-8 bytes").arg(i));
        }
        QJSValue p = positions.property(i);
        if (!p.isArray() || p.property("length").toUInt() != 2
            || !integer(p.property(0), 0, candidate.size.width() - 1)
            || !integer(p.property(1), 0, candidate.size.height() - 1)) {
            return fail(tr("LedPositions[%1] must be an integer cell inside Size").arg(i));
        }
        candidate.ledNames.append(names.property(i).toString());
        candidate.ledPositions.append(QPoint(p.property(0).toInt(), p.property(1).toInt()));
    }
    *out = candidate;
    return true;
}

bool PluginHost::parseZones(QJSValue value, const PluginMetadata &layoutMeta, QList<PluginZone> *out)
{
    if (!value.isArray() || !integer(value.property("length"), 0, 256)) {
        return fail(tr("Zones must be an array of at most 256 zone specs"));
    }
    const uint count = value.property("length").toUInt();
    if (count == 0) {
        out->clear();
        return true;
    }
    static const QRegularExpression idPattern(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$"));
    QList<PluginZone> candidate;
    candidate.reserve(int(count));
    QSet<QString> seenIds;
    QVector<bool> seenLed(layoutMeta.ledNames.size(), false);
    for (uint i = 0; i < count; ++i) {
        const QJSValue item = value.property(i);
        if (!item.isObject() || item.isArray() || item.isCallable()) {
            return fail(tr("Zones[%1] must be an object").arg(i));
        }
        const QJSValue idVal = item.property("id");
        if (!idVal.isString() || !idPattern.match(idVal.toString()).hasMatch()) {
            return fail(tr("Zones[%1].id must be a valid ASCII identifier (1..64 chars)").arg(i));
        }
        const QString id = idVal.toString();
        if (seenIds.contains(id)) {
            return fail(tr("Duplicate zone id: %1").arg(id));
        }
        seenIds.insert(id);
        const QJSValue nameVal = item.property("name");
        if (!nameVal.isString() || nameVal.toString().isEmpty()
            || nameVal.toString().toUtf8().size() > 64) {
            return fail(tr("Zones[%1].name must be a nonempty string of at most 64 UTF-8 bytes").arg(i));
        }
        const QJSValue sizeVal = item.property("size");
        if (!sizeVal.isArray() || sizeVal.property("length").toUInt() != 2
            || !integer(sizeVal.property(0), 1, 65536) || !integer(sizeVal.property(1), 1, 65536)) {
            return fail(tr("Zones[%1].size must be [width, height], positive integers up to 65536").arg(i));
        }
        const QSize zoneSize(sizeVal.property(0).toInt(), sizeVal.property(1).toInt());
        const QJSValue ledsVal = item.property("leds");
        if (!ledsVal.isArray() || !integer(ledsVal.property("length"), 0, 8192)) {
            return fail(tr("Zones[%1].leds must be an array of at most 8192 LED indices").arg(i));
        }
        const uint ledCount = ledsVal.property("length").toUInt();
        const QJSValue posVal = item.property("positions");
        if (!posVal.isArray() || posVal.property("length").toUInt() != ledCount) {
            return fail(tr("Zones[%1].positions must be an array matching leds length").arg(i));
        }
        PluginZone zone;
        zone.id = id;
        zone.name = nameVal.toString();
        zone.size = zoneSize;
        zone.leds.reserve(int(ledCount));
        zone.positions.reserve(int(ledCount));
        for (uint j = 0; j < ledCount; ++j) {
            const QJSValue ledIdx = ledsVal.property(j);
            if (layoutMeta.ledNames.isEmpty() || !integer(ledIdx, 0, int(layoutMeta.ledNames.size()) - 1)) {
                return fail(tr("Zones[%1].leds[%2] references unknown LED index").arg(i).arg(j));
            }
            const int idx = ledIdx.toInt();
            if (seenLed[idx]) {
                return fail(tr("Zones[%1].leds[%2] repeats LED index %3").arg(i).arg(j).arg(idx));
            }
            seenLed[idx] = true;
            const QJSValue pos = posVal.property(j);
            if (!pos.isArray() || pos.property("length").toUInt() != 2
                || !integer(pos.property(0), 0, zoneSize.width() - 1)
                || !integer(pos.property(1), 0, zoneSize.height() - 1)) {
                return fail(tr("Zones[%1].positions[%2] must be an integer cell inside zone size").arg(i).arg(j));
            }
            zone.leds.append(idx);
            zone.positions.append(QPoint(pos.property(0).toInt(), pos.property(1).toInt()));
        }
        if (!zone.leds.isEmpty()) {
            // Splitting must not move any LED, so a zone has to be a piece of the device grid.
            const QPoint offset = layoutMeta.ledPositions[zone.leds[0]] - zone.positions[0];
            bool contained = QRect({0, 0}, layoutMeta.size).contains(QRect(offset, zoneSize));
            for (qsizetype j = 0; j < zone.leds.size(); ++j) {
                contained &= layoutMeta.ledPositions[zone.leds[j]] - zone.positions[j] == offset;
            }
            if (!contained) {
                return fail(tr("Zones[%1] must be a rectangular part of the device grid").arg(i));
            }
        }
        candidate.append(std::move(zone));
    }
    for (qsizetype idx = 0; idx < seenLed.size(); ++idx) {
        if (!seenLed[idx]) {
            return fail(tr("Zones must cover every LED (missing LED index %1)").arg(idx));
        }
    }
    *out = std::move(candidate);
    return true;
}


bool PluginHost::load(const QString &path)
{
    QJSValue result;
    return guarded(QStringLiteral("Load"), [&] { return QJSValue(loadMetadata(path)); }, &result)
        && result.toBool();
}

bool PluginHost::loadMetadata(const QString &path)
{
    if (m_loaded || m_failed) {
        return false;
    }
    m_path = QFileInfo(path).absoluteFilePath();
    if (!guarded(QStringLiteral("Load"), [&] { return m_engine->importModule(m_path); }, &m_module)) {
        return false;
    }
    QJSValue value;
    for (const QString &key : {QStringLiteral("Name"), QStringLiteral("Publisher"), QStringLiteral("Type")}) {
        if (key == "Publisher" && m_module.property(key).isUndefined()) {
            continue;
        }
        if (!call(key, &value)) {
            return false;
        }
        if (!value.isString() || value.toString().isEmpty()) {
            return fail(tr("%1 must return a nonempty string").arg(key));
        }
        if (key == "Name") {
            m_metadata.name = value.toString();
        } else if (key == "Publisher") {
            m_metadata.publisher = value.toString();
        } else {
            m_metadata.type = value.toString();
        }
    }
    if (!QStringList({"hid", "smbus", "virtual"}).contains(m_metadata.type)) {
        return fail(tr("Type must be hid, smbus or virtual"));
    }
    if (!m_module.property("RefreshInterval").isUndefined()) {
        if (!call("RefreshInterval", &value)) {
            m_error = tr("RefreshInterval: %1").arg(m_error);
            return false;
        }
        if (!integer(value, 100, 60000)) {
            return fail(tr("RefreshInterval must return an integer number of milliseconds (100..60000)"));
        }
        m_metadata.refreshIntervalMs = value.toInt();
    }
    if (m_metadata.type == "hid") {
        for (const QString &key : {QStringLiteral("VendorId"), QStringLiteral("ProductId")}) {
            if (!call(key, &value)) {
                return false;
            }
            if (!integer(value, 0, 65535)) {
                return fail(tr("%1 must return an integer USB ID (0..65535)").arg(key));
            }
            if (key == "VendorId") {
                m_metadata.vendorId = value.toInt();
            } else {
                m_metadata.productId = value.toInt();
            }
        }
    }
    if (m_metadata.type == "smbus") {
        if (!call("Addresses", &value)) {
            return false;
        }
        if (!value.isArray() || value.property("length").toUInt() == 0
            || value.property("length").toUInt() > 4) {
            return fail(tr("Addresses must return 1..4 distinct 7-bit addresses (0x08..0x77)"));
        }
        for (uint i = 0; i < value.property("length").toUInt(); ++i) {
            const auto address = value.property(i);
            if (!integer(address, 0x08, 0x77) || m_metadata.addresses.contains(address.toInt())) {
                return fail(tr("Addresses must contain distinct integers in 0x08..0x77"));
            }
            m_metadata.addresses.append(address.toInt());
        }
        for (const auto &key : {QStringLiteral("MatchAdapter"), QStringLiteral("Probe")}) {
            if (!m_module.property(key).isCallable()) {
                return fail(tr("missing or non-function export %1").arg(key));
            }
        }
    }
    QJSValue size;
    QJSValue names;
    QJSValue positions;
    if (!call("Size", &size) || !call("LedNames", &names) || !call("LedPositions", &positions)
        || !layout(size, names, positions, &m_metadata)) {
        return false;
    }
    if (!m_module.property("Zones").isUndefined()) {
        QJSValue zonesValue;
        if (!call("Zones", &zonesValue) || !parseZones(zonesValue, m_metadata, &m_metadata.zones)) {
            return false;
        }
    }
    for (const QString &key : {QStringLiteral("Initialize"), QStringLiteral("Render"),
                               QStringLiteral("Shutdown")}) {
        if (!m_module.property(key).isCallable()) {
            return fail(tr("missing or non-function export %1").arg(key));
        }
    }
    QJSValue validate = m_module.property("Validate");
    if (!validate.isUndefined() && (m_metadata.type != "hid" || !validate.isCallable())) {
        return fail(tr("Validate must be a function and is allowed only for hid plugins"));
    }
    if (!m_module.property("ControllableParameters").isUndefined()) {
        if (!call("ControllableParameters", &value)) {
            return false;
        }
        if (!value.isArray() || value.property("length").toUInt() > 256) {
            return fail(tr("ControllableParameters must return an array of at most 256 specs"));
        }
        QSet<QString> properties;
        for (uint i = 0; i < value.property("length").toUInt(); ++i) {
            QJSValue item = value.property(i);
            QVariantMap spec = item.toVariant().toMap();
            QString property = spec.value("property").toString();
            if (!Parameters::spec(item, m_engine)) {
                return fail(tr("invalid parameter spec at index %1").arg(i));
            }
            if (properties.contains(property)) {
                return fail(tr("duplicate parameter property %1").arg(property));
            }
            properties.insert(property);
            m_metadata.parameters.append(spec);
        }
    }
    for (const auto &spec : m_metadata.parameters) {
        QString key = spec.value("property").toString();
        m_values.insert(key, spec.value("default"));
        QJSValue define = m_helpers.property("define");
        QJSValue result;
        if (!guarded(QStringLiteral("Load"), [&] {
            return define.call({m_engine->globalObject(), m_engine->newQObject(this), QJSValue(key)});
        }, &result)) {
            return false;
        }
    }
    m_name = m_metadata.name;
    m_loaded = true;
    return true;
}

bool PluginHost::probe(const QString &path, PluginMetadata *metadata, QString *error,
                       const QVariantMap &endpoint, bool *accepted, int budgetMs)
{
    PluginHost host(nullptr, budgetMs);
    bool ok = host.load(path);
    if (ok && accepted) {
        ok = host.validateEndpoint(endpoint, accepted);
    }
    if (ok && metadata) {
        *metadata = host.metadata();
    }
    if (error) {
        *error = host.error();
    }
    return ok;
}

bool PluginHost::matchAdapter(const QVariantMap &adapter, bool *accepted)
{
    *accepted = false;
    if (!m_loaded || m_failed || m_metadata.type != "smbus" || m_transport) {
        return false;
    }
    QJSValue value;
    if (!guarded(QStringLiteral("MatchAdapter"), [&] {
        QJSValue result;
        return call("MatchAdapter", &result, {m_engine->toScriptValue(adapter)})
            ? result : QJSValue();
    }, &value) || m_failed) {
        return false;
    }
    if (!value.isBool()) {
        return fail(tr("MatchAdapter must return a boolean"));
    }
    *accepted = value.toBool();
    return true;
}

bool PluginHost::probeSmbus()
{
    auto *transport = dynamic_cast<SmbusTransport *>(m_transport);
    if (!m_loaded || m_failed || !transport || m_metadata.type != "smbus"
        || transport->m_authorized || m_probeAttempted) {
        return false;
    }
    m_probeAttempted = true;
    m_probeReads = 0;
    m_probeError = false;
    m_probeActive = true;
    QJSValue value;
    const bool ok = guarded(QStringLiteral("Probe"), [&] {
        auto factory = m_helpers.property("probe");
        const auto bus = factory.call({m_engine->newQObject(this)});
        if (bus.isError() || m_engine->isInterrupted()) {
            return bus;
        }
        QJSValue result;
        return call("Probe", &result, {bus}) ? result : QJSValue(false);
    }, &value);
    m_probeActive = false;
    if (ok && !m_failed && !m_probeError && value.isBool() && value.toBool()) {
        transport->m_authorized = true;
        return true;
    }
    return false;
}

bool PluginHost::smbusAvailable() const
{
    const auto *transport = dynamic_cast<SmbusTransport *>(m_transport);
    return m_metadata.type == "smbus" && transport && transport->m_authorized && !m_probeActive;
}

QJSValue PluginHost::smbusOperation(int kind, QJSValue command, QJSValue value)
{
    auto *transport = dynamic_cast<SmbusTransport *>(m_transport);
    if (!transport || m_metadata.type != "smbus" || m_failed || m_engine->isInterrupted()
        || (m_probeActive ? kind != 0 : !transport->m_authorized)) {
        return jsError(tr("SMBus operation unavailable before positive identification or after failure"),
                       QStringLiteral("host_refused"));
    }
    if (!integer(command, 0, 255) || kind < 0 || kind > 3) {
        return jsError(tr("SMBus command must be an integer byte"));
    }
    QByteArray bytes;
    if (kind == 1 || kind == 2) {
        if (!integer(value, 0, kind == 1 ? 255 : 65535)) {
            return jsError(tr("SMBus value is out of range"));
        }
    } else if (kind == 3) {
        auto isBytes = m_helpers.property("isBytes");
        if (!isBytes.call({value}).toBool() || !integer(value.property("length"), 1, 32)) {
            return jsError(tr("SMBus block must contain 1..32 bytes"));
        }
        for (uint i = 0; i < value.property("length").toUInt(); ++i) {
            const auto byte = value.property(i);
            if (!integer(byte, 0, 255)) {
                return jsError(tr("SMBus block elements must be integer bytes"));
            }
            bytes.append(char(byte.toInt()));
        }
    }
    if (m_probeActive && ++m_probeReads > 64) {
        m_probeError = true;
        return jsError(tr("SMBus probe exceeded 64 read transactions"));
    }
    static const QString kinds[] = {
        QStringLiteral("readByteData"),
        QStringLiteral("writeByteData"),
        QStringLiteral("writeWordData"),
        QStringLiteral("writeBlockData")
    };
    const auto opStart = std::chrono::steady_clock::now();
    ++m_telemetry.busOperations;
    const auto recordOp = qScopeGuard([&] {
        recordBusOperation(kinds[kind], opStart);
    });
    const auto result = transport->operation(kind, command.toInt(),
                                              kind == 1 || kind == 2 ? value.toInt() : 0, bytes);
    if (!result.ok) {
        m_probeError = m_probeActive;
        return jsError(result.error);
    }
    return kind == 0 ? QJSValue(result.value) : QJSValue(true);
}

bool PluginHost::validateEndpoint(const QVariantMap &endpoint, bool *accepted)
{
    if (!m_loaded || m_failed || !accepted) {
        return false;
    }
    *accepted = true;
    if (m_module.property("Validate").isUndefined()) {
        return true;
    }
    QJSValue value;
    if (!guarded(QStringLiteral("Validate"), [&] {
        QJSValue result;
        auto properties = m_engine->toScriptValue(endpoint);
        const auto reports = endpoint.value("featureReports").toList();
        // QVariantList otherwise becomes a Qt sequence wrapper, not a JS array.
        auto featureReports = m_engine->newArray(uint(reports.size()));
        for (qsizetype i = 0; i < reports.size(); ++i) {
            featureReports.setProperty(uint(i), m_engine->toScriptValue(reports[i].toMap()));
        }
        properties.setProperty("featureReports", featureReports);
        return call("Validate", &result, {properties}) ? result : QJSValue();
    }, &value) || m_failed) {
        return false;
    }
    if (!value.isBool()) {
        return fail(tr("Validate must return a boolean"));
    }
    *accepted = value.toBool();
    return true;
}

void PluginHost::attachTransport(Transport *transport)
{
    Q_ASSERT(!m_initialized);
    m_transport = transport;
}

bool PluginHost::initialize()
{
    if (!m_loaded || m_failed || m_initialized || m_stopped) {
        return false;
    }
    if (m_metadata.type == "smbus" && !smbusAvailable()) {
        fail(tr("SMBus initialization requires positive identification"));
        qWarning().noquote() << tr("%1: Initialize failed: %2").arg(deviceLabel(), m_error);
        return false;
    }
    QJSValue result;
    m_initializeAttempted = true;
    m_budgetExpired = false;
    m_initialized = call("Initialize", &result) && !m_failed;
    if (m_initialized && m_zonesDirty) {
        m_initialized = false;
        fail(tr("Zones must be updated with device.setZones() after device.setLeds() or device.setSize()"));
    }
    if (!m_initialized && !m_budgetExpired) {
        qWarning().noquote() << tr("%1: Initialize failed: %2").arg(deviceLabel(), m_error);
    }
    return m_initialized;
}

bool PluginHost::render(const QList<QList<int>> &colors)
{
    if (!m_initialized || m_failed || m_stopped) {
        return false;
    }
    if (colors.size() != m_metadata.ledNames.size()) {
        m_error = tr("Frame length must match LED count");
        return false;
    }
    for (const auto &rgb : colors) {
        if (rgb.size() != 3 || rgb[0] < 0 || rgb[0] > 255 || rgb[1] < 0 || rgb[1] > 255
            || rgb[2] < 0 || rgb[2] > 255) {
            m_error = tr("Frame colors must be RGB bytes");
            return false;
        }
    }
    QList<QRgb> packed;
    packed.reserve(colors.size());
    for (const auto &rgb : colors) {
        packed.append(qRgb(rgb[0], rgb[1], rgb[2]));
    }
    return renderFrame(packed);
}

bool PluginHost::renderFrame(const QList<QRgb> &colors, bool *pendingWrites)
{
    if (pendingWrites) {
        *pendingWrites = false;
    }
    if (!m_initialized || m_failed || m_stopped) {
        return false;
    }
    if (colors.size() != m_metadata.ledNames.size()) {
        m_error = tr("Frame length must match LED count");
        return false;
    }
    m_colors = colors;
    QJSValue result;
    m_budgetExpired = false;
    bool ok = call("Render", &result) && !m_failed;
    if (ok && m_zonesDirty) {
        ok = fail(tr("Zones must be updated with device.setZones() after device.setLeds() or device.setSize()"));
    }
    if (!ok && m_failed && !m_budgetExpired) {
        qWarning().noquote() << tr("%1: Render failed: %2").arg(deviceLabel(), m_error);
    }
    if (ok && pendingWrites) {
        *pendingWrites = result.isBool() && result.toBool();
    }
    return ok;
}

bool PluginHost::shutdown(bool suspending)
{
    const bool smbusCleanup = m_metadata.type == "smbus" && m_initializeAttempted;
    if (m_stopped || (!smbusCleanup && (!m_initialized || m_failed))) {
        return false;
    }
    m_stopped = true;
    const QString previous = m_error;
    const bool wasFailed = m_failed;
    if (smbusCleanup && wasFailed) {
        // Cleanup still runs once, but the native gate refuses all bus operations.
        m_engine->setInterrupted(false);
    }
    QJSValue result;
    m_budgetExpired = false;
    const bool ok = call("Shutdown", &result, {QJSValue(suspending)});
    if (!ok && !wasFailed && !m_budgetExpired) {
        qWarning().noquote() << tr("%1: Shutdown failed: %2").arg(deviceLabel(), m_error);
    }
    if (wasFailed) {
        m_error = previous;
    }
    return ok;
}

bool PluginHost::setProperty(const QString &property, const QVariant &value)
{
    if (!m_loaded || m_failed || m_stopped) {
        return false;
    }
    for (const auto &spec : m_metadata.parameters) {
        if (spec.value("property").toString() == property && Parameters::value(spec, value)) {
            m_values.insert(property, value);
            return true;
        }
    }
    m_error = tr("Unknown parameter or invalid value: %1").arg(property);
    return false;
}

const PluginMetadata &PluginHost::metadata() const
{
    return m_metadata;
}

QString PluginHost::error() const
{
    return m_error;
}

bool PluginHost::failed() const
{
    return m_failed;
}

bool PluginHost::absent() const
{
    return !m_failed && m_absent;
}

QString PluginHost::name() const
{
    return m_name;
}

void PluginHost::setName(const QString &name)
{
    m_name = name;
}

QString PluginHost::deviceId() const
{
    return m_deviceId;
}

void PluginHost::setDeviceId(const QString &id)
{
    m_deviceId = id;
}

QJSValue PluginHost::jsError(const QString &message, const QString &code)
{
    if (!code.isEmpty() && !m_engine->isInterrupted()) {
        auto makeError = m_helpers.property("error");
        if (makeError.isCallable()) {
            const QJSValue err = makeError.call({QJSValue(message), QJSValue(code)});
            if (!m_engine->isInterrupted() && err.isError()) {
                m_engine->throwError(err);
                return {};
            }
        }
    }
    m_engine->throwError(message);
    return {};
}

QJSValue PluginHost::byteArray(const QByteArray &bytes)
{
    QJSValue result = m_engine->newArray(bytes.size());
    for (qsizetype i = 0; i < bytes.size(); ++i) {
        result.setProperty(uint(i), QJSValue(uchar(bytes[i])));
    }
    return result;
}

QJSValue PluginHost::transfer(QJSValue bytes, QJSValue length, bool feature)
{
    if (m_metadata.type == "smbus") {
        return jsError(tr("HID operations are unavailable on SMBus devices"));
    }
    if (!integer(length, 0, 1048576)) {
        return jsError(tr("Packet length must be an integer (0..1048576)"));
    }
    QJSValue isBytes = m_helpers.property("isBytes");
    if (!isBytes.call({bytes}).toBool()) {
        return jsError(tr("Packet must be a number[] or Uint8Array"));
    }
    QByteArray packet(length.toInt(), '\0');
    uint count = qMin(uint(packet.size()), bytes.property("length").toUInt());
    for (uint i = 0; i < count; ++i) {
        if (!integer(bytes.property(i), 0, 255)) {
            return jsError(tr("Packet elements must be integer bytes"));
        }
        packet[int(i)] = char(bytes.property(i).toInt());
    }
    if (!m_transport) {
        return jsError(tr("No transport available"));
    }
    const QString kind = feature ? QStringLiteral("sendFeatureReport") : QStringLiteral("write");
    const auto opStart = std::chrono::steady_clock::now();
    ++m_telemetry.busOperations;
    const auto recordOp = qScopeGuard([&] {
        recordBusOperation(kind, opStart);
    });
    QString error;
    qint64 written = feature ? m_transport->sendFeatureReport(packet, &error)
                             : m_transport->write(packet, &error);
    if (!error.isEmpty() || written < 0) {
        return jsError(error.isEmpty() ? tr("Transport write failed") : error);
    }
    return QJSValue(double(written));
}

QJSValue PluginHost::write(QJSValue bytes, QJSValue length)
{
    return transfer(bytes, length, false);
}

QJSValue PluginHost::sendFeatureReport(QJSValue bytes, QJSValue length)
{
    return transfer(bytes, length, true);
}

QJSValue PluginHost::read(QJSValue length, QJSValue timeoutMs)
{
    if (m_metadata.type == "smbus") {
        return jsError(tr("HID operations are unavailable on SMBus devices"));
    }
    if (!integer(length, 0, 1048576) || !integer(timeoutMs, 0, 1000)) {
        return jsError(tr("Read requires length (0..1048576) and timeout (0..1000 ms)"));
    }
    if (!m_transport) {
        return jsError(tr("No transport available"));
    }
    const auto opStart = std::chrono::steady_clock::now();
    ++m_telemetry.busOperations;
    const auto recordOp = qScopeGuard([&] {
        recordBusOperation(QStringLiteral("read"), opStart);
    });
    QString error;
    QByteArray bytes = m_transport->read(length.toInt(), timeoutMs.toInt(), &error);
    return error.isEmpty() ? byteArray(bytes.left(length.toInt())) : jsError(error);
}

QJSValue PluginHost::getFeatureReport(QJSValue reportId, QJSValue length)
{
    if (m_metadata.type == "smbus") {
        return jsError(tr("HID operations are unavailable on SMBus devices"));
    }
    if (!integer(reportId, 0, 255) || !integer(length, 0, 1048576)) {
        return jsError(tr("Feature report requires byte ID and length (0..1048576)"));
    }
    if (!m_transport) {
        return jsError(tr("No transport available"));
    }
    const auto opStart = std::chrono::steady_clock::now();
    ++m_telemetry.busOperations;
    const auto recordOp = qScopeGuard([&] {
        recordBusOperation(QStringLiteral("getFeatureReport"), opStart);
    });
    QString error;
    QByteArray bytes = m_transport->getFeatureReport(reportId.toInt(), length.toInt(), &error);
    return error.isEmpty() ? byteArray(bytes.left(length.toInt())) : jsError(error);
}

QJSValue PluginHost::color(QJSValue x, QJSValue y)
{
    QRgb rgb = qRgb(0, 0, 0);
    if (integer(x, 0, m_metadata.size.width() - 1) && integer(y, 0, m_metadata.size.height() - 1)) {
        qsizetype index = m_metadata.ledPositions.indexOf(QPoint(x.toInt(), y.toInt()));
        if (index >= 0 && index < m_colors.size()) {
            rgb = m_colors[index];
        }
    }
    QByteArray bytes;
    bytes.append(char(qRed(rgb)));
    bytes.append(char(qGreen(rgb)));
    bytes.append(char(qBlue(rgb)));
    return byteArray(bytes);
}

QJSValue PluginHost::colors()
{
    QByteArray bytes;
    bytes.reserve(m_metadata.ledNames.size() * 3);
    for (qsizetype i = 0; i < m_metadata.ledNames.size(); ++i) {
        const QRgb rgb = i < m_colors.size() ? m_colors[i] : qRgb(0, 0, 0);
        bytes.append(char(qRed(rgb)));
        bytes.append(char(qGreen(rgb)));
        bytes.append(char(qBlue(rgb)));
    }
    return byteArray(bytes);
}

void PluginHost::setLeds(QJSValue names, QJSValue positions)
{
    QJSValue size = m_engine->newArray(2);
    size.setProperty(0, m_metadata.size.width());
    size.setProperty(1, m_metadata.size.height());
    if (!layout(size, names, positions, &m_metadata)) {
        jsError(m_error);
    } else {
        m_colors.clear();
        if (!m_metadata.zones.isEmpty()) {
            m_zonesDirty = true;
        }
    }
}

void PluginHost::setZones(QJSValue zones)
{
    QList<PluginZone> parsed;
    if (!parseZones(zones, m_metadata, &parsed)) {
        jsError(m_error);
        return;
    }
    m_metadata.zones = std::move(parsed);
    m_zonesDirty = false;
}

void PluginHost::setSize(QJSValue size)
{
    QJSValue names = m_engine->newArray(m_metadata.ledNames.size());
    for (qsizetype i = 0; i < m_metadata.ledNames.size(); ++i) {
        names.setProperty(uint(i), m_metadata.ledNames[i]);
    }
    QJSValue positions = m_engine->newArray(m_metadata.ledPositions.size());
    for (qsizetype i = 0; i < m_metadata.ledPositions.size(); ++i) {
        const QPoint p = m_metadata.ledPositions[i];
        QJSValue position = m_engine->newArray(2);
        position.setProperty(0, p.x());
        position.setProperty(1, p.y());
        positions.setProperty(uint(i), position);
    }
    if (!layout(size, names, positions, &m_metadata)) {
        jsError(m_error);
    } else if (!m_metadata.zones.isEmpty()) {
        m_zonesDirty = true;
    }
}

void PluginHost::setAbsent(QJSValue absent)
{
    if (!m_canSetAbsent) {
        jsError(tr("setAbsent is only available during Initialize and Render"));
        return;
    }
    if (!absent.isBool()) {
        jsError(tr("setAbsent requires a boolean"));
        return;
    }
    m_absent = absent.toBool();
}

void PluginHost::pause(QJSValue ms)
{
    if (!integer(ms, 0, 1000)) {
        jsError(tr("Pause must be an integer (0..1000 ms)"));
        return;
    }
    // Short slices let an expired watchdog end a pause promptly.
    int remaining = ms.toInt();
    while (remaining > 0 && !m_engine->isInterrupted()) {
        int slice = qMin(remaining, 5);
        QThread::msleep(slice);
        remaining -= slice;
    }
}

void PluginHost::log(const QString &message)
{
    emit messageLogged(message);
}

QJSValue PluginHost::property(const QString &name)
{
    return m_values.contains(name) ? m_engine->toScriptValue(m_values.value(name)) : QJSValue();
}
