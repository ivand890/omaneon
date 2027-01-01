#include "daemonclient.h"
#include "daemon.h"
#include "parameters.h"
#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>

DaemonClient::DaemonClient(const QString &socketPath, QObject *parent)
    : QObject(parent), m_path(socketPath)
{
    m_outputTimer.setInterval(60);
    m_outputTimer.setSingleShot(true);
    connect(&m_outputTimer, &QTimer::timeout, this, &DaemonClient::sendOutputEdits);
    m_layoutTimer.setInterval(60);
    m_layoutTimer.setSingleShot(true);
    connect(&m_layoutTimer, &QTimer::timeout, this, &DaemonClient::sendPlacements);
    m_editTimer.setSingleShot(true);
    m_editTimer.setInterval(60);
    connect(&m_editTimer, &QTimer::timeout, this, &DaemonClient::applyQueued);
    m_previewPoll.setInterval(100);
    connect(&m_previewPoll, &QTimer::timeout, this, &DaemonClient::pollPreview);
    m_identifyPoll.setInterval(100);
    connect(&m_identifyPoll, &QTimer::timeout, this, &DaemonClient::pollIdentifyStatus);
    connect(&m_socket, &QLocalSocket::connected, this, &DaemonClient::changed);
    connect(&m_socket, &QLocalSocket::readyRead, this, &DaemonClient::readReplies);
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        m_previewPoll.stop();
        m_identifyPoll.stop();
        m_identifyTargets.clear();
        m_lastIdentifyRequest.clear();
        m_identifyStatusFloor = 0;
        m_identifyRequestId = 0;
        cancelLayoutDrag();
        m_buffer.clear();
        m_status = {};
        m_profiles.clear();
        emit profilesChanged();
        m_pendingRestores.clear();
        m_undo.clear();
        m_redo.clear();
        m_layoutTimer.stop();
        m_layoutEdits.clear();
        m_outputTimer.stop();
        m_outputEdits.clear();
        m_editTimer.stop();
        m_devices.clear();
        m_color.clear();
        m_previewImage = QImage();
        m_preview.clear();
        m_effect.clear();
        m_edits.clear();
        emit previewChanged();
        emit changed();
        failAll(tr("Daemon disconnected."));
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError error) {
        const QString message = m_socket.errorString();
        failAll(message);
        emit connectionFailed(error == QLocalSocket::ServerNotFoundError
                              || error == QLocalSocket::ConnectionRefusedError, message);
    });
    connect(&m_retry, &QTimer::timeout, this, [this] {
        connectToDaemon();
        // Preview requests must not starve state polling.
        const bool statePending = std::any_of(m_pending.cbegin(), m_pending.cend(),
            [](const Pending &pending) {
                return pending.method != "canvas.get" && pending.method != "canvas.subscribe";
            });
        if (connected() && !statePending) {
            refresh();
        }
    });
    connect(&m_socket, &QLocalSocket::connected, this, [this] {
        if (m_previewEnabled) {
            syncPreviewSubscription();
        }
        if (m_retry.isActive()) {
            refresh();
        }
    });
}

DaemonClient::~DaemonClient()
{
    // QLocalSocket emits disconnected after our reply storage has been destroyed.
    m_socket.disconnect(this);
    m_socket.abort();
}

void DaemonClient::connectToDaemon()
{
    if (m_socket.state() == QLocalSocket::UnconnectedState) {
        m_socket.connectToServer(m_path);
    }
}

void DaemonClient::startMonitoring(int intervalMs)
{
    m_retry.start(intervalMs);
    syncIdentifyPoll();
    connectToDaemon();
}

void DaemonClient::requestLighting(const QString &method, const QJsonObject &params, Reply reply)
{
    // A late snapshot or edit acknowledgement must not restore the setup from before Apply.
    request(method, params, [this, revision = m_lightingRevision, reply = std::move(reply)]
            (const QJsonObject &value, const QString &error) {
        if (revision == m_lightingRevision) {
            reply(value, error);
        }
    });
}

void DaemonClient::profile(const QString &action, const QString &name, const QString &newName)
{
    if (!connected() || m_profileBusy) {
        return;
    }
    m_profileBusy = true;
    emit profileBusyChanged();
    // The daemon processes lighting writes in socket order. Include the last edit even
    // when opening the menu, so its unsaved indicator is current before an apply.
    if (m_dragging) {
        endLayoutDrag();
    }
    applyQueued();
    sendOutputEdits();
    sendPlacements();
    QJsonObject params;
    if (action != "list") {
        params.insert("name", name);
    }
    if (action == "rename" || action == "duplicate") {
        params.insert("newName", newName);
    }
    request("profile." + action, params, [this, action](const QJsonObject &result, const QString &error) {
        if (error.isEmpty()) {
            acceptProfileState(result, action);
            const auto profiles = result.value("profiles").toArray().toVariantList();
            if (profiles != m_profiles) {
                m_profiles = profiles;
                emit profilesChanged();
            }
            emit changed();
        }
        m_profileBusy = false;
        emit profileBusyChanged();
        emit profileFinished(action, error);
    });
}

void DaemonClient::acceptProfileState(const QJsonObject &result, const QString &action)
{
    const auto previous = m_status.value("activeProfile");
    const auto count = m_status.value("profileApplyCount");
    const bool applied = count.isDouble() && result.value("profileApplyCount").isDouble()
        && result.value("profileApplyCount") != count;
    const auto active = result.value("activeProfile");
    if (action == "status") {
        m_status = result;
    } else {
        m_status.insert("activeProfile", active);
        m_status.insert("unsavedChanges", result.value("unsavedChanges"));
    }
    // Take the next poll's count as it comes. It includes our own apply, which
    // must not discard newer edits.
    if (action == "apply") {
        m_status.remove("profileApplyCount");
    }
    // A local save changes the active ID too, but leaves the layout and its history intact.
    const bool switched = !previous.isUndefined() && active.isObject()
        && active.toObject().value("id") != previous.toObject().value("id");
    if (applied || action == "apply" || (switched && action != "save")) {
        ++m_lightingRevision;
        m_layoutPending = 0;
        m_layoutTimer.stop();
        m_layoutEdits.clear();
        m_outputTimer.stop();
        m_outputEdits.clear();
        // Effect edits belong to the replaced setup; device settings are not part of a profile.
        m_edits.removeIf([](const auto &edit) { return edit.key().startsWith('/'); });
        m_dragging = false;
        m_dragOrigin.clear();
        m_dragGroups.clear();
        m_pendingRestores.clear();
        m_undo.clear();
        m_redo.clear();
        refresh();
    }
}

void DaemonClient::refresh()
{
    requestLighting("output.get", {}, [this](const QJsonObject &result, const QString &error) {
        if (error.isEmpty()) {
            m_output = result.toVariantMap();
            emit changed();
        }
    });
    requestValue("effects.list", {}, [this](const QJsonValue &result, const QString &error) {
        const auto effects = result.toArray().toVariantList();
        if (error.isEmpty() && effects != m_effects) {
            m_effects = effects;
            emit effectsChanged();
        }
    });
    requestLighting("effect.get", {}, [this](const QJsonObject &result, const QString &error) {
        const bool editing = std::any_of(m_edits.keyBegin(), m_edits.keyEnd(),
            [](const QString &key) { return key.startsWith('/'); });
        if (error.isEmpty() && !editing) {
            m_effect = result.toVariantMap();
            emit changed();
        }
    });
    const auto revision = m_layoutRevision;
    requestLighting("layout.get", {{"includeZones", true}, {"includeGroups", true},
                                   {"includeOrder", true}, {"includeHidden", true}},
        [this, revision](const QJsonObject &result, const QString &error) {
            if (error.isEmpty() && revision == m_layoutRevision && !m_dragging
                && m_layoutPending == 0 && m_layoutEdits.isEmpty()) {
                const bool wrapped = result.contains("devices")
                    && (result.contains("groups") || result.contains("order")
                        || result.contains("hidden"));
                const auto layout = (wrapped ? result.value("devices").toObject() : result).toVariantMap();
                Layout::Groups groups;
                if (result.contains("groups") && !Layout::groupsFromJson(result.value("groups"), &groups,
                        [](const Layout::Target &) { return true; })) {
                    return;
                }
                Layout::Order order;
                if (result.contains("order") && !Layout::orderFromJson(result.value("order"), &order,
                        [](const Layout::Target &) { return true; })) {
                    return;
                }
                Layout::Hidden hidden;
                if (result.contains("hidden") && !Layout::hiddenFromJson(result.value("hidden"), &hidden,
                        [](const Layout::Target &) { return true; })) {
                    return;
                }
                if (m_layout != layout || m_groups != groups || m_order != order || m_hidden != hidden) {
                    m_groups = groups;
                    m_order = order;
                    m_hidden = hidden;
                    m_layout = layout;
                    emit changed();
                }
            }
        });
    request("status", {}, [](const QJsonObject &, const QString &) {});
    const auto lighting = m_lightingRevision;
    requestValue("devices.list", {}, [this, lighting](const QJsonValue &value, const QString &error) {
        if (!error.isEmpty() || !value.isArray() || lighting != m_lightingRevision) {
            return;
        }
        // Keep complete LED and zone metadata together until the new detail arrives.
        QVariantList devices;
        QStringList order;
        for (const auto &summary : value.toArray()) {
            order.append(summary.toObject().value("id").toString());
        }
        for (const auto &summary : value.toArray()) {
            const auto id = summary.toObject().value("id").toString();
            for (const auto &old : std::as_const(m_devices)) {
                if (old.toMap().value("id") == id) {
                    devices.append(old);
                    break;
                }
            }
            requestLighting("devices.get", {{"id", id}},
                [this, id, order](const QJsonObject &device, const QString &failure) {
                    if (!failure.isEmpty()) {
                        return;
                    }
                    const auto detail = device.toVariantMap();
                    for (auto &entry : m_devices) {
                        if (entry.toMap().value("id") == id) {
                            if (entry != detail) {
                                entry = detail;
                                emit changed();
                            }
                            return;
                        }
                    }
                    const auto next = std::find_if(m_devices.cbegin(), m_devices.cend(),
                        [&](const QVariant &entry) {
                            return order.indexOf(entry.toMap().value("id").toString()) > order.indexOf(id);
                        });
                    m_devices.insert(next, detail);
                    emit changed();
                });
        }
        if (devices != m_devices) {
            m_devices = devices;
            emit changed();
        }
    });
    requestLighting("color.get", {}, [this](const QJsonObject &value, const QString &error) {
        if (error.isEmpty()) {
            m_color = value.value("color").toString();
            emit changed();
        }
    });
}

void DaemonClient::setFillColor(const QString &color)
{
    requestLighting("color.set", {{"color", color}}, [this](const QJsonObject &value, const QString &error) {
        m_error = error;
        if (error.isEmpty()) {
            m_color = value.value("color").toString();
        }
        emit changed();
    });
}

void DaemonClient::acceptIdentifyState(const QJsonObject &identify)
{
    QList<Layout::Target> targets;
    if (identify.value("active").toBool()) {
        for (const auto &entry : identify.value("targets").toArray()) {
            Layout::Target target;
            if (Layout::targetFromJson(entry, &target)) {
                targets.append(target);
            }
        }
    }
    m_identifyTargets = std::move(targets);
    if (m_identifyTargets.isEmpty()) {
        m_lastIdentifyRequest.clear();
    } else if (!m_lastIdentifyRequest.isEmpty()) {
        const bool subset = std::all_of(m_identifyTargets.cbegin(), m_identifyTargets.cend(),
            [this](const Layout::Target &target) { return m_lastIdentifyRequest.contains(target); });
        if (!subset) {
            m_lastIdentifyRequest.clear();
        }
    }
    syncStatusIdentify();
    syncIdentifyPoll();
}

void DaemonClient::syncStatusIdentify()
{
    if (m_status.isEmpty()) {
        return;
    }
    QJsonArray list;
    for (const auto &target : std::as_const(m_identifyTargets)) {
        list.append(Layout::targetToJson(target));
    }
    m_status.insert("identify", QJsonObject{{"active", !m_identifyTargets.isEmpty()}, {"targets", list}});
}

void DaemonClient::syncIdentifyPoll()
{
    if (connected() && !m_identifyTargets.isEmpty() && m_retry.isActive()) {
        if (!m_identifyPoll.isActive()) {
            m_identifyPoll.start();
        }
    } else {
        m_identifyPoll.stop();
    }
}

void DaemonClient::pollIdentifyStatus()
{
    if (!connected() || m_identifyTargets.isEmpty()) {
        m_identifyPoll.stop();
        return;
    }
    const bool statusPending = std::any_of(m_pending.cbegin(), m_pending.cend(),
        [](const Pending &pending) { return pending.method == "status"; });
    if (!statusPending) {
        request("status", {}, [](const QJsonObject &, const QString &) {});
    }
}

void DaemonClient::startIdentify(const QList<Layout::Target> &targets,
                                 const QList<Layout::Target> &requested)
{
    if (!connected() || targets.isEmpty()) {
        return;
    }
    QJsonArray array;
    for (const auto &target : targets) {
        array.append(Layout::targetToJson(target));
    }
    QList<Layout::Target> optimistic;
    if (m_devices.isEmpty()) {
        optimistic = targets;
    } else {
        QHash<QString, QVariantMap> byId;
        for (const auto &value : std::as_const(m_devices)) {
            const auto device = value.toMap();
            byId.insert(device.value("id").toString(), device);
        }
        for (const auto &target : targets) {
            const auto it = byId.constFind(target.device);
            if (it == byId.cend() || it->value("state").toString() != QStringLiteral("running")) {
                continue;
            }
            if (!target.zone.isEmpty()) {
                const auto zones = it->value("zones").toList();
                const bool found = std::any_of(zones.cbegin(), zones.cend(),
                    [&target](const QVariant &z) { return z.toMap().value("id").toString() == target.zone; });
                if (!found) {
                    continue;
                }
            }
            optimistic.append(target);
        }
    }
    const auto previousTargets = m_identifyTargets;
    const auto previousRequested = m_lastIdentifyRequest;
    const quint64 reqId = m_nextId + 1;
    // Ignore status polls sent before this command so a stale reply cannot clear or revive the highlight.
    m_identifyStatusFloor = reqId;
    m_identifyRequestId = reqId;
    const bool appliedOptimistic = !optimistic.isEmpty();
    if (appliedOptimistic) {
        m_identifyTargets = optimistic;
        m_lastIdentifyRequest = requested.isEmpty() ? targets : requested;
        syncStatusIdentify();
        syncIdentifyPoll();
        emit changed();
    }
    request("identify.start", {{"targets", array}},
        [this, reqId, appliedOptimistic, previousTargets, previousRequested]
        (const QJsonObject &result, const QString &error) {
            if (reqId != m_identifyRequestId) {
                return;
            }
            m_error = error;
            if (error.isEmpty()) {
                acceptIdentifyState(result);
            } else if (appliedOptimistic) {
                m_identifyTargets = previousTargets;
                m_lastIdentifyRequest = previousRequested;
                syncStatusIdentify();
                syncIdentifyPoll();
            }
            emit changed();
        });
}

void DaemonClient::stopIdentify()
{
    if (!connected()) {
        return;
    }
    const quint64 reqId = m_nextId + 1;
    m_identifyStatusFloor = reqId;
    m_identifyRequestId = reqId;
    m_identifyTargets.clear();
    m_lastIdentifyRequest.clear();
    syncStatusIdentify();
    syncIdentifyPoll();
    emit changed();
    request("identify.stop", {}, [this, reqId](const QJsonObject &result, const QString &error) {
        if (reqId != m_identifyRequestId) {
            return;
        }
        m_error = error;
        if (error.isEmpty()) {
            acceptIdentifyState(result);
        }
        emit changed();
    });
}

void DaemonClient::request(const QString &method, const QJsonObject &params, Reply reply, int timeoutMs)
{
    requestValue(method, params, [reply](const QJsonValue &value, const QString &error) {
        reply(value.toObject(), error);
    }, timeoutMs);
}

void DaemonClient::requestValue(const QString &method, const QJsonObject &params, ValueReply reply,
                                int timeoutMs)
{
    if (!connected()) {
        reply({}, tr("Daemon is not connected."));
        return;
    }
    const QString id = QString::number(++m_nextId);
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    m_pending.insert(id, {std::move(reply), timer, method});
    connect(timer, &QTimer::timeout, this, [this, id] {
        if (!m_pending.contains(id)) {
            return;
        }
        const auto pending = m_pending.take(id);
        pending.timer->deleteLater();
        pending.reply({}, tr("Daemon request timed out."));
    });
    timer->start(timeoutMs);
    const QJsonObject request{{"id", id}, {"method", method}, {"params", params}};
    m_socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
}

void DaemonClient::failAll(const QString &message)
{
    const auto pending = m_pending;
    m_pending.clear();
    for (const auto &item : pending) {
        item.timer->stop();
        item.timer->deleteLater();
        item.reply({}, message);
    }
}

void DaemonClient::readReplies()
{
    constexpr qsizetype MaxReplyLine = 8 * 1024 * 1024;
    m_buffer += m_socket.readAll();
    while (!m_buffer.isEmpty()) {
        const qsizetype newline = m_buffer.indexOf('\n');
        if (newline > MaxReplyLine || (newline < 0 && m_buffer.size() > MaxReplyLine)) {
            failAll(tr("Daemon response exceeds 8 MiB."));
            m_socket.abort();
            return;
        }
        if (newline < 0) {
            return;
        }
        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson(
            QByteArray::fromRawData(m_buffer.constData(), newline), &parseError);
        m_buffer.remove(0, newline + 1);
        const auto object = document.object();
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            failAll(tr("Invalid daemon response."));
            m_socket.abort();
            return;
        }
        if (!object.contains("id") && object.value("event").isString()
            && object.value("params").isObject()) {
            handleEvent(object.value("event").toString(), object.value("params").toObject());
            continue;
        }
        const QString id = object.value("id").toString();
        const bool result = object.contains("result");
        const bool error = object.value("error").isObject();
        if (!object.value("id").isString() || result == error
            || (result && !object.value("result").isObject() && !object.value("result").isArray())) {
            failAll(tr("Invalid daemon response."));
            m_socket.abort();
            return;
        }
        if (!m_pending.contains(id)) {
            // A reply can arrive after its timeout.
            continue;
        }
        const auto pending = m_pending.take(id);
        pending.timer->stop();
        pending.timer->deleteLater();
        if (error) {
            pending.reply({}, object.value("error").toObject().value("message")
                          .toString(tr("Daemon request failed.")));
            continue;
        }
        const auto value = object.value("result");
        if (pending.method == "status") {
            const auto status = value.toObject();
            if (!status.value("version").isString() || status.value("protocol").toInt() != 1
                || !status.value("pid").isDouble() || !status.value("uptimeSeconds").isDouble()) {
                pending.reply({}, tr("Invalid daemon status."));
                continue;
            }
            const quint64 replyId = id.toULongLong();
            bool notify = false;
            if (replyId > m_identifyStatusFloor) {
                acceptIdentifyState(status.value("identify").toObject());
                notify = true;
            }
            if (replyId > m_statusFloor) {
                acceptProfileState(status, "status");
                notify = true;
            }
            if (notify) {
                syncStatusIdentify();
                emit changed();
            }
        } else if (pending.method.startsWith("profile.")) {
            // Ignore older polls arriving after the command's authoritative state.
            m_statusFloor = id.toULongLong();
        }
        pending.reply(value, {});
    }
}

QString DaemonClient::preview() const
{
    if (m_previewImage.isNull()) {
        return {};
    }
    if (m_preview.isEmpty()) {
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        if (m_previewImage.save(&buffer, "PNG")) {
            m_preview = "data:image/png;base64," + QString::fromLatin1(bytes.toBase64());
        }
    }
    return m_preview;
}

void DaemonClient::handleEvent(const QString &event, const QJsonObject &params)
{
    if (event != "canvas.frame" || !m_previewEnabled) {
        return;
    }
    if (!params.value("width").isDouble() || !params.value("height").isDouble()
        || !params.value("data").isString()) {
        return;
    }
    const int width = params.value("width").toInt();
    const int height = params.value("height").toInt();
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096
        || params.value("format").toString() != "rgb888") {
        return;
    }
    const QByteArray raw = QByteArray::fromBase64(params.value("data").toString().toLatin1());
    const qsizetype expected = qsizetype(width) * height * 3;
    if (raw.size() != expected) {
        return;
    }
    QImage image(width, height, QImage::Format_RGB32);
    const auto *src = reinterpret_cast<const uchar *>(raw.constData());
    for (int y = 0; y < height; ++y) {
        auto *dst = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < width; ++x) {
            dst[x] = qRgb(src[0], src[1], src[2]);
            src += 3;
        }
    }
    m_previewPoll.stop();
    m_previewImage = std::move(image);
    m_preview.clear();
    emit previewChanged();
}

void DaemonClient::syncPreviewSubscription()
{
    if (!connected()) {
        return;
    }
    request("canvas.subscribe", {{"enabled", m_previewEnabled}},
        [this](const QJsonObject &, const QString &error) {
            // A daemon still running from before an upgrade has no canvas.subscribe.
            if (!error.isEmpty() && m_previewEnabled && connected()) {
                m_previewPoll.start();
            }
        });
}

void DaemonClient::pollPreview()
{
    const bool waiting = std::any_of(m_pending.cbegin(), m_pending.cend(),
        [](const Pending &pending) { return pending.method == "canvas.get"; });
    if (waiting) {
        return;
    }
    request("canvas.get", {}, [this](const QJsonObject &frame, const QString &error) {
        // Ignore a snapshot that arrives after polling stopped.
        if (!error.isEmpty() || !m_previewPoll.isActive()) {
            return;
        }
        const auto image = QImage::fromData(
            QByteArray::fromBase64(frame.value("data").toString().toLatin1()), "PNG")
            .convertToFormat(QImage::Format_RGB32);
        if (image.isNull() || image == m_previewImage) {
            return;
        }
        m_previewImage = image;
        m_preview.clear();
        emit previewChanged();
    });
}

void DaemonClient::setPreviewEnabled(bool enabled)
{
    if (m_previewEnabled == enabled) {
        return;
    }
    m_previewEnabled = enabled;
    m_previewPoll.stop();
    if (connected()) {
        syncPreviewSubscription();
    }
}

void DaemonClient::selectEffect(const QString &id)
{
    // Flush edits before switching so a delayed slider update cannot target the new effect.
    applyQueued();
    requestLighting("effect.set", {{"id", id}}, [this](const QJsonObject &state, const QString &error) {
        m_error = error;
        if (error.isEmpty()) {
            m_effect = state.toVariantMap();
        }
        emit changed();
    });
}

void DaemonClient::setParameter(const QString &device, const QString &property, const QVariant &value)
{
    const QJsonObject edit{{"id", device}, {"property", property},
                           {"value", QJsonValue::fromVariant(value)}};
    m_edits.insert(device + '/' + property, edit);
    if (!m_editTimer.isActive()) {
        m_editTimer.start();
    }
}

void DaemonClient::applyQueued()
{
    m_editTimer.stop();
    const auto edits = m_edits;
    m_edits.clear();
    QJsonObject effectValues;
    for (const auto &edit : edits) {
        if (edit.value("id").toString().isEmpty()) {
            effectValues.insert(edit.value("property").toString(), edit.value("value"));
        } else {
            request("devices.setProperty", edit, [this](const QJsonObject &, const QString &error) {
                m_error = error;
                emit changed();
            });
        }
    }
    if (!effectValues.isEmpty()) {
        requestLighting("effect.set", {{"id", m_effect.value("id").toString()}, {"parameters", effectValues}},
            [this](const QJsonObject &state, const QString &error) {
                m_error = error;
                if (error.isEmpty()) {
                    m_effect = state.toVariantMap();
                }
                emit changed();
            });
    }
}

void DaemonClient::setPlacement(const QString &id, const QVariantMap &placement, bool commit,
                                const QString &zone)
{
    Placement candidate;
    QString error;
    if (id.isEmpty() || !Layout::placementFromJson(Layout::geometry(placement), &candidate,
                                                   &error, !zone.isEmpty())) {
        m_error = error;
        emit changed();
        return;
    }
    setItems({{{id, zone}, candidate}}, commit);
}

static QVariantMap placementFor(const QVariantMap &layout, const Layout::Target &target)
{
    const auto entry = layout.value(target.device).toMap();
    if (!target.zone.isEmpty()) {
        return entry.value("zoneLayout").toMap().value("placements").toMap().value(target.zone).toMap();
    }
    auto placement = Layout::geometry(entry).toVariantMap();
    if (entry.value("automatic").toBool()) {
        placement.insert("automatic", true);
    }
    return placement;
}

static void applyPlacement(QVariantMap &layout, const Layout::Target &target, const QVariantMap &placement)
{
    auto entry = layout.value(target.device).toMap();
    if (target.zone.isEmpty()) {
        entry.insert(placement);
        entry.insert("automatic", placement.value("automatic").toBool());
    } else {
        auto zones = entry.value("zoneLayout").toMap();
        auto placements = zones.value("placements").toMap();
        if (placement.isEmpty()) {
            placements.remove(target.zone);
        } else {
            placements.insert(target.zone, placement);
        }
        if (placements.isEmpty() && !zones.value("split").toBool()) {
            entry.remove("zoneLayout");
        } else {
            zones.insert("split", zones.value("split").toBool());
            zones.insert("placements", placements);
            entry.insert("zoneLayout", zones);
        }
    }
    layout.insert(target.device, entry);
}

void DaemonClient::setItems(const Layout::Items &items, bool commit, const QStringList &rotatedGroups,
                            double degrees)
{
    const bool multi = items.size() > 1 || !rotatedGroups.isEmpty();
    if (m_dragging) {
        // Every pointer sample is relative to the press, including a return to the origin.
        m_layout = m_dragOrigin;
        m_groups = m_dragGroups;
        m_layoutEdits.clear();
    } else if (multi) {
        sendPlacements();
    }
    const auto before = m_layout;
    const auto groups = m_groups;
    for (const auto &id : rotatedGroups) {
        auto &group = m_groups[id];
        group.rotation = Layout::rotate({}, group.rotation + degrees, false).rotation;
    }
    for (auto it = items.begin(); it != items.end(); ++it) {
        const auto placement = Layout::json(it.value()).toVariantMap();
        applyPlacement(m_layout, it.key(), placement);
        if (m_dragging || !multi) {
            m_layoutEdits.insert(it.key(), placement);
        }
    }
    if (!m_dragging) {
        rememberTransform(before, groups, items.keys(), multi);
        if (commit) {
            sendPlacements();
        } else if (!m_layoutTimer.isActive()) {
            m_layoutTimer.start();
        }
    }
    ++m_layoutRevision;
    emit changed();
}

void DaemonClient::writeLayout(const QString &method, const QJsonObject &params,
                               std::function<void(bool)> done)
{
    ++m_layoutRevision;
    ++m_layoutPending;
    requestLighting(method, params, [this, done = std::move(done)](const QJsonObject &, const QString &error) {
        --m_layoutPending;
        m_error = error;
        if (done) {
            done(error.isEmpty());
        }
        emit changed();
    });
}

void DaemonClient::sendPlacements()
{
    m_layoutTimer.stop();
    const auto edits = m_layoutEdits;
    m_layoutEdits.clear();
    if (edits.size() == 1) {
        auto params = Layout::targetToJson(edits.firstKey());
        params.insert("placement", QJsonObject::fromVariantMap(edits.first()));
        writeLayout("layout.set", params);
    } else if (!edits.isEmpty()) {
        LayoutState state;
        state.placements = edits;
        sendRestore(state);
    }
}

void DaemonClient::beginLayoutDrag()
{
    if (!m_dragging) {
        sendPlacements();
        m_dragOrigin = m_layout;
        m_dragGroups = m_groups;
        m_dragging = true;
    }
}

void DaemonClient::cancelLayoutDrag()
{
    if (!m_dragging) {
        return;
    }
    m_dragging = false;
    m_layoutTimer.stop();
    m_layoutEdits.clear();
    m_layout = m_dragOrigin;
    m_groups = m_dragGroups;
    m_dragOrigin.clear();
    m_dragGroups.clear();
    ++m_layoutRevision;
    emit changed();
    if (connected()) {
        refresh();
    }
}

void DaemonClient::endLayoutDrag()
{
    if (!m_dragging) {
        return;
    }
    m_dragging = false;
    const bool multi = m_groups != m_dragGroups || m_layoutEdits.size() > 1;
    rememberTransform(m_dragOrigin, m_dragGroups, m_layoutEdits.keys(), multi);
    if (multi) {
        m_layoutEdits.clear();
    } else {
        sendPlacements();
    }
    m_dragOrigin.clear();
    m_dragGroups.clear();
    emit changed();
}

void DaemonClient::renameZone(const Layout::Target &target, const QString &name)
{
    if (target.zone.isEmpty() || (!name.isEmpty() && !Profiles::validName(name))) {
        return;
    }
    cancelLayoutDrag();
    const auto previous = m_layout.value(target.device).toMap().value("customZoneNames")
        .toMap().value(target.zone).toString();
    if (previous != name.trimmed()) {
        // Replay only this label, even if another client moves a zone in the meantime.
        LayoutEdit edit{{{}, {}, {}, {}, target, previous}, {{}, {}, {}, {}, target, name.trimmed()}};
        pushLayoutEdit(edit);
        restoreLayout(edit, HistoryAction::Add);
    }
}

void DaemonClient::setShape(const Layout::Target &target, const Shape &shape)
{
    if (target.isEmpty() || !m_layout.contains(target.device)) {
        return;
    }
    cancelLayoutDrag();
    sendPlacements();
    const auto beforeEntry = m_layout.value(target.device).toMap();
    const Shape previous = shapeForLayout(m_layout, target);
    if (previous == shape) {
        return;
    }
    LayoutEdit edit;
    edit.before.shapes.insert(target, previous);
    edit.after.shapes.insert(target, shape);

    // A ring's placement adjustment belongs to the same patch as its shape.
    if (shape.kind == Shape::Kind::Ring && previous.kind != Shape::Kind::Ring) {
        const auto original = placementFor(m_layout, target);
        const bool zone = !target.zone.isEmpty();
        Placement current;
        bool valid = Layout::placementFromJson(Layout::geometry(original), &current, nullptr, zone);
        if (zone && original.isEmpty() && beforeEntry.value("zoneLayout").toMap().value("split").toBool()
            && Layout::placementFromJson(Layout::geometry(beforeEntry), &current, nullptr)) {
            Layout layout;
            layout.placements.insert(target.device, current);
            current = layout.zonePlacement(target.device, target.zone, QJsonArray::fromVariantList(m_devices));
            valid = true;
        }
        if (valid) {
            const auto rounded = Shape::roundPlacement(current, zone);
            if (!(rounded == current) || original.isEmpty() || original.value("automatic").toBool()) {
                edit.after.placements.insert(target, Layout::json(rounded).toVariantMap());
            }
        }
    }
    edit.waitForReply = true;
    restoreLayout(edit, HistoryAction::Add);
}

void DaemonClient::setItemsAndShapes(const Layout::Items &items, const QMap<Layout::Target, Shape> &shapes)
{
    if (items.isEmpty() && shapes.isEmpty()) {
        return;
    }
    cancelLayoutDrag();
    sendPlacements();
    LayoutEdit edit;
    for (auto it = items.cbegin(); it != items.cend(); ++it) {
        if (it.key().isEmpty() || !m_layout.contains(it.key().device)) {
            continue;
        }
        const auto from = placementFor(m_layout, it.key());
        const auto to = Layout::json(it.value()).toVariantMap();
        if (from != to) {
            edit.before.placements.insert(it.key(), from);
            edit.after.placements.insert(it.key(), to);
        }
    }
    for (auto it = shapes.cbegin(); it != shapes.cend(); ++it) {
        if (it.key().isEmpty() || !m_layout.contains(it.key().device)) {
            continue;
        }
        const Shape previous = shapeForLayout(m_layout, it.key());
        if (previous != it.value()) {
            edit.before.shapes.insert(it.key(), previous);
            edit.after.shapes.insert(it.key(), it.value());
        }
    }
    if (edit.after.placements.isEmpty() && edit.after.shapes.isEmpty()) {
        return;
    }
    edit.waitForReply = true;
    restoreLayout(edit, HistoryAction::Add);
}

void DaemonClient::setGroups(const Layout::Groups &groups)
{
    cancelLayoutDrag();
    sendPlacements();
    if (groups != m_groups) {
        const auto before = m_groups;
        m_groups = groups;
        rememberLayout(m_layout, before);
        sendRestore({{}, groups, {}, {}});
        emit changed();
    }
}

void DaemonClient::setOrder(const Layout::Order &order)
{
    cancelLayoutDrag();
    sendPlacements();
    if (order != m_order) {
        const auto before = m_order;
        m_order = order;
        rememberLayout(m_layout, {}, before);
        sendRestore({{}, {}, order, {}});
        emit changed();
    }
}

void DaemonClient::setHidden(const Layout::Hidden &hidden)
{
    cancelLayoutDrag();
    sendPlacements();
    if (hidden != m_hidden) {
        const auto before = m_hidden;
        m_hidden = hidden;
        rememberLayout(m_layout, {}, {}, before);
        sendRestore({{}, {}, {}, hidden});
        emit changed();
    }
}

void DaemonClient::rememberLayout(const QVariantMap &before, std::optional<Layout::Groups> groups,
                                  std::optional<Layout::Order> order,
                                  std::optional<Layout::Hidden> hidden)
{
    LayoutEdit edit;
    if (groups && *groups != m_groups) {
        // Undo must leave other groups at their latest polled angles.
        edit.before.groups.emplace();
        edit.after.groups.emplace();
        for (auto it = groups->cbegin(); it != groups->cend(); ++it) {
            if (!(m_groups.value(it.key()) == it.value())) {
                edit.before.groups->insert(it.key(), it.value());
            }
        }
        for (auto it = m_groups.cbegin(); it != m_groups.cend(); ++it) {
            if (!(groups->value(it.key()) == it.value())) {
                edit.after.groups->insert(it.key(), it.value());
            }
        }
    }
    if (order && *order != m_order) {
        edit.before.order = order;
        edit.after.order = m_order;
    }
    if (hidden && *hidden != m_hidden) {
        // History owns only the targets this edit changed. Other clients can
        // change the rest of the set before either undo or redo.
        edit.before.hidden.emplace();
        edit.after.hidden.emplace();
        for (const auto &target : *hidden) {
            if (!m_hidden.count(target)) {
                edit.before.hidden->insert(target);
            }
        }
        for (const auto &target : m_hidden) {
            if (!hidden->count(target)) {
                edit.after.hidden->insert(target);
            }
        }
    }
    // Store only edited devices so undo cannot revert unrelated hotplug or polling state.
    for (auto it = before.begin(); it != before.end(); ++it) {
        if (it.value() != m_layout.value(it.key())) {
            edit.before.devices.insert(it.key(), it.value());
            edit.after.devices.insert(it.key(), m_layout.value(it.key()));
        }
    }
    if (edit.before.devices.isEmpty() && !edit.before.groups && !edit.before.order
        && !edit.before.hidden) {
        return;
    }
    pushLayoutEdit(edit);
}

void DaemonClient::rememberTransform(const QVariantMap &before, const Layout::Groups &groups,
                                     const QList<Layout::Target> &targets, bool acknowledged)
{
    LayoutEdit edit;
    for (const auto &target : targets) {
        const auto from = placementFor(before, target);
        const auto to = placementFor(m_layout, target);
        if (from != to) {
            edit.before.placements.insert(target, from);
            edit.after.placements.insert(target, to);
        }
    }
    for (auto it = groups.begin(); it != groups.end(); ++it) {
        const auto angle = m_groups.value(it.key()).rotation;
        if (angle != it->rotation) {
            edit.before.rotations.insert(it.key(), it->rotation);
            edit.after.rotations.insert(it.key(), angle);
        }
    }
    if (edit.after.placements.isEmpty() && edit.after.rotations.isEmpty()) {
        return;
    }
    edit.waitForReply = acknowledged;
    if (acknowledged) {
        submitRestore(edit, HistoryAction::Add, edit.after);
    } else {
        pushLayoutEdit(edit);
    }
}

void DaemonClient::pushLayoutEdit(const LayoutEdit &edit)
{
    // Later edits must stay above a pending restore, even before its reply.
    if (!m_pendingRestores.isEmpty()) {
        m_pendingRestores.last()->following.append(edit);
    } else {
        commitLayoutEdit(edit);
    }
}

void DaemonClient::commitLayoutEdit(const LayoutEdit &edit)
{
    m_undo.append(edit);
    if (m_undo.size() > 100) {
        m_undo.removeFirst();
    }
    m_redo.clear();
}

Shape DaemonClient::shapeForLayout(const QVariantMap &layout, const Layout::Target &target)
{
    const auto entry = layout.value(target.device).toMap();
    Shape shape;
    const QJsonValue value = target.zone.isEmpty()
        ? QJsonValue::fromVariant(entry.value("shape"))
        : QJsonValue::fromVariant(entry.value("zoneShapes").toMap().value(target.zone));
    if (value.isObject()) {
        Shape::fromJson(value, &shape);
    }
    return shape;
}

void DaemonClient::applyShape(QVariantMap &layout, const Layout::Target &target, const Shape &shape)
{
    auto entry = layout.value(target.device).toMap();
    if (target.zone.isEmpty()) {
        if (shape.isDefault()) {
            entry.remove("shape");
        } else {
            entry.insert("shape", shape.toJson().toVariantMap());
        }
    } else {
        auto shapes = entry.value("zoneShapes").toMap();
        if (shape.isDefault()) {
            shapes.remove(target.zone);
        } else {
            shapes.insert(target.zone, shape.toJson().toVariantMap());
        }
        if (shapes.isEmpty()) {
            entry.remove("zoneShapes");
        } else {
            entry.insert("zoneShapes", shapes);
        }
    }
    layout.insert(target.device, entry);
}

void DaemonClient::submitRestore(const LayoutEdit &edit, HistoryAction action, const LayoutState &state)
{
    const auto pending = std::make_shared<PendingRestore>(PendingRestore{edit, action, {}, {}});
    m_pendingRestores.append(pending);
    sendRestore(state, [this, pending](bool accepted) {
        pending->accepted = accepted;
        finishRestores();
    });
}

void DaemonClient::finishRestores()
{
    while (!m_pendingRestores.isEmpty() && m_pendingRestores.first()->accepted.has_value()) {
        const auto step = m_pendingRestores.takeFirst();
        if (*step->accepted) {
            switch (step->action) {
            case HistoryAction::Add:
                commitLayoutEdit(step->edit);
                break;
            case HistoryAction::Undo:
                m_redo.append(m_undo.takeLast());
                break;
            case HistoryAction::Redo:
                m_undo.append(m_redo.takeLast());
                break;
            }
        } else {
            rejectRestore(*step);
        }
        for (const auto &edit : std::as_const(step->following)) {
            commitLayoutEdit(edit);
        }
    }
}

void DaemonClient::rejectRestore(PendingRestore &step)
{
    const bool undo = step.action == HistoryAction::Undo;
    auto previous = undo ? step.edit.after : step.edit.before;
    const auto &attempted = undo ? step.edit.before : step.edit.after;
    // Later edits and drag origins may have captured the optimistic preview.
    // Correct their starting values without reverting newer changes.
    const auto repair = [&](QVariantMap &devices, Layout::Groups *groups) {
        for (auto it = previous.shapes.cbegin(); it != previous.shapes.cend(); ++it) {
            if (devices.contains(it.key().device)) {
                applyShape(devices, it.key(), it.value());
            }
        }
        for (auto it = attempted.placements.begin(); it != attempted.placements.end(); ++it) {
            if (devices.contains(it.key().device) && placementFor(devices, it.key()) == it.value()) {
                applyPlacement(devices, it.key(), previous.placements.value(it.key()));
            }
        }
        for (auto it = attempted.rotations.begin(); it != attempted.rotations.end(); ++it) {
            if (groups && groups->contains(it.key()) && groups->value(it.key()).rotation == it.value()) {
                (*groups)[it.key()].rotation = previous.rotations.value(it.key());
            }
        }
    };
    const auto repairEdit = [&](LayoutEdit &edit) {
        for (auto it = edit.before.placements.begin(); it != edit.before.placements.end(); ++it) {
            if (attempted.placements.contains(it.key()) && attempted.placements.value(it.key()) == it.value()) {
                it.value() = previous.placements.value(it.key());
            }
        }
        for (auto it = edit.before.rotations.begin(); it != edit.before.rotations.end(); ++it) {
            if (attempted.rotations.contains(it.key()) && attempted.rotations.value(it.key()) == it.value()) {
                it.value() = previous.rotations.value(it.key());
            }
        }
        for (auto it = edit.before.shapes.begin(); it != edit.before.shapes.end(); ++it) {
            if (previous.shapes.contains(it.key())) {
                it.value() = previous.shapes.take(it.key());
            }
        }
        // Splits, rejoins and renames keep whole snapshots, so redo needs the repair too.
        repair(edit.before.devices, edit.before.groups ? &*edit.before.groups : nullptr);
        repair(edit.after.devices, edit.after.groups ? &*edit.after.groups : nullptr);
    };
    for (auto &edit : step.following) {
        repairEdit(edit);
    }
    for (const auto &pending : std::as_const(m_pendingRestores)) {
        repairEdit(pending->edit);
        for (auto &edit : pending->following) {
            repairEdit(edit);
        }
    }
    repair(m_dragOrigin, &m_dragGroups);
    repair(m_layout, &m_groups);
}

void DaemonClient::restoreLayout(LayoutEdit edit, HistoryAction action)
{
    const auto &state = action == HistoryAction::Undo ? edit.before : edit.after;
    auto &previous = action == HistoryAction::Undo ? edit.after : edit.before;
    sendPlacements();
    for (auto it = state.placements.begin(); it != state.placements.end(); ++it) {
        previous.placements.insert(it.key(), placementFor(m_layout, it.key()));
        applyPlacement(m_layout, it.key(), it.value());
    }
    for (auto it = state.rotations.begin(); it != state.rotations.end(); ++it) {
        if (m_groups.contains(it.key())) {
            previous.rotations.insert(it.key(), m_groups.value(it.key()).rotation);
            m_groups[it.key()].rotation = it.value();
        }
    }
    auto restored = state;
    QSet<QString> rejoinedDevices;
    for (auto it = state.shapes.cbegin(); it != state.shapes.cend(); ++it) {
        previous.shapes.insert(it.key(), shapeForLayout(m_layout, it.key()));
        applyShape(m_layout, it.key(), it.value());
        const auto entry = m_layout.value(it.key().device).toMap();
        if (!it.key().zone.isEmpty() && !entry.value("zoneLayout").toMap().value("split").toBool()
            && restored.placements.remove(it.key())) {
            rejoinedDevices.insert(it.key().device);
        }
    }
    for (const auto &deviceId : std::as_const(rejoinedDevices)) {
        // Only a full device restore can adjust a rejoined zone's stored geometry.
        restored.devices.insert(deviceId, m_layout.value(deviceId).toMap());
        restored.placements.removeIf([&](const auto &entry) { return entry.key().device == deviceId; });
    }
    if (edit.waitForReply) {
        submitRestore(edit, action, restored);
        emit changed();
        return;
    }
    for (auto it = state.devices.begin(); it != state.devices.end(); ++it) {
        auto entry = it.value().toMap();
        const auto current = m_layout.value(it.key()).toMap();
        for (const auto key : {"customZoneNames", "shape", "zoneShapes"}) {
            entry.remove(key);
        }
        for (const auto key : {"name", "connected", "zoneNames", "customZoneNames", "shape", "zoneShapes"}) {
            if (current.contains(key)) {
                entry.insert(key, current.value(key));
            }
        }
        restored.devices.insert(it.key(), entry);
        m_layout.insert(it.key(), entry);
    }
    if (!state.renamed.isEmpty()) {
        auto entry = m_layout.value(state.renamed.device).toMap();
        auto labels = entry.value("customZoneNames").toMap();
        if (state.name.isEmpty()) {
            labels.remove(state.renamed.zone);
        } else {
            labels.insert(state.renamed.zone, state.name);
        }
        if (labels.isEmpty()) {
            entry.remove("customZoneNames");
        } else {
            entry.insert("customZoneNames", labels);
        }
        m_layout.insert(state.renamed.device, entry);
    }
    if (state.groups) {
        for (auto it = previous.groups->begin(); it != previous.groups->end(); ++it) {
            m_groups.remove(it.key());
        }
        m_groups.insert(*state.groups);
    }
    if (state.order) {
        m_order = *state.order;
    }
    if (state.hidden) {
        for (const auto &target : *previous.hidden) {
            m_hidden.erase(target);
        }
        m_hidden.insert(state.hidden->begin(), state.hidden->end());
    }
    // Another client may have split or rejoined a member since this edit.
    const auto stale = [this](const Layout::Target &target) {
        const auto zones = m_layout.value(target.device).toMap().value("zoneLayout").toMap();
        return zones.value("split").toBool() == target.zone.isEmpty();
    };
    Layout::removeMembers(m_groups, stale);
    Layout::removeTargets(m_order, stale);
    Layout::removeTargets(m_hidden, stale);
    if (restored.groups) {
        restored.groups = m_groups;
    }
    if (restored.order) {
        restored.order = m_order;
    }
    if (restored.hidden) {
        restored.hidden = m_hidden;
    }
    sendRestore(restored);
    if (action == HistoryAction::Undo) {
        m_redo.append(m_undo.takeLast());
    } else if (action == HistoryAction::Redo) {
        m_undo.append(m_redo.takeLast());
    }
    emit changed();
}

void DaemonClient::sendRestore(const LayoutState &state, std::function<void(bool)> done)
{
    QJsonObject devices;
    for (auto it = state.devices.begin(); it != state.devices.end(); ++it) {
        const auto entry = it.value().toMap();
        const QJsonValue whole = entry.value("automatic").toBool()
            ? QJsonValue::Null : QJsonValue(Layout::geometry(entry));
        devices.insert(it.key(), QJsonObject{{"placement", whole},
            {"zones", QJsonValue::fromVariant(entry.value("zoneLayout"))}});
    }
    if (!state.renamed.isEmpty()) {
        auto device = devices.value(state.renamed.device).toObject();
        device.insert("customZoneNames", QJsonObject{{state.renamed.zone, state.name}});
        devices.insert(state.renamed.device, device);
    }
    for (auto it = state.shapes.cbegin(); it != state.shapes.cend(); ++it) {
        const auto &target = it.key();
        auto device = devices.value(target.device).toObject();
        const QJsonValue shapeValue = it.value().isDefault()
            ? QJsonValue::Null : QJsonValue(it.value().toJson());
        if (target.zone.isEmpty()) {
            device.insert("shape", shapeValue);
        } else {
            auto zoneShapes = device.value("zoneShapes").toObject();
            zoneShapes.insert(target.zone, shapeValue);
            device.insert("zoneShapes", zoneShapes);
        }
        devices.insert(target.device, device);
    }
    QJsonObject params{{"devices", devices}};
    if (!state.placements.isEmpty()) {
        QJsonArray placements;
        for (auto it = state.placements.begin(); it != state.placements.end(); ++it) {
            auto entry = Layout::targetToJson(it.key());
            entry.insert("placement", it->isEmpty() || it->value("automatic").toBool()
                ? QJsonValue::Null : QJsonValue(Layout::geometry(it.value())));
            placements.append(entry);
        }
        params.insert("placements", placements);
    }
    if (!state.rotations.isEmpty()) {
        QJsonObject rotations;
        for (auto it = state.rotations.begin(); it != state.rotations.end(); ++it) {
            rotations.insert(it.key(), it.value());
        }
        params.insert("groupRotations", rotations);
    }
    if (state.groups) {
        params.insert("groups", Layout::groupsToJson(*state.groups));
    }
    if (state.order) {
        params.insert("order", Layout::orderToJson(*state.order));
    }
    if (state.hidden) {
        params.insert("hidden", Layout::hiddenToJson(*state.hidden));
    }
    writeLayout("layout.restore", params, std::move(done));
}

void DaemonClient::undoLayout()
{
    if (m_dragging || !m_pendingRestores.isEmpty() || m_undo.isEmpty()) {
        return;
    }
    restoreLayout(m_undo.last(), HistoryAction::Undo);
}

void DaemonClient::redoLayout()
{
    if (m_dragging || !m_pendingRestores.isEmpty() || m_redo.isEmpty()) {
        return;
    }
    restoreLayout(m_redo.last(), HistoryAction::Redo);
}

void DaemonClient::toggleSplit(const QString &id)
{
    changeZones(id, {});
}

void DaemonClient::changeZones(const QString &id, const QString &resetZone)
{
    cancelLayoutDrag();
    sendPlacements();
    const auto before = m_layout;
    const auto groups = m_groups;
    const auto order = m_order;
    const auto hidden = m_hidden;
    updateZones(id, resetZone);
    const bool split = m_layout.value(id).toMap().value("zoneLayout").toMap().value("split").toBool();
    if (resetZone.isEmpty()) {
        const auto stale = [&](const Layout::Target &target) {
            return target.device == id && target.zone.isEmpty() == split;
        };
        Layout::removeMembers(m_groups, stale);
        Layout::removeTargets(m_order, stale);
        Layout::removeTargets(m_hidden, stale);
        rememberLayout(before, groups, order, hidden);
        writeLayout(split ? "layout.split" : "layout.rejoin", {{"id", id}});
    } else {
        rememberTransform(before, groups, {{id, resetZone}}, false);
        writeLayout("layout.reset", {{"id", id}, {"zone", resetZone}});
    }
    emit changed();
}

void DaemonClient::updateZones(const QString &id, const QString &resetZone)
{
    auto entry = m_layout.value(id).toMap();
    const auto state = entry.value("zoneLayout").toMap();
    auto placements = state.value("placements").toMap();
    const bool reset = !resetZone.isEmpty();
    const bool split = reset || !state.value("split").toBool();
    if (split && entry.value("connected").toBool()) {
        Placement whole;
        if (!Layout::placementFromJson(Layout::geometry(entry), &whole, nullptr)) {
            return;
        }
        for (const auto &value : std::as_const(m_devices)) {
            if (value.toMap().value("id") != id) {
                continue;
            }
            const auto device = QJsonObject::fromVariantMap(value.toMap());
            const auto zoneShapes = entry.value("zoneShapes").toMap();
            for (const auto &item : device.value("zones").toArray()) {
                const auto zone = item.toObject();
                const auto key = zone.value("id").toString();
                if (reset ? key == resetZone : !placements.contains(key)) {
                    auto seed = Layout::zonePlacementFromWhole(device, zone, whole);
                    Shape zoneShape;
                    if (!reset && Shape::fromJson(QJsonValue::fromVariant(zoneShapes.value(key)), &zoneShape)
                        && zoneShape.kind == Shape::Kind::Ring) {
                        seed = Shape::roundPlacement(seed, true);
                    }
                    placements.insert(key, Layout::json(seed).toVariantMap());
                }
            }
        }
    } else if (reset) {
        placements.insert(resetZone, Layout::json({}).toVariantMap());
    }
    if (!split && placements.isEmpty()) {
        entry.remove("zoneLayout");
    } else {
        entry.insert("zoneLayout", QVariantMap{{"split", split}, {"placements", placements}});
    }
    m_layout.insert(id, entry);
}

void DaemonClient::resetPlacement(const QString &id, const QString &zone)
{
    if (!zone.isEmpty()) {
        changeZones(id, zone);
        return;
    }
    cancelLayoutDrag();
    sendPlacements();
    const auto before = m_layout;
    const auto groups = m_groups;
    const auto order = m_order;
    const auto hidden = m_hidden;
    if (id.isEmpty()) {
        for (auto &group : m_groups) {
            group.rotation = 0;
        }
    }
    for (const auto &key : m_layout.keys()) {
        if (id.isEmpty() || key == id) {
            resetDevice(key);
        }
    }
    rememberLayout(before, groups, order, hidden);
    writeLayout("layout.reset", id.isEmpty() ? QJsonObject{} : QJsonObject{{"id", id}});
    emit changed();
}

void DaemonClient::resetItems(const QList<Layout::Target> &targets, const QStringList &selectedGroups)
{
    cancelLayoutDrag();
    sendPlacements();
    const auto before = m_layout;
    const auto groups = m_groups;
    for (const auto &id : selectedGroups) {
        m_groups[id].rotation = 0;
    }
    const auto devices = QJsonArray::fromVariantList(m_devices);
    for (const auto &target : targets) {
        if (target.zone.isEmpty()) {
            const bool connected = m_layout.value(target.device).toMap().value("connected", true).toBool();
            const auto box = connected ? Layout{}.placement(target.device, devices) : Placement{};
            auto placement = Layout::json(box).toVariantMap();
            placement.insert("automatic", connected);
            applyPlacement(m_layout, target, placement);
        } else {
            updateZones(target.device, target.zone);
        }
    }
    rememberTransform(before, groups, targets, true);
    emit changed();
}

void DaemonClient::resetDevice(const QString &id)
{
    auto entry = m_layout.value(id).toMap();
    if (entry.value("connected", true).toBool()) {
        const auto devices = QJsonArray::fromVariantList(m_devices);
        entry.insert(Layout::json(Layout{}.placement(id, devices)).toVariantMap());
        entry.insert("automatic", true);
        entry.remove("zoneLayout");
        const auto stale = [&](const Layout::Target &target) {
            return target.device == id && !target.zone.isEmpty();
        };
        Layout::removeMembers(m_groups, stale);
        Layout::removeTargets(m_order, stale);
        Layout::removeTargets(m_hidden, stale);
    } else {
        const auto full = Layout::json({}).toVariantMap();
        entry.insert(full);
        if (entry.contains("zoneLayout")) {
            auto state = entry.value("zoneLayout").toMap();
            auto placements = state.value("placements").toMap();
            for (auto &placement : placements) {
                placement = full;
            }
            state.insert("placements", placements);
            entry.insert("zoneLayout", state);
        }
    }
    m_layout.insert(id, entry);
}

void DaemonClient::setStartCommand(const QString &binary, const QStringList &arguments)
{
    m_startBinary = binary;
    m_startArguments = arguments;
}

bool DaemonClient::integerParameter(const QVariantMap &spec)
{
    return Parameters::integer(spec);
}

void DaemonClient::startDaemon()
{
    if (m_startProcess.state() != QProcess::NotRunning) {
        return;
    }
    m_startError.clear();
    m_startProcess.disconnect(this);
    connect(&m_startProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        m_startError = tr("Cannot start daemon: %1").arg(m_startProcess.errorString());
        emit changed();
    });
    connect(&m_startProcess, &QProcess::finished, this, [this](int code, QProcess::ExitStatus state) {
        if (code != 0 || state != QProcess::NormalExit) {
            m_startError = tr("Cannot start daemon: %1").arg(
                QString::fromLocal8Bit(m_startProcess.readAllStandardError()).trimmed());
            if (m_startError.endsWith(": ")) {
                m_startError += tr("Command failed (exit %1).").arg(code);
            }
        } else {
            connectToDaemon();
        }
        emit changed();
    });
    m_startProcess.start(m_startBinary, m_startArguments);
    emit changed();
}

void DaemonClient::setOutput(const QString &device, const QString &key, const QVariant &value)
{
    const auto json = value.isValid() ? QJsonValue::fromVariant(value) : QJsonValue(QJsonValue::Null);
    m_outputEdits[device].insert(key, json);
    if (!m_outputTimer.isActive()) {
        m_outputTimer.start();
    }
}

void DaemonClient::sendOutputEdits()
{
    m_outputTimer.stop();
    const auto edits = m_outputEdits;
    m_outputEdits.clear();
    for (auto it = edits.begin(); it != edits.end(); ++it) {
        auto params = it.value();
        if (!it.key().isEmpty()) {
            params.insert("device", it.key());
        }
        requestLighting("output.set", params, [this](const QJsonObject &result, const QString &error) {
            m_error = error;
            if (error.isEmpty()) {
                m_output = result.toVariantMap();
            }
            emit changed();
        });
    }
}

void DaemonClient::resetWhiteBalance()
{
    for (const auto &key : {"red", "green", "blue"}) {
        setOutput({}, key, 1.0);
    }
}

void DaemonClient::resetOutput()
{
    m_outputEdits.remove(QString());
    requestLighting("output.set", OutputCorrection::defaults(),
        [this](const QJsonObject &result, const QString &error) {
            m_error = error;
            if (error.isEmpty()) {
                m_output = result.toVariantMap();
            }
            emit changed();
        });
}

void DaemonClient::resetDeviceOutput(const QString &device)
{
    if (device.isEmpty()) {
        return;
    }
    m_outputEdits.remove(device);
    QJsonObject params{{"device", device}};
    const auto defaults = OutputCorrection::defaults();
    for (auto it = defaults.begin(); it != defaults.end(); ++it) {
        params.insert(it.key(), QJsonValue::Null);
    }
    requestLighting("output.set", params, [this](const QJsonObject &result, const QString &error) {
        m_error = error;
        if (error.isEmpty()) {
            m_output = result.toVariantMap();
        }
        emit changed();
    });
}
