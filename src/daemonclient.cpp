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
    connect(&m_socket, &QLocalSocket::connected, this, &DaemonClient::changed);
    connect(&m_socket, &QLocalSocket::readyRead, this, &DaemonClient::readReplies);
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        m_previewPoll.stop();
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
    const auto active = result.value("activeProfile");
    if (action == "status") {
        m_status = result;
    } else {
        m_status.insert("activeProfile", active);
        m_status.insert("unsavedChanges", result.value("unsavedChanges"));
    }
    // Status cannot distinguish a remote save from a remote apply. A local save
    // changes the active ID too, but leaves the layout and its history intact.
    const bool switched = !previous.isUndefined() && active.isObject()
        && active.toObject().value("id") != previous.toObject().value("id");
    if (action == "apply" || (switched && action != "save")) {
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
            if (id.toULongLong() > m_statusFloor) {
                acceptProfileState(status, "status");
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

void DaemonClient::setItems(const Layout::Items &items, bool commit, const QStringList &rotatedGroups,
                            double degrees)
{
    if (m_dragging) {
        // Every pointer sample is relative to the press, including a return to the origin.
        m_layout = m_dragOrigin;
        m_groups = m_dragGroups;
        m_layoutEdits.clear();
    } else if (!rotatedGroups.isEmpty()) {
        sendPlacements();
    }
    const auto before = m_layout;
    const auto groups = m_groups;
    for (const auto &id : rotatedGroups) {
        auto &group = m_groups[id];
        group.rotation = Layout::rotate({}, group.rotation + degrees, false).rotation;
    }
    for (auto it = items.begin(); it != items.end(); ++it) {
        const auto &id = it.key().device;
        const auto &zone = it.key().zone;
        const auto object = Layout::json(it.value());
        auto local = m_layout.value(id).toMap();
        QJsonObject params{{"id", id}, {"placement", object}};
        if (zone.isEmpty()) {
            local.insert(object.toVariantMap());
            local.insert("automatic", false);
        } else {
            auto state = local.value("zoneLayout").toMap();
            auto placements = state.value("placements").toMap();
            placements.insert(zone, object.toVariantMap());
            state.insert("placements", placements);
            local.insert("zoneLayout", state);
            params.insert("zone", zone);
        }
        m_layout.insert(id, local);
        m_layoutEdits.insert({id, zone}, params);
    }
    if (!m_dragging) {
        if (groups != m_groups) {
            m_layoutEdits.clear();
            rememberLayout(before, groups, {}, {}, true);
        } else {
            rememberLayout(before);
        }
    }
    ++m_layoutRevision;
    emit changed();
    if (commit && !m_dragging) {
        sendPlacements();
    } else if (!m_dragging && !m_layoutTimer.isActive()) {
        m_layoutTimer.start();
    }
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
        writeLayout("layout.set", edits.first());
    } else if (!edits.isEmpty()) {
        LayoutState state;
        for (auto it = edits.begin(); it != edits.end(); ++it) {
            const auto &id = it.key().first;
            state.devices.insert(id, m_layout.value(id));
        }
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
    if (m_groups != m_dragGroups || m_layoutEdits.size() > 1) {
        m_layoutEdits.clear();
        rememberLayout(m_dragOrigin, m_dragGroups, {}, {}, true);
    } else {
        rememberLayout(m_dragOrigin);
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
    Shape previous;
    const QJsonValue previousValue = target.zone.isEmpty()
        ? QJsonValue::fromVariant(beforeEntry.value("shape"))
        : QJsonValue::fromVariant(beforeEntry.value("zoneShapes").toMap().value(target.zone));
    if (previousValue.isObject()) {
        Shape::fromJson(previousValue, &previous);
    }
    if (previous == shape) {
        return;
    }
    LayoutEdit edit;
    edit.before.shaped = target;
    edit.before.shape = previous;
    edit.after.shaped = target;
    edit.after.shape = shape;

    // Choosing Ring also rounds the target's placement in the same atomic undo step.
    if (shape.kind == Shape::Kind::Ring && previous.kind != Shape::Kind::Ring) {
        if (target.zone.isEmpty()) {
            Placement current;
            if (Layout::placementFromJson(Layout::geometry(beforeEntry), &current, nullptr)) {
                const Placement rounded = Shape::roundPlacement(current, false);
                if (!(rounded == current) || beforeEntry.value("automatic").toBool()) {
                    auto original = Layout::json(current).toVariantMap();
                    original.insert("automatic", beforeEntry.value("automatic").toBool());
                    edit.before.shapePlacement = original;
                    edit.after.shapePlacement = Layout::json(rounded).toVariantMap();
                }
            }
        } else {
            const auto state = beforeEntry.value("zoneLayout").toMap();
            const auto placements = state.value("placements").toMap();
            const bool hasZonePlacement = placements.contains(target.zone);
            if (state.value("split").toBool() || hasZonePlacement) {
                Placement current;
                bool valid = false;
                if (hasZonePlacement) {
                    valid = Layout::placementFromJson(
                        QJsonObject::fromVariantMap(placements.value(target.zone).toMap()),
                        &current, nullptr, true);
                } else if (Layout::placementFromJson(Layout::geometry(beforeEntry), &current, nullptr)) {
                    valid = true;
                    for (const auto &value : std::as_const(m_devices)) {
                        if (value.toMap().value("id") != target.device) {
                            continue;
                        }
                        const auto device = QJsonObject::fromVariantMap(value.toMap());
                        for (const auto &item : device.value("zones").toArray()) {
                            const auto zone = item.toObject();
                            if (zone.value("id") == target.zone) {
                                current = Layout::zonePlacementFromWhole(device, zone, current);
                                break;
                            }
                        }
                        break;
                    }
                }
                if (valid) {
                    const Placement rounded = Shape::roundPlacement(current, true);
                    if (!(rounded == current) || !hasZonePlacement) {
                        edit.before.shapePlacement = placements.value(target.zone).toMap();
                        edit.after.shapePlacement = Layout::json(rounded).toVariantMap();
                    }
                }
            }
        }
    }
    submitShape(edit, HistoryAction::Add);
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
                                  std::optional<Layout::Hidden> hidden, bool transform)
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
    if (transform) {
        edit.transform = true;
        auto state = edit.after;
        if (state.groups) {
            state.groups = m_groups;
        }
        submitRestore(edit, HistoryAction::Add, state);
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

void DaemonClient::applyShape(QVariantMap &layout, const LayoutState &state)
{
    auto entry = layout.value(state.shaped.device).toMap();
    if (state.shapePlacement) {
        if (state.shaped.zone.isEmpty()) {
            entry.insert(*state.shapePlacement);
            entry.insert("automatic", state.shapePlacement->value("automatic").toBool());
        } else {
            auto zones = entry.value("zoneLayout").toMap();
            auto placements = zones.value("placements").toMap();
            if (state.shapePlacement->isEmpty()) {
                placements.remove(state.shaped.zone);
            } else {
                placements.insert(state.shaped.zone, *state.shapePlacement);
            }
            if (placements.isEmpty() && !zones.value("split").toBool()) {
                entry.remove("zoneLayout");
            } else {
                zones.insert("split", zones.value("split").toBool());
                zones.insert("placements", placements);
                entry.insert("zoneLayout", zones);
            }
        }
    }
    if (state.shaped.zone.isEmpty()) {
        if (state.shape.isDefault()) {
            entry.remove("shape");
        } else {
            entry.insert("shape", state.shape.toJson().toVariantMap());
        }
    } else {
        auto shapes = entry.value("zoneShapes").toMap();
        if (state.shape.isDefault()) {
            shapes.remove(state.shaped.zone);
        } else {
            shapes.insert(state.shaped.zone, state.shape.toJson().toVariantMap());
        }
        if (shapes.isEmpty()) {
            entry.remove("zoneShapes");
        } else {
            entry.insert("zoneShapes", shapes);
        }
    }
    layout.insert(state.shaped.device, entry);
}

void DaemonClient::submitShape(const LayoutEdit &edit, HistoryAction action)
{
    sendPlacements();
    auto state = action == HistoryAction::Undo ? edit.before : edit.after;
    applyShape(m_layout, state);
    if (state.shapePlacement) {
        // The wire format requires both geometry fields. Merge only at send time.
        state.devices.insert(state.shaped.device, m_layout.value(state.shaped.device));
    }
    submitRestore(edit, action, state);
    emit changed();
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
        } else if (step->edit.transform) {
            rejectTransform(*step);
        } else {
            rejectShape(*step);
        }
        for (const auto &edit : std::as_const(step->following)) {
            commitLayoutEdit(edit);
        }
    }
}

void DaemonClient::rejectTransform(PendingRestore &step)
{
    const bool undo = step.action == HistoryAction::Undo;
    const auto &previous = undo ? step.edit.after : step.edit.before;
    const auto &attempted = undo ? step.edit.before : step.edit.after;
    // Keep later edits, but don't let their undo or a cancelled drag revive a rejected transform.
    const auto repair = [&](QVariantMap &devices, Layout::Groups *groups) {
        for (auto it = attempted.devices.begin(); it != attempted.devices.end(); ++it) {
            if (devices.value(it.key()) == it.value()) {
                devices.insert(it.key(), previous.devices.value(it.key()));
            }
        }
        if (groups && attempted.groups) {
            for (auto it = attempted.groups->begin(); it != attempted.groups->end(); ++it) {
                if (groups->value(it.key()) == it.value()) {
                    groups->insert(it.key(), previous.groups->value(it.key()));
                }
            }
        }
    };
    const auto repairEdit = [&](LayoutEdit &edit) {
        repair(edit.before.devices, edit.before.groups ? &*edit.before.groups : nullptr);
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

void DaemonClient::rejectShape(PendingRestore &step)
{
    // Later edits saw the optimistic shape. Correct their starting point
    // too, or undoing one of them can resurrect a rejected Ring.
    const bool undo = step.action == HistoryAction::Undo;
    auto previous = undo ? step.edit.after : step.edit.before;
    auto attempted = undo ? step.edit.before : step.edit.after;
    const auto repair = [&](QVariantMap &layout) {
        if (!layout.contains(previous.shaped.device)) {
            return;
        }
        if (previous.shapePlacement) {
            auto expected = layout;
            applyShape(expected, attempted);
            if (expected != layout) {
                // A subsequent move superseded the rejected placement.
                previous.shapePlacement.reset();
            }
        }
        applyShape(layout, previous);
    };
    const auto repairEdits = [&](QList<LayoutEdit> &edits) {
        for (auto &edit : edits) {
            repair(edit.before.devices);
            repair(edit.after.devices);
        }
    };
    repairEdits(step.following);
    for (const auto &next : std::as_const(m_pendingRestores)) {
        if (next->edit.before.shaped == previous.shaped) {
            next->edit.before.shape = previous.shape;
            previous.shape = next->edit.after.shape;
            attempted.shape = previous.shape;
            if (previous.shapePlacement && next->edit.before.shapePlacement) {
                next->edit.before.shapePlacement = previous.shapePlacement;
                previous.shapePlacement.reset();
            }
        }
        repairEdits(next->following);
    }
    repair(m_dragOrigin);
    repair(m_layout);
}

void DaemonClient::restoreLayout(const LayoutEdit &edit, HistoryAction action)
{
    const auto &state = action == HistoryAction::Undo ? edit.before : edit.after;
    const auto &previous = action == HistoryAction::Undo ? edit.after : edit.before;
    sendPlacements();
    auto restored = state;
    const auto before = m_layout;
    for (auto it = state.devices.begin(); it != state.devices.end(); ++it) {
        auto entry = it.value().toMap();
        const auto current = m_layout.value(it.key()).toMap();
        const auto prior = previous.devices.value(it.key()).toMap().value("zoneLayout").toMap();
        if (prior.value("split").toBool() && entry.value("zoneLayout").toMap().value("split").toBool()
            && current.value("zoneLayout").toMap().value("split").toBool()) {
            // Two groups may use different zones on the same controller. A
            // restore must send all zones, so merge only this transform's changes.
            const auto target = entry.value("zoneLayout").toMap().value("placements").toMap();
            const auto source = prior.value("placements").toMap();
            entry = current;
            auto zones = entry.value("zoneLayout").toMap();
            auto placements = zones.value("placements").toMap();
            for (auto zone = source.begin(); zone != source.end(); ++zone) {
                if (!target.contains(zone.key())) {
                    placements.remove(zone.key());
                }
            }
            for (auto zone = target.begin(); zone != target.end(); ++zone) {
                if (source.value(zone.key()) != zone.value()) {
                    placements.insert(zone.key(), zone.value());
                }
            }
            zones.insert("placements", placements);
            entry.insert("zoneLayout", zones);
        }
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
    if (edit.transform) {
        // Roll back to the live controller state if the merged write fails.
        auto pending = edit;
        auto &attempted = action == HistoryAction::Undo ? pending.before : pending.after;
        auto &previousState = action == HistoryAction::Undo ? pending.after : pending.before;
        attempted.devices = restored.devices;
        for (auto it = previousState.devices.begin(); it != previousState.devices.end(); ++it) {
            it.value() = before.value(it.key());
        }
        submitRestore(pending, action, restored);
    } else {
        sendRestore(restored);
        if (action == HistoryAction::Undo) {
            m_redo.append(m_undo.takeLast());
        } else if (action == HistoryAction::Redo) {
            m_undo.append(m_redo.takeLast());
        }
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
    if (!state.shaped.isEmpty()) {
        auto device = devices.value(state.shaped.device).toObject();
        const QJsonValue shapeValue = state.shape.isDefault()
            ? QJsonValue::Null : QJsonValue(state.shape.toJson());
        if (state.shaped.zone.isEmpty()) {
            device.insert("shape", shapeValue);
        } else {
            device.insert("zoneShapes", QJsonObject{{state.shaped.zone, shapeValue}});
        }
        devices.insert(state.shaped.device, device);
    }
    QJsonObject params{{"devices", devices}};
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
    if (!m_undo.last().after.shaped.isEmpty()) {
        submitShape(m_undo.last(), HistoryAction::Undo);
        return;
    }
    restoreLayout(m_undo.last(), HistoryAction::Undo);
}

void DaemonClient::redoLayout()
{
    if (m_dragging || !m_pendingRestores.isEmpty() || m_redo.isEmpty()) {
        return;
    }
    if (!m_redo.last().after.shaped.isEmpty()) {
        submitShape(m_redo.last(), HistoryAction::Redo);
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
    }
    rememberLayout(before, groups, order, hidden);
    if (!resetZone.isEmpty()) {
        writeLayout("layout.reset", {{"id", id}, {"zone", resetZone}});
    } else {
        writeLayout(split ? "layout.split" : "layout.rejoin", {{"id", id}});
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
    const auto order = m_order;
    const auto hidden = m_hidden;
    for (const auto &id : selectedGroups) {
        m_groups[id].rotation = 0;
    }
    for (const auto &target : targets) {
        if (target.zone.isEmpty()) {
            resetDevice(target.device);
        } else {
            updateZones(target.device, target.zone);
        }
    }
    rememberLayout(before, groups, order, hidden, true);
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
