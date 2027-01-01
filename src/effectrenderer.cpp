#include "effectrenderer.h"
#include "effectfiles.h"
#include "hostconfig.h"
#include "parameters.h"
#include "screenview.h"
#include "theme.h"
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMetaProperty>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickGraphicsDevice>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QSet>
#include <rhi/qrhi_platform.h>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {
// One sleeping watchdog per engine bounds JavaScript during creation and frame evaluation.
class Budget
{
public:
    explicit Budget(QQmlEngine *engine) : thread([this, engine] {
        std::unique_lock<std::mutex> lock(mutex);
        while (!stopped) {
            changed.wait(lock, [this] { return stopped || armed; });
            if (stopped) {
                break;
            }
            const auto current = generation;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
            if (!changed.wait_until(lock, deadline, [this, current] {
                return stopped || !armed || generation != current;
            })) {
                engine->setInterrupted(true);
                armed = false;
            }
        }
    }) {}

    ~Budget()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopped = true;
            changed.notify_one();
        }
        thread.join();
    }

    void arm(bool enabled)
    {
        std::lock_guard<std::mutex> lock(mutex);
        armed = enabled;
        ++generation;
        changed.notify_one();
    }

    struct Guard {
        Budget &budget;
        explicit Guard(Budget &budget) : budget(budget) { budget.arm(true); }
        ~Guard() { budget.arm(false); }
    };
private:
    std::mutex mutex;
    std::condition_variable changed;
    bool stopped = false;
    bool armed = false;
    unsigned generation = 0;
    std::thread thread;
};

struct Effect
{
    QQmlEngine engine;
    Budget budget{&engine};
    std::unique_ptr<QQuickItem> root;
    QList<QVariantMap> specs;
    QStringList warnings;
    QMap<QString, QString> links;

    QStringList audioInputs;
    bool screenInput = false;
    qint64 screenKey = 0;

    void applyScreen(const QImage &frame)
    {
        if (screenInput && frame.cacheKey() != screenKey) {
            screenKey = frame.cacheKey();
            QQmlProperty(root.get(), "screen", &engine).write(QVariant::fromValue(frame));
        }
    }

    void applyAudio(const AudioValues &audio)
    {
        for (const auto &key : audioInputs) {
            QVariant value;
            if (key == "audioSpectrum") {
                QVariantList bands;
                for (double band : audio.spectrum) {
                    bands.append(band);
                }
                value = bands;
            } else {
                value = key == "audioLevel" ? audio.level : key == "audioBass" ? audio.bass
                    : key == "audioMid" ? audio.mid : audio.treble;
            }
            QQmlProperty(root.get(), key, &engine).write(value);
        }
    }

    Effect()
    {
        engine.setOutputWarningsToStandardError(false);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors) {
                warnings.append(error.toString());
            }
        });
    }

    ~Effect()
    {
        QObject::disconnect(&engine, nullptr, &engine, nullptr);
        Budget::Guard guard(budget);
        root.reset();
    }

    void applyTheme(const QJsonObject &palette)
    {
        QVariantList colors;
        for (const auto &key : Theme::colorKeys()) {
            colors.append(QColor(palette.value(key).toString()));
        }
        QVariantMap inputs{{"palette", colors}};
        for (const auto &key : {"accent", "background", "foreground"}) {
            inputs.insert(key, QColor(palette.value(key).toString()));
        }
        for (auto it = links.begin(); it != links.end(); ++it) {
            inputs.insert(it.key(), QColor(palette.value(it.value()).toString()));
        }
        for (auto it = inputs.begin(); it != inputs.end(); ++it) {
            const int index = root->metaObject()->indexOfProperty(it.key().toUtf8());
            if (index >= 0 && (it.key() != "palette"
                || root->metaObject()->property(index).metaType().id() == QMetaType::QVariant)) {
                QQmlProperty(root.get(), it.key(), &engine).write(it.value());
            }
        }
    }

    bool create(const QString &path, const QJsonObject &values, const QJsonObject &palette, QString *error,
                const QByteArray *sourceBytes = nullptr, bool filterValues = false)
    {
        Budget::Guard guard(budget);
        const QUrl url = path.startsWith(':') ? QUrl("qrc" + path) : QUrl::fromLocalFile(path);
        QQmlComponent component(&engine);
        if (sourceBytes) {
            component.setData(*sourceBytes, url);
        } else {
            component.loadUrl(url, QQmlComponent::PreferSynchronous);
        }
        std::unique_ptr<QObject> object(
            component.status() == QQmlComponent::Ready ? component.create() : nullptr);
        auto *item = qobject_cast<QQuickItem *>(object.get());
        if (!item || component.isError()) {
            *error = component.errorString();
            if (error->isEmpty()) {
                *error = QObject::tr("Effect root must be an Item; asynchronous imports are not ready.");
            }
            return false;
        }
        root.reset(item);
        object.release();
        root->setSize(QSizeF(EffectRenderer::Width, EffectRenderer::Height));
        const QVariantMap inputs{{"time", 0.0}, {"accent", QColor(palette.value("accent").toString())},
                                 {"background", QColor(palette.value("background").toString())},
                                 {"foreground", QColor(palette.value("foreground").toString())},
                                 {"palette", QVariantList{}}, {"audioLevel", 0.0}, {"audioBass", 0.0},
                                 {"audioMid", 0.0}, {"audioTreble", 0.0},
                                 {"audioSpectrum", QVariantList{}}, {"screen", QVariant{}}};
        for (const auto &key : {"audioLevel", "audioBass", "audioMid", "audioTreble", "audioSpectrum"}) {
            const int index = root->metaObject()->indexOfProperty(key);
            if (index < 0) {
                continue;
            }
            const auto property = root->metaObject()->property(index);
            const int type = property.metaType().id();
            if (!property.isWritable() || (QString(key) == "audioSpectrum"
                ? type != QMetaType::QVariant : type != QMetaType::Double)) {
                *error = QObject::tr("Invalid audio host input: %1").arg(key);
                return false;
            }
            audioInputs.append(key);
        }
        const int screenIndex = root->metaObject()->indexOfProperty("screen");
        if (screenIndex >= 0) {
            const auto property = root->metaObject()->property(screenIndex);
            if (!property.isWritable() || property.metaType().id() != QMetaType::QVariant) {
                *error = QObject::tr("Invalid screen host input: %1").arg("screen");
                return false;
            }
            screenInput = true;
            QQmlProperty(root.get(), "screen", &engine).write(QVariant::fromValue(QImage{}));
        }
        applyAudio({});
        applyTheme(palette);
        const int nameIndex = root->metaObject()->indexOfProperty("name");
        const int parametersIndex = root->metaObject()->indexOfProperty("parameters");
        if (nameIndex < 0 || root->metaObject()->property(nameIndex).isWritable()
            || root->metaObject()->property(nameIndex).metaType().id() != QMetaType::QString
            || (parametersIndex >= 0 && root->metaObject()->property(parametersIndex).isWritable())
            || root->property("name").toString().isEmpty()) {
            *error = QObject::tr("Effect requires a readonly string name and readonly parameters metadata.");
            return false;
        }
        const auto raw = root->property("parameters");
        QJSValue array = raw.value<QJSValue>();
        QSet<QString> seen;
        if (raw.isValid() && (!array.isArray() || array.property("length").toUInt() > 256)) {
            *error = QObject::tr("Parameters must be an array of at most 256 specs.");
            return false;
        }
        for (uint i = 0; i < array.property("length").toUInt(); ++i) {
            const auto entry = array.property(i);
            const auto spec = entry.toVariant().toMap();
            const auto key = spec.value("property").toString();
            const int index = root->metaObject()->indexOfProperty(key.toUtf8());
            if (!Parameters::spec(entry, &engine, true) || seen.contains(key) || index < 0
                || !root->metaObject()->property(index).isWritable()
                || inputs.contains(key) || key == "name" || key == "parameters") {
                *error = QObject::tr("Invalid or duplicate parameter: %1").arg(key);
                return false;
            }
            seen.insert(key);
            specs.append(spec);
        }
        if (!filterValues) {
            for (auto it = values.begin(); it != values.end(); ++it) {
                if (!seen.contains(it.key())) {
                    *error = QObject::tr("Unknown parameter: %1").arg(it.key());
                    return false;
                }
            }
        }
        for (const auto &spec : specs) {
            const auto key = spec.value("property").toString();
            QVariant value = spec.value("default");
            if (values.contains(key)) {
                const QVariant candidate = values.value(key).toVariant();
                if (Parameters::effectValue(spec, candidate)) {
                    value = candidate;
                } else if (!filterValues) {
                    *error = QObject::tr("Invalid parameter value: %1").arg(key);
                    return false;
                }
            }
            if (!Parameters::effectValue(spec, value)) {
                *error = QObject::tr("Invalid parameter value: %1").arg(key);
                return false;
            }
            if (spec.value("type") == "color" && Parameters::themeKey(value)) {
                links.insert(key, value.toString());
                value = palette.value(value.toString()).toString();
            }
            // Remove QML default bindings so an explicit value cannot be overwritten by a theme input.
            if (!QQmlProperty(root.get(), key, &engine).write(value)) {
                *error = QObject::tr("Invalid parameter value: %1").arg(key);
                return false;
            }
        }
        if (engine.isInterrupted()) {
            *error = QObject::tr("Effect JavaScript exceeded its 1000 ms budget.");
            return false;
        }
        if (!warnings.isEmpty()) {
            *error = warnings.join('\n');
            return false;
        }
        return true;
    }
};
}

struct EffectRenderer::Private
{
    QJsonObject palette = Theme::readPalette({});
    QJsonArray entries;
    QString backend;
    QString id;
    QImage lastFrame;
    QMap<QString, QString> files;
    QSet<QString> userFiles;
    QString userDirectory;
    QStringList bundledDirectories;
    bool activeIsUser = false;
    QOffscreenSurface surface;
    QOpenGLContext context;
    std::unique_ptr<QRhi> rhi;
    std::unique_ptr<QOpenGLFramebufferObject> fbo;
    std::unique_ptr<QQuickRenderControl> control;
    std::unique_ptr<QQuickWindow> window;
    std::unique_ptr<Effect> active;
    QImage image{Width, Height, QImage::Format_ARGB32_Premultiplied};
};

EffectRenderer::EffectRenderer() : d(std::make_unique<Private>())
{
    static const int screenViewType = qmlRegisterType<ScreenView>("Omaneon.Effects", 1, 0, "ScreenView");
    Q_UNUSED(screenViewType);
}

EffectRenderer::~EffectRenderer()
{
    d->active.reset();
    if (d->backend == "opengl") {
        d->context.makeCurrent(&d->surface);
    }
    if (d->control) {
        d->control->invalidate();
    }
    d->window.reset();
    d->control.reset();
    d->fbo.reset();
}

QString EffectRenderer::chooseBackend(const QString &forced, bool headless,
                                      const std::function<bool()> &probe, QString *error)
{
    if (forced == "software" || (forced.isEmpty() && headless)) {
        return "software";
    }
    if (!forced.isEmpty() && forced != "opengl") {
        *error = QObject::tr("OMANEON_RENDER_BACKEND must be software or opengl.");
        return {};
    }
    if (probe()) {
        return "opengl";
    }
    if (forced == "opengl") {
        *error = QObject::tr("Cannot initialize offscreen OpenGL.");
        return {};
    }
    qWarning().noquote() << QObject::tr("OpenGL unavailable; using software rendering.");
    return "software";
}

bool EffectRenderer::initialize(QString *error)
{
    if (d->window) {
        return true;
    }
    d->backend = chooseBackend(qEnvironmentVariable("OMANEON_RENDER_BACKEND"),
        QGuiApplication::platformName() == "offscreen", [this] {
            // A missing session socket can silently choose xcb; do not commit Qt Quick to that fallback.
            const auto wayland = qEnvironmentVariable("WAYLAND_DISPLAY");
            const auto socket = QDir::isAbsolutePath(wayland) ? wayland
                : qEnvironmentVariable("XDG_RUNTIME_DIR") + '/' + wayland;
            if (QGuiApplication::platformName() == "xcb" && !wayland.isEmpty()
                && !QFileInfo::exists(socket)) {
                return false;
            }
            if (!d->context.create()) {
                return false;
            }
            d->surface.setFormat(d->context.format());
            d->surface.create();
            if (!d->surface.isValid() || !d->context.makeCurrent(&d->surface)) {
                return false;
            }
            // Import and retain the probed RHI; Qt Quick must not create a different context later.
            QRhiGles2InitParams params;
            params.fallbackSurface = &d->surface;
            QRhiGles2NativeHandles handles;
            handles.context = &d->context;
            d->rhi.reset(QRhi::create(QRhi::OpenGLES2, &params, {}, &handles));
            if (!d->rhi) {
                return false;
            }
            QRhiCommandBuffer *buffer = nullptr;
            if (d->rhi->beginOffscreenFrame(&buffer) != QRhi::FrameOpSuccess) {
                return false;
            }
            if (d->rhi->endOffscreenFrame() != QRhi::FrameOpSuccess) {
                return false;
            }
            d->fbo = std::make_unique<QOpenGLFramebufferObject>(QSize(Width, Height),
                QOpenGLFramebufferObject::CombinedDepthStencil);
            return d->fbo->isValid();
        }, error);
    if (d->backend.isEmpty()) {
        return false;
    }
    const bool gpu = d->backend == "opengl";
    // Qt Quick fixes its scenegraph adaptation process-wide after the first window.
    static QString selectedBackend;
    if (selectedBackend.isEmpty()) {
        QQuickWindow::setGraphicsApi(gpu ? QSGRendererInterface::OpenGL : QSGRendererInterface::Software);
        selectedBackend = d->backend;
    } else if (selectedBackend != d->backend) {
        *error = QObject::tr("Cannot change the Qt Quick backend within one process.");
        return false;
    }
    d->control = std::make_unique<QQuickRenderControl>();
    d->window = std::make_unique<QQuickWindow>(d->control.get());
    d->window->setGeometry(0, 0, Width, Height);
    d->window->setColor(Qt::black);
    if (gpu) {
        d->window->setGraphicsDevice(QQuickGraphicsDevice::fromRhi(d->rhi.get()));
        d->context.makeCurrent(&d->surface);
        if (!d->control->initialize()) {
            *error = QObject::tr("QQuickRenderControl OpenGL initialization failed "
                                 "(requested API %1, actual %2).")
                .arg(int(QQuickWindow::graphicsApi())).arg(int(d->window->rendererInterface()->graphicsApi()));
            return false;
        }
        d->window->setRenderTarget(QQuickRenderTarget::fromOpenGLTexture(d->fbo->texture(),
                                                                       QSize(Width, Height)));
    } else {
        d->window->setRenderTarget(QQuickRenderTarget::fromPaintDevice(&d->image));
    }
    return true;
}

QStringList EffectRenderer::effectPaths()
{
    if (qEnvironmentVariableIsSet("OMANEON_EFFECT_PATH")) {
        QStringList paths;
        for (const auto &entry : qEnvironmentVariable("OMANEON_EFFECT_PATH").split(':', Qt::SkipEmptyParts)) {
            paths.append(QDir::cleanPath(entry));
        }
        return paths;
    }
    const QString config = HostConfig::directory();
    if (config.isEmpty()) {
        return {QStringLiteral("/usr/share/omaneon/effects")};
    }
    return {QDir::cleanPath(config + QStringLiteral("/effects")),
            QStringLiteral("/usr/share/omaneon/effects")};
}

QString EffectRenderer::userEffectPath()
{
    if (qEnvironmentVariableIsSet("OMANEON_EFFECT_PATH")) {
        const auto paths = effectPaths();
        return paths.isEmpty() ? QString() : paths.first();
    }
    const QString config = HostConfig::directory();
    return config.isEmpty() ? QString() : QDir::cleanPath(config + QStringLiteral("/effects"));
}

namespace {
QJsonArray specsToJson(const QList<QVariantMap> &specs)
{
    QVariantList list;
    for (const auto &spec : specs) {
        list.append(spec);
    }
    return QJsonArray::fromVariantList(list);
}

QJsonObject makeCatalogEntry(const QString &id, const QString &path, const QString &error,
                             const Effect &candidate, bool user)
{
    QJsonObject entry{{"id", id}, {"path", path}, {"error", error},
                      {"name", id}, {"description", ""}, {"parameters", QJsonArray{}},
                      {"user", user}};
    if (error.isEmpty()) {
        entry.insert("name", candidate.root->property("name").toString());
        entry.insert("description", candidate.root->property("description").toString());
        entry.insert("parameters", specsToJson(candidate.specs));
    }
    return entry;
}

void insertCatalogEntry(QJsonArray *entries, const QJsonObject &entry)
{
    const bool user = entry.value("user").toBool();
    const QString id = entry.value("id").toString();
    qsizetype pos = entries->size();
    for (qsizetype i = 0; i < entries->size(); ++i) {
        const auto existing = entries->at(i).toObject();
        const bool existingUser = existing.value("user").toBool();
        if (user && !existingUser) {
            pos = i;
            break;
        }
        if (user == existingUser && existing.value("id").toString() > id) {
            pos = i;
            break;
        }
    }
    entries->insert(pos, entry);
}
}

QJsonArray EffectRenderer::discover(const QStringList &paths, const QString &userDirectory)
{
    d->files.clear();
    d->userFiles.clear();
    const QString cleanUser = userDirectory.isEmpty() ? QString() : QDir::cleanPath(userDirectory);
    d->userDirectory = cleanUser;
    d->bundledDirectories.clear();
    QJsonArray entries;
    for (qsizetype i = 0; i < paths.size(); ++i) {
        const QString directory = paths[i].isEmpty() ? QString() : QDir::cleanPath(paths[i]);
        if (directory.isEmpty()) {
            continue;
        }
        const bool isUser = i == 0 && !cleanUser.isEmpty() && directory == cleanUser;
        if (!isUser && (cleanUser.isEmpty() || directory != cleanUser)) {
            d->bundledDirectories.append(directory);
        }
        for (const auto &file : QDir(directory).entryInfoList({"*.qml"}, QDir::Files, QDir::Name)) {
            const auto id = file.completeBaseName();
            if (d->files.contains(id)) {
                continue;
            }
            Effect candidate;
            QString error;
            candidate.create(file.absoluteFilePath(), {}, d->palette, &error);
            if (error.isEmpty()) {
                d->files.insert(id, file.absoluteFilePath());
                if (isUser) {
                    d->userFiles.insert(id);
                }
            }
            entries.append(makeCatalogEntry(id, file.absoluteFilePath(), error, candidate, isUser));
        }
    }
    d->entries = entries;
    return catalog();
}

bool EffectRenderer::load(const QString &id, const QJsonObject &parameters, QString *error)
{
    if (!d->files.contains(id)) {
        *error = QObject::tr("Unknown effect: %1").arg(id);
        return false;
    }
    auto candidate = std::make_unique<Effect>();
    if (!candidate->create(d->files.value(id), parameters, d->palette, error)) {
        return false;
    }
    candidate->root->setParentItem(d->window->contentItem());
    d->active = std::move(candidate);
    d->id = id;
    d->activeIsUser = d->userFiles.contains(id);
    return true;
}

bool EffectRenderer::loadFallback(QString *error, const QString &bundledPath)
{
    // Emergency startup must bypass user overrides and remembered invalid parameters.
    const auto previous = d->files.value("solid");
    const bool previousUser = d->userFiles.contains("solid");
    d->files.insert("solid", bundledPath);
    d->userFiles.remove("solid");
    if (load("solid", {}, error)) {
        return true;
    }
    d->files.insert("solid", ":/fallback-solid.qml");
    if (load("solid", {}, error)) {
        return true;
    }
    d->files.insert("solid", previous);
    if (previousUser) {
        d->userFiles.insert("solid");
    }
    return false;
}

QString EffectRenderer::userDirectory() const { return d->userDirectory; }
bool EffectRenderer::activeIsUser() const { return d->activeIsUser; }
QString EffectRenderer::filePath(const QString &id) const { return d->files.value(id); }

QString EffectRenderer::exportPath(const QString &id) const
{
    const QString healthy = d->files.value(id);
    if (!healthy.isEmpty()) {
        return healthy;
    }
    for (const auto &value : d->entries) {
        const auto entry = value.toObject();
        if (entry.value("id").toString() == id) {
            return entry.value("path").toString();
        }
    }
    return {};
}

bool EffectRenderer::isBundled(const QString &id) const
{
    if (id.isEmpty() || id.contains('/') || id.contains(QChar('\0'))) {
        return false;
    }
    const QString fileName = id + QStringLiteral(".qml");
    for (const auto &directory : d->bundledDirectories) {
        const QFileInfo info(QDir(directory).filePath(fileName));
        if (info.isFile() || info.isSymLink()) {
            return true;
        }
    }
    return false;
}

QJsonObject EffectRenderer::filterRemembered(const QString &id, const QJsonObject &remembered) const
{
    QJsonObject filtered;
    for (const auto &value : d->entries) {
        const auto entry = value.toObject();
        if (entry.value("id").toString() != id || !entry.value("error").toString().isEmpty()) {
            continue;
        }
        for (const auto &specValue : entry.value("parameters").toArray()) {
            const auto spec = specValue.toObject();
            const QString key = spec.value("property").toString();
            if (remembered.contains(key)
                && Parameters::effectValue(spec.toVariantMap(), remembered.value(key).toVariant())) {
                filtered.insert(key, remembered.value(key));
            }
        }
        break;
    }
    return filtered;
}

bool EffectRenderer::importEffect(const QString &id, const QByteArray &bytes, bool replace,
                                  const QJsonObject &remembered, QJsonObject *entry,
                                  bool *reloadedActive, QString *code, QString *error)
{
    *reloadedActive = false;
    if (!EffectFiles::validImportId(id)) {
        *code = QStringLiteral("invalid_params");
        if (id.size() > EffectFiles::MaxIdLength) {
            *error = QObject::tr("Effect ID is too long (at most %1 characters).").arg(EffectFiles::MaxIdLength);
        } else {
            *error = QObject::tr("Invalid effect ID: %1. Use ASCII letters, digits, '-' and '_', starting with a letter or digit.").arg(id);
        }
        return false;
    }
    if (!EffectFiles::validateSourceBytes(bytes, error)) {
        *code = QStringLiteral("invalid_params");
        return false;
    }
    if (d->userDirectory.isEmpty() || d->userDirectory.startsWith(':')) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("No user effects directory is configured.");
        return false;
    }
    if (isBundled(id)) {
        *code = QStringLiteral("effect_bundled");
        *error = QObject::tr("Cannot shadow bundled effect '%1'. Use --as to import it under another ID.").arg(id);
        return false;
    }
    if (!EffectFiles::checkUserEffectWritable(d->userDirectory, id, replace, code, error)) {
        return false;
    }

    const QString targetPath = QFileInfo(QDir(d->userDirectory).filePath(id + QStringLiteral(".qml")))
                                   .absoluteFilePath();
    auto validated = std::make_unique<Effect>();
    QString validationError;
    if (!validated->create(targetPath, {}, d->palette, &validationError, &bytes, false)) {
        *code = QStringLiteral("invalid_effect");
        *error = validationError;
        return false;
    }
    const QJsonObject catalogEntry = makeCatalogEntry(id, targetPath, {}, *validated, true);

    const bool active = d->id == id && d->active;
    if (!remembered.isEmpty()) {
        // Validate with kept remembered values before writing to disk for both active reloads
        // and inactive replacements so a later selection cannot fail on saved values.
        auto candidate = std::make_unique<Effect>();
        if (!candidate->create(targetPath, remembered, d->palette, &validationError, &bytes, true)) {
            *code = QStringLiteral("invalid_effect");
            *error = active
                ? validationError
                : QObject::tr("Effect fails with saved parameter values: %1").arg(validationError);
            return false;
        }
        if (active) {
            validated = std::move(candidate);
        }
    }

    if (!EffectFiles::writeUserEffect(d->userDirectory, id, bytes, replace, code, error)) {
        return false;
    }

    for (qsizetype i = d->entries.size() - 1; i >= 0; --i) {
        const auto existing = d->entries.at(i).toObject();
        if (existing.value("id").toString() == id && existing.value("user").toBool()) {
            d->entries.removeAt(i);
        }
    }
    insertCatalogEntry(&d->entries, catalogEntry);
    d->files.insert(id, targetPath);
    d->userFiles.insert(id);

    if (active) {
        validated->root->setParentItem(d->window->contentItem());
        d->active = std::move(validated);
        d->activeIsUser = true;
        *reloadedActive = true;
    }
    if (entry) {
        QJsonObject resolvedRemembered;
        if (!remembered.isEmpty()) {
            resolvedRemembered.insert(id, filterRemembered(id, remembered));
        }
        for (const auto &item : catalog(resolvedRemembered)) {
            const auto obj = item.toObject();
            if (obj.value("id").toString() == id && obj.value("user").toBool()) {
                *entry = obj;
                break;
            }
        }
    }
    return true;
}

bool EffectRenderer::deleteEffect(const QString &id, bool *revealedBundled, QString *code, QString *error)
{
    *revealedBundled = false;
    if (!EffectFiles::validDeleteId(id)) {
        *code = QStringLiteral("invalid_params");
        *error = QObject::tr("Invalid effect ID: %1").arg(id);
        return false;
    }
    if (d->userDirectory.isEmpty() || d->userDirectory.startsWith(':')) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("No user effects directory is configured.");
        return false;
    }
    bool notFound = false;
    if (!EffectFiles::checkUserEffectDeletable(d->userDirectory, id, &notFound, code, error)) {
        if (notFound) {
            if (isBundled(id)) {
                *code = QStringLiteral("effect_bundled");
                *error = QObject::tr("Bundled effects cannot be deleted.");
            } else {
                *code = QStringLiteral("effect_not_found");
                *error = QObject::tr("Unknown effect: %1").arg(id);
            }
        }
        return false;
    }
    if (d->id == id && d->activeIsUser) {
        *code = QStringLiteral("effect_active");
        *error = QObject::tr("Cannot delete the active effect; select another effect first.");
        return false;
    }
    if (!EffectFiles::deleteUserEffect(d->userDirectory, id, &notFound, code, error)) {
        if (notFound) {
            if (isBundled(id)) {
                *code = QStringLiteral("effect_bundled");
                *error = QObject::tr("Bundled effects cannot be deleted.");
            } else {
                *code = QStringLiteral("effect_not_found");
                *error = QObject::tr("Unknown effect: %1").arg(id);
            }
        }
        return false;
    }

    for (qsizetype i = d->entries.size() - 1; i >= 0; --i) {
        const auto existing = d->entries.at(i).toObject();
        if (existing.value("id").toString() == id && existing.value("user").toBool()) {
            d->entries.removeAt(i);
        }
    }
    const bool wasWinningUser = d->userFiles.remove(id);
    if (wasWinningUser) {
        d->files.remove(id);
        const QString fileName = id + QStringLiteral(".qml");
        for (const auto &directory : d->bundledDirectories) {
            const QFileInfo file(QDir(directory).filePath(fileName));
            if (!file.isFile()) {
                continue;
            }
            if (d->files.contains(id)) {
                break;
            }
            Effect candidate;
            QString bundledError;
            candidate.create(file.absoluteFilePath(), {}, d->palette, &bundledError);
            if (bundledError.isEmpty()) {
                d->files.insert(id, file.absoluteFilePath());
                *revealedBundled = true;
            }
            insertCatalogEntry(&d->entries,
                               makeCatalogEntry(id, file.absoluteFilePath(), bundledError,
                                                candidate, false));
        }
    }
    return true;
}

bool EffectRenderer::animated() const
{
    return usesAudio() || usesScreen() || (d->active && d->active->root->metaObject()->indexOfProperty("time") >= 0);
}

bool EffectRenderer::usesAudio() const
{
    return d->active && !d->active->audioInputs.isEmpty();
}

bool EffectRenderer::usesScreen() const
{
    return d->active && d->active->screenInput;
}

void EffectRenderer::clearScreen()
{
    if (usesScreen() && !d->active->engine.isInterrupted()) {
        Budget::Guard guard(d->active->budget);
        d->active->applyScreen({});
    }
}

QImage EffectRenderer::render(double timeSeconds, const AudioValues &audio, const QImage &screen)
{
    if (!d->active) {
        return {};
    }
    if (d->active->engine.isInterrupted() || !d->active->warnings.isEmpty()) {
        return d->lastFrame;
    }
    Budget::Guard guard(d->active->budget);
    d->active->applyAudio(audio);
    d->active->applyScreen(screen);
    if (d->active->root->metaObject()->indexOfProperty("time") >= 0) {
        d->active->root->setProperty("time", timeSeconds);
    }
    const bool gpu = d->backend == "opengl";
    if (gpu) {
        d->context.makeCurrent(&d->surface);
    }
    d->control->polishItems();
    if (gpu) {
        d->control->beginFrame();
    }
    d->control->sync();
    d->control->render();
    if (gpu) {
        d->control->endFrame();
        d->context.makeCurrent(&d->surface);
        d->image = d->fbo->toImage();
    }
    if (d->active->engine.isInterrupted() || !d->active->warnings.isEmpty()) {
        qWarning().noquote() << QObject::tr("Effect evaluation failed: %1")
            .arg(d->active->engine.isInterrupted() ? QObject::tr("JavaScript time budget exceeded")
                                                 : d->active->warnings.join('\n'));
        return d->lastFrame;
    }
    d->lastFrame = d->image.convertToFormat(QImage::Format_RGB32);
    return d->lastFrame;
}

QString EffectRenderer::backend() const { return d->backend; }
QString EffectRenderer::id() const { return d->id; }

QJsonObject EffectRenderer::state() const
{
    QJsonArray parameters;
    if (d->active) {
        for (const auto &spec : d->active->specs) {
            auto entry = QJsonObject::fromVariantMap(spec);
            QVariant value = d->active->root->property(spec.value("property").toString().toUtf8());
            if (value.canConvert<QColor>() && spec.value("type") == "color") {
                value = value.value<QColor>().name();
            }
            const auto key = spec.value("property").toString();
            if (d->active->links.contains(key)) {
                entry.insert("linked", d->active->links.value(key));
            }
            entry.insert("value", QJsonValue::fromVariant(value));
            parameters.append(entry);
        }
    }
    return {{"id", d->id}, {"parameters", parameters}};
}

void EffectRenderer::setTheme(const QJsonObject &palette)
{
    d->palette = palette;
    if (d->active) {
        Budget::Guard guard(d->active->budget);
        d->active->applyTheme(palette);
    }
}

QJsonArray EffectRenderer::catalog(const QJsonObject &remembered) const
{
    auto entries = d->entries;
    for (qsizetype i = 0; i < entries.size(); ++i) {
        auto entry = entries[i].toObject();
        if (entry.value("id").toString() == d->id && entry.value("error").toString().isEmpty()) {
            entry.insert("parameters", state().value("parameters"));
        } else {
            auto specs = entry.value("parameters").toArray();
            for (qsizetype j = 0; j < specs.size(); ++j) {
                auto spec = specs[j].toObject();
                const auto values = remembered.value(entry.value("id").toString()).toObject();
                const auto key = spec.value("property").toString();
                const auto value = values.contains(key) ? values.value(key) : spec.value("default");
                if (spec.value("type") == "color" && Parameters::themeKey(value.toVariant())) {
                    spec.insert("linked", value);
                    spec.insert("value", d->palette.value(value.toString()));
                } else {
                    spec.insert("value", value);
                }
                specs[j] = spec;
            }
            entry.insert("parameters", specs);
        }
        entries[i] = entry;
    }
    return entries;
}
