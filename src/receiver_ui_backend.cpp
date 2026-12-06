#include <memory>
#include "receiver_ui_backend.h"
#include "station_identity.h"  // #13 verify announce signatures (secp256k1)
#include "station_crypto.h"    // #69 private streams: hash(Title+Pass) topic + decrypt with Pass
#include "logos_sdk.h"        // generated: modules().delivery_module (Qt-typed) — #20 universal
#include "rln_status.h"       // RLN badge: rows per registry + the header badge
#include "logos_types.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPair>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <QCoreApplication>
#include <QStandardPaths>
#include <QTextStream>
#include <csignal>   // #52 kill()/SIGKILL to reap orphaned tor listeners by PID
#include <QTimer>
#include <QUrl>
#if defined(__APPLE__)
#include <mach-o/dyld.h>   // #78 _dyld_image_count/_dyld_get_image_name → module dir (no dladdr)
#include <cstring>         // std::strstr
#endif

namespace {
constexpr int    kTtlMs       = 45000;   // drop a station after 45s without a heartbeat (3 missed beats)
constexpr int    kPruneMs     = 5000;
constexpr int    kLocalCallMs   = 3000;  // #118 bound on one radio_module.getLocalAnnounce call
constexpr int    kLocalIdleTicks = 5;    // #118 after an unusable answer, skip this many prune ticks (~30 s)
constexpr int    kRlnRefreshMs   = 10000;      // RLN badge poll
constexpr int    kRlnMembershipMs = 95 * 1000; // rln-badge: rln_module answers get_membership_state within 90 s
constexpr int    kRlnDeliveryMs  = 15 * 1000;  // rln-badge: delivery_module's reads are local
constexpr qint64 kRlnStuckMs     = 120 * 1000; // rln-badge: a read with no reply by then is abandoned
constexpr int    kMaxPlayRetry = 2;      // auto-retries after ffplay self-exits before giving up (#12)
constexpr qint64 kStablePlayMs = 45000;  // played this long before exiting ⇒ was healthy → reset retry budget
constexpr int    kRetryBackoffMs = 1500; // brief backoff before a retry (let the reaped Tor's port free)
constexpr int    kNoAudioMs      = 35000; // #23 first stall window — long enough that a fresh cold Tor
                                          // (~25s bootstrap+connect, measured) isn't reaped before it lands.
constexpr int    kPatientMs      = 55000; // #23 per-reap patient window — a fresh Tor's rendezvous can take
                                          // anywhere from ~10s to >55s, so give each reaped Tor a full window.
constexpr int    kMaxReaps       = 3;     // #23 reap up to this many times before giving up — a LIVE station
                                          // connects within a retry or two; one window is too eager (false "unreachable").
const char* const kSettingsOrg = "logos";
const char* const kSettingsApp = "receiver_ui";
const char* const kDirTopic    = "/radio-basecamp/1/directory/json";

// File diagnostic — ui-host child stderr/qInfo is swallowed (#163), so write a timestamped trail to
// a file we can read out-of-band. TEMP instrumentation for the spinner/discovery investigation.
// #96 per-INSTANCE path. Every receiver on the box used to append to one /tmp/receiver-diag.log, so
// with a second Basecamp (or a test instance) running you cannot tell whose line is whose — during the
// #96 hunt three receivers interleaved into one file and made the trail unreadable. LOGOS_INSTANCE_ID
// is what namespaces an isolated instance, so scope the file by it; the plain path stays the default
// so existing docs/greps keep working for a single install.
static QString diagPath() {
    static const QString p = [] {
        const QByteArray id = qgetenv("LOGOS_INSTANCE_ID");
        return id.isEmpty() ? QStringLiteral("/tmp/receiver-diag.log")
                            : QStringLiteral("/tmp/receiver-diag-%1.log").arg(QString::fromUtf8(id));
    }();
    return p;
}

void diag(const QString& m) {
    QFile f(diagPath());
    if (f.open(QIODevice::Append | QIODevice::WriteOnly)) {
        f.write((QDateTime::currentDateTime().toString("HH:mm:ss.zzz") + "  " + m + "\n").toUtf8());
        f.close();
    }
}

bool isOnionUrl(const QString& url) { return QUrl(url).host().endsWith(QLatin1String(".onion")); }

QString randomHex(int bytes) {
    QString s;
    for (int i = 0; i < bytes; ++i) s += QString("%1").arg(QRandomGenerator::global()->bounded(256), 2, 16, QChar('0'));
    return s;
}

// #75 Find this module's install dir (…/plugins/receiver_ui) so we can prefer the self-contained
// binaries bundled under <moduleDir>/bin/ (ffplay/tor/privoxy) over anything the user installed.
// NB: deliberately NOT dladdr — that pulls dladdr@GLIBC_2.34, which the AppImage's older bundled
// glibc can't resolve, so the plugin would fail to dlopen (sidebar spinner). We read the already-
// mapped plugin's path out of /proc/self/maps (Linux: only fopen/fgets, ancient symbols) or the
// dyld image list (macOS) — both self-contained, both cheap, both run at construction.
QString findModuleDir() {
#if defined(__linux__)
    QFile f(QStringLiteral("/proc/self/maps"));
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        // NB: /proc/self/maps is a virtual file that reports size 0 → QFile::atEnd() is true immediately,
        // so a `while (!f.atEnd())` loop never runs. Read via readLine() until it returns empty (real EOF).
        QByteArray line;
        while (!(line = f.readLine()).isEmpty()) {
            if (line.contains("receiver_ui_plugin.so") || line.contains("receiver_ui_replica_factory.so")) {
                const int slash = line.indexOf('/');
                if (slash >= 0)
                    return QFileInfo(QString::fromUtf8(line.mid(slash)).trimmed()).absolutePath();
            }
        }
    }
#elif defined(__APPLE__)
    // macOS: walk the dyld image list for the loaded plugin dylib and take its dir. Not dladdr (same
    // GLIBC_2.34 caution as Linux) — _dyld_get_image_name is a plain libSystem call, always present.
    for (uint32_t i = 0, n = _dyld_image_count(); i < n; ++i) {
        const char* name = _dyld_get_image_name(i);
        if (name && (std::strstr(name, "receiver_ui_plugin") || std::strstr(name, "receiver_ui_replica_factory")))
            return QFileInfo(QString::fromUtf8(name)).absolutePath();
    }
#endif
    return QString();   // unknown module dir → resolveBin falls back to env/PATH (the deps-card path)
}

// Spawned system binaries (tor/ffplay/torsocks) must NOT inherit the AppImage's LD_LIBRARY_PATH/
// LD_PRELOAD or they load the wrong libevent/etc and die (skill: appimage-child-ld-library-path).
QProcessEnvironment cleanSpawnEnv() {
    QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
    e.remove(QStringLiteral("LD_LIBRARY_PATH"));
    e.remove(QStringLiteral("LD_PRELOAD"));
    return e;
}
}

ReceiverUiBackend::ReceiverUiBackend(QObject* parent)
    : ReceiverUiSimpleSource(parent)
{
    // cheap, no IPC — restore persisted settings + start the station-TTL prune loop. Delivery wiring
    // waits for modules() (onContextReady).
    m_moduleDir = findModuleDir();   // #75 locate <…>/plugins/receiver_ui so bundledBin() can prefer bin/*
    QSettings s{QLatin1String(kSettingsOrg), QLatin1String(kSettingsApp)};
    setListenBuffer(qBound(2, s.value(QStringLiteral("listenBuffer"), 20).toInt(), 60));  // #11 ceiling 60s
    setHideCache(s.value(QStringLiteral("hideCache"), false).toBool());
    loadPins();   // #14 restore pinned stations (persist across module reload)
    publishDeps();   // #55 preflight the playback helpers so the welcome card is correct on first paint

    m_pruneTimer = new QTimer(this);
    m_pruneTimer->setInterval(kPruneMs);
    QObject::connect(m_pruneTimer, &QTimer::timeout, this, &ReceiverUiBackend::pruneStations);
    m_pruneTimer->start();
}

ReceiverUiBackend::~ReceiverUiBackend()
{
    stopPlayback();
}

QString ReceiverUiBackend::checkDeps()
{
    publishDeps();
    return QString();   // "" = success — Re-check just refreshes the depsJson PROP the card binds to
}

// #75 A helper bundled next to the plugin at <moduleDir>/bin/<name> (self-contained, $ORIGIN-rpath'd).
// "" if we don't know the module dir (macOS pre-darwin-wiring) or the bundle isn't present.
QString ReceiverUiBackend::bundledBin(const QString& name) const
{
    if (m_moduleDir.isEmpty()) return QString();
    const QFileInfo fi(m_moduleDir + QStringLiteral("/bin/") + name);
    return (fi.exists() && fi.isExecutable()) ? fi.absoluteFilePath() : QString();
}

// #75 Resolve a runtime helper. Priority: explicit RECEIVER_*_BIN override (debugging/BYO) →
// the self-contained bundled binary (zero-install) → bare name on PATH (legacy: user-installed).
// Bundled binaries are $ORIGIN-rpath'd, so cleanSpawnEnv()'s dropped LD_LIBRARY_PATH doesn't hurt them.
QString ReceiverUiBackend::resolveBin(const QString& name, const char* envVar) const
{
    const QString env = qEnvironmentVariable(envVar);
    if (!env.isEmpty()) return env;
    const QString bundled = bundledBin(name);
    if (!bundled.isEmpty()) return bundled;
    return name;
}

// #55 Detect the external playback helpers on PATH and publish the JSON the first-launch card reads.
// tor + ffplay are needed on every OS; the SOCKS shim differs (torsocks on Linux, privoxy on macOS —
// torsocks' LD_PRELOAD shim is SIP-blocked on mac). Honors the RECEIVER_*_BIN overrides: an absolute
// override path counts as present iff it exists+executable, otherwise we search PATH (same resolution
// QProcess uses for a bare program name). We never auto-install (needs root / is distro-specific) — we
// only surface the exact command for the user to paste.
void ReceiverUiBackend::publishDeps()
{
    struct Req { const char* bin; const char* env; const char* pkg; };
#ifdef __APPLE__
    const QString os = QStringLiteral("macos");
    const QList<Req> reqs = {
        { "tor",     "RECEIVER_TOR_BIN",     "tor"     },
        { "ffplay",  "RECEIVER_FFPLAY_BIN",  "ffmpeg"  },
        { "privoxy", "RECEIVER_PRIVOXY_BIN", "privoxy" },
    };
#else
    const QString os = QStringLiteral("linux");
    const QList<Req> reqs = {
        { "tor",      "RECEIVER_TOR_BIN",      "tor"      },
        { "ffplay",   "RECEIVER_FFPLAY_BIN",   "ffmpeg"   },
        { "torsocks", "RECEIVER_TORSOCKS_BIN", "torsocks" },
    };
#endif

    // #57 Known install dirs to probe even when they're OFF the (minimal) GUI PATH — this is how we
    // distinguish "installed but invisible" (→ launchctl setenv) from "truly missing" (→ install it).
#ifdef __APPLE__
    const QStringList probeDirs = {
        QStringLiteral("/opt/homebrew/bin"), QStringLiteral("/opt/homebrew/sbin"),
        QStringLiteral("/usr/local/bin"),    QStringLiteral("/usr/local/sbin"),
        QDir::homePath() + QStringLiteral("/.nix-profile/bin"),
    };
#else
    const QStringList probeDirs = {
        QStringLiteral("/usr/bin"), QStringLiteral("/usr/local/bin"), QStringLiteral("/usr/local/sbin"),
        QDir::homePath() + QStringLiteral("/.nix-profile/bin"),
        QStringLiteral("/run/current-system/sw/bin"), QStringLiteral("/snap/bin"),
    };
#endif
    auto findInDirs = [&](const QString& name) -> QString {
        for (const QString& d : probeDirs) {
            const QFileInfo fi(d + QLatin1Char('/') + name);
            if (fi.exists() && fi.isExecutable()) return fi.absoluteFilePath();
        }
        return QString();
    };

    // #57 which package manager to recommend for the truly-missing helpers
    QString pkgMgr;
#ifdef __APPLE__
    if (QFileInfo::exists(QStringLiteral("/opt/homebrew/bin/brew"))
        || QFileInfo::exists(QStringLiteral("/usr/local/bin/brew")))               pkgMgr = QStringLiteral("brew");
    else if (QFileInfo::exists(QDir::homePath() + QStringLiteral("/.nix-profile"))
        || !QStandardPaths::findExecutable(QStringLiteral("nix")).isEmpty())        pkgMgr = QStringLiteral("nix");
    else                                                                           pkgMgr = QStringLiteral("none");
#else
    if (!QStandardPaths::findExecutable(QStringLiteral("apt")).isEmpty()
        || !QStandardPaths::findExecutable(QStringLiteral("apt-get")).isEmpty())    pkgMgr = QStringLiteral("apt");
    else if (!QStandardPaths::findExecutable(QStringLiteral("dnf")).isEmpty())      pkgMgr = QStringLiteral("dnf");
    else if (!QStandardPaths::findExecutable(QStringLiteral("pacman")).isEmpty())   pkgMgr = QStringLiteral("pacman");
    else                                                                           pkgMgr = QStringLiteral("apt");
#endif

    QJsonArray items;
    QStringList missingPkgs;
    QStringList setenvLines;
    bool ok = true, needsRelaunch = false;

    for (const Req& r : reqs) {
        const QString name = QString::fromLatin1(r.bin);
        const QString envOverride = qEnvironmentVariable(r.env);
        QString state, path;

        if (!envOverride.isEmpty() && QFileInfo(envOverride).isAbsolute()) {
            const QFileInfo fi(envOverride);                                        // explicit RECEIVER_*_BIN path
            if (fi.exists() && fi.isExecutable()) { state = QStringLiteral("present"); path = fi.absoluteFilePath(); }
            else                                    state = QStringLiteral("missing");   // override points at a dead path
        }
        if (state.isEmpty()) {
            const QString bundled = bundledBin(name);   // #75 self-contained helper shipped in the module
            if (!bundled.isEmpty()) { state = QStringLiteral("present"); path = bundled; }
        }
        // #75 torsocks ships as an LD_PRELOAD .so (no wrapper) — count the bundled libtorsocks.so as present
        if (state.isEmpty() && name == QLatin1String("torsocks") && !m_moduleDir.isEmpty()) {
            const QString ts = m_moduleDir + QStringLiteral("/bin/libtorsocks.so");
            if (QFileInfo::exists(ts)) { state = QStringLiteral("present"); path = ts; }
        }
        if (state.isEmpty()) {
            const QString onPath = QStandardPaths::findExecutable(name);         // the (minimal) GUI PATH
            if (!onPath.isEmpty()) { state = QStringLiteral("present"); path = onPath; }
            else {
                const QString off = findInDirs(name);                           // probe known dirs off-PATH
                if (!off.isEmpty()) { state = QStringLiteral("found_offpath"); path = off; }
                else                  state = QStringLiteral("missing");
            }
        }

        QJsonObject o;
        o.insert(QStringLiteral("name"),  name);
        o.insert(QStringLiteral("state"), state);
        if (!path.isEmpty()) o.insert(QStringLiteral("path"), path);

        if (state == QLatin1String("found_offpath")) {
#ifdef __APPLE__
            const QString cmd = QStringLiteral("launchctl setenv %1 %2").arg(QString::fromLatin1(r.env), path);
#else
            const QString cmd = QStringLiteral("export %1=%2").arg(QString::fromLatin1(r.env), path);
#endif
            o.insert(QStringLiteral("setenvCmd"), cmd);
            setenvLines << cmd;
            needsRelaunch = true; ok = false;
        } else if (state == QLatin1String("missing")) {
            const QString pkg = QString::fromLatin1(r.pkg);
            o.insert(QStringLiteral("pkg"), pkg);
            if (!missingPkgs.contains(pkg)) missingPkgs.append(pkg);
            ok = false;
        }
        items.append(o);
    }

    // #57 install command for the truly-missing helpers, tailored to the detected package manager
    QString installCmd;
    if (!missingPkgs.isEmpty()) {
        const QString pkgs = missingPkgs.join(QLatin1Char(' '));
        // #68 brew install must be non-interactive AND self-contained: HOMEBREW_NO_INSTALL_UPGRADE=1
        // skips the dependency-upgrade "[y/n]" confirm, HOMEBREW_NO_AUTO_UPDATE=1 the auto-update noise,
        // and "</dev/null" detaches stdin so no following pasted line (a launchctl setenv) is read as a
        // prompt answer. Keep this brew invocation byte-identical with Main.qml macFastPath + README.
        if (pkgMgr == QLatin1String("brew"))        installCmd = QStringLiteral("HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_INSTALL_UPGRADE=1 brew install ") + pkgs + QStringLiteral(" </dev/null");
        else if (pkgMgr == QLatin1String("nix")) {
            QStringList nixed; for (const QString& p : missingPkgs) nixed << (QStringLiteral("nixpkgs#") + p);
            installCmd = QStringLiteral("nix profile install ") + nixed.join(QLatin1Char(' '));
        }
        else if (pkgMgr == QLatin1String("none"))   installCmd = QStringLiteral("# install Homebrew from https://brew.sh, then:\nHOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_INSTALL_UPGRADE=1 brew install ") + pkgs + QStringLiteral(" </dev/null");
        else if (pkgMgr == QLatin1String("dnf"))    installCmd = QStringLiteral("sudo dnf install -y ") + pkgs;
        else if (pkgMgr == QLatin1String("pacman")) installCmd = QStringLiteral("sudo pacman -S --noconfirm ") + pkgs;
        else                                        installCmd = QStringLiteral("sudo apt install -y ") + pkgs;
    }

    QJsonObject rootObj;
    rootObj.insert(QStringLiteral("ok"),            ok);
    rootObj.insert(QStringLiteral("os"),            os);
    rootObj.insert(QStringLiteral("pkgMgr"),        pkgMgr);
    rootObj.insert(QStringLiteral("items"),         items);
    rootObj.insert(QStringLiteral("installCmd"),    installCmd);
    rootObj.insert(QStringLiteral("setenvBlock"),   setenvLines.join(QLatin1Char('\n')));
    rootObj.insert(QStringLiteral("needsRelaunch"), needsRelaunch);
    const QString json = QString::fromUtf8(QJsonDocument(rootObj).toJson(QJsonDocument::Compact));
    diag(QStringLiteral("publishDeps -> %1").arg(json));   // #55/#57 the payload the card renders
    setDepsJson(json);
}

void ReceiverUiBackend::onContextReady()
{
    // modules() is now live. Defer discovery ~2.5s (delivery_module just finished init). Do NOT subscribe
    // to events yet — event subscription must happen AFTER the blocking createNode() returns, else the
    // connectionStateChanged that delivery emits DURING createNode reenters this single ui-host thread
    // while it's blocked on createNode's reply → deadlock (sync-ipc-reentrancy). See wireDeliveryEvents().
    diag(QStringLiteral("onContextReady: modules() wired"));
    reapOrphans();   // #84/#51/#10/#2 clean up a prior crashed session's leaked tor listener + ffplay,
                     // BEFORE we spawn our own — frees stuck SOCKS ports so the first Play works.
    StationCrypto::init();   // #69 libsodium — init before any private-stream topic/key/decrypt op
    diag(QStringLiteral("private-stream crypto selftest: %1").arg(StationCrypto::selfTest() ? "OK" : "FAIL"));
    publishDeps();   // #55 re-publish now the QML replica is connected (constructor-time set can precede remoting)
    setPublicTopic(directoryTopic());   // #44 expose the public directory topic for the list filter
    QTimer::singleShot(2500, this, [this]{ diag(QStringLiteral("fire deferred startDiscovery")); startDiscovery(); });
    // RLN badge: first read once the node had time to come up, then every 10 s.
    m_rlnTimer = new QTimer(this);
    m_rlnTimer->setInterval(kRlnRefreshMs);
    QObject::connect(m_rlnTimer, &QTimer::timeout, this, &ReceiverUiBackend::refreshRln);
    m_rlnTimer->start();
}

void ReceiverUiBackend::wireDeliveryEvents()
{
    if (m_eventsWired) return;
    m_eventsWired = true;
    // messageReceived → announce ingest. connectionStateChanged → the status pill (d[0] =
    // "Connected"|"PartiallyConnected"|"Disconnected"). Typed modules().delivery_module.on(name, cb).
    modules().delivery_module.on("messageReceived", [this](const QVariantList& d) {
        // A received announce PROVES the node is connected + discovering. The connectionStateChanged
        // "Connected" event can fire during the fire-and-forget startup window BEFORE we subscribe (#20),
        // so it's missed and the pill sticks at "connecting" even while announces flow. Upgrade it here.
        if (connectionStatus() == QLatin1String("connecting") || connectionStatus() == QLatin1String("initializing"))
            setConnectionStatus(QStringLiteral("Connected"));
        diag(QStringLiteral("on messageReceived: d.size=%1").arg(d.size()));
        for (const QVariant& v : d) ingestAnnounce(v);
    });
    modules().delivery_module.on("connectionStateChanged", [this](const QVariantList& d) {
        if (!d.isEmpty()) {
            // #116 backstop for a lost subscribe reply (#20): the first time the node is Connected, renew every
            // topic we want. Subscribing again to a held topic is harmless.
            if (d[0].toString() == QLatin1String("Connected") && !m_resubscribedOnConnect) {
                m_resubscribedOnConnect = true;
                for (const QString& t : std::as_const(m_subscribed))
                    modules().delivery_module.subscribeAsync(t, [this, t](LogosResult r) {
                        diag(QStringLiteral("re-subscribe on Connected %1: ok=%2").arg(t).arg(r.success)); }, Timeout());
            }
            setConnectionStatus(d[0].toString());
            diag(QStringLiteral("on connectionStateChanged -> %1").arg(d[0].toString()));
        }
    });
    diag(QStringLiteral("wireDeliveryEvents: subscribed (post-createNode)"));
}

QString ReceiverUiBackend::startDiscovery()
{
    if (!isContextReady()) return QStringLiteral("context_not_ready");

    if (!nodeReady()) {
        // #90 preset logos.test + relay:true to interop with live radio-basecamp hosts. We used to
        // run logos.dev with six hardcoded bootstrap multiaddrs, because the deployed logos.dev
        // preset ships NO bootstrap nodes (observed bootstrapNodes=0 → currentPeerIds=[]). That
        // hardcoded list is exactly what rotted: the logos.dev fleet migrated Waku cluster 2 → 3
        // (logos-messaging/logos-delivery#4114) and nwaku drops every peer whose cluster differs
        // ("different clusterId reported: 2 vs 3"), so the node dialled fine and was disconnected
        // milliseconds later — a total, silent outage on every platform.
        //
        // We target the logos.test fleet — the network upstream actually guarantees ("logos.dev is
        // subtle to change at any moment" — logos-co/logos-delivery-module#84).
        //
        // #94 BUT DO NOT ask for it by preset name. v0.4.0 sent {"preset":"logos.test"} and was
        // dead on a stock install: the delivery_module the package manager resolves (v1.1.0) has
        // ONLY logos.dev compiled in, so createNode is rejected outright —
        //   CreateNodeRequest failed  err="Invalid --preset value passed: logos.test"
        // — and no node is ever built (silent: an amber pill that never resolves). Only a dev-era
        // v0.2.0 module knows the name, which is what v0.4.0 was mistakenly validated against.
        //
        // logos.test sits on cluster 2 — the SAME cluster the logos.dev preset selects — so naming
        // logos.dev and dialling the logos.test peers explicitly reaches the right fleet on EVERY
        // delivery_module, old or new, with no clusterId override. The entry list is the cost of
        // that portability; it is the current logos.test fleet, not the migrated logos.dev boxes.
        QJsonArray entry{
            QStringLiteral("/dns4/node-01.do-ams3.logos.test.status.im/tcp/30303/p2p/16Uiu2HAmQ9X2xDfPG3uL77V9piYDhjq14JhKCtcmNYsTMKNqrKCj"),
            QStringLiteral("/dns4/node-02.do-ams3.logos.test.status.im/tcp/30303/p2p/16Uiu2HAmB8NYprrfQrgWVzsJtYWkfjsXbmJEGNMG6othXsQ53BwG"),
            QStringLiteral("/dns4/node-01.gc-us-central1-a.logos.test.status.im/tcp/30303/p2p/16Uiu2HAmF8WtwGPmeGHgYAX2277jHgy5cW9F7zsB8EqUjBZQAZQ3"),
            QStringLiteral("/dns4/node-02.gc-us-central1-a.logos.test.status.im/tcp/30303/p2p/16Uiu2HAmUuXhUW9bdJpzN1kfDziFiUZo4bszTk66cvr7uuyCHXR7"),
            QStringLiteral("/dns4/node-01.ac-cn-hongkong-c.logos.test.status.im/tcp/30303/p2p/16Uiu2HAmL3oU95jh1BZHozn3uNhx8HEneirgr8M1jEAapzXGDqRF"),
            QStringLiteral("/dns4/node-02.ac-cn-hongkong-c.logos.test.status.im/tcp/30303/p2p/16Uiu2HAm28CoBZjpyxsanC8tQpbvZ7bZJnVYuB1EgFzb571qpWsV")
        };
        //
        // Pin clusterId=2 explicitly. delivery_module 0.3.0 (nwaku v0.39, the one Basecamp 0.3.x ships)
        // moved the logos.dev PRESET to cluster 3, so "logos.dev + logos.test peers" became a cluster
        // mismatch there (every peer dropped). Naming logos.dev keeps RLN off on every generation (the
        // 0.3.0 logos.test preset gates start on an RLN membership); the override sets the cluster.
        // Verified 2026-10-05 on delivery 0.2.3 (v0.38.1) and 0.3.0 (v0.39.0): cluster=2, live peer.
        // Ports OS-assigned (0) so we never collide with another node on the box (fixed 60000 did).
        QJsonObject cfg{
            {"logLevel", "INFO"},
            {"mode", "Core"},
            {"preset", "logos.dev"},   // RLN off everywhere; the cluster comes from clusterId below
            {"clusterId", 2},          // logos.test fleet — same network as Booth (booth-basecamp)
            {"tcpPort", 0},
            {"discv5UdpPort", 0},
            {"relay", true},
            {"entryNodes", entry}
        };
        const QString legacyCfgJson = QString::fromUtf8(QJsonDocument(cfg).toJson(QJsonDocument::Compact));

        // #105 Prefer the REAL logos.test preset (cluster 2, RLN on). A listener needs no membership
        // (logos-delivery-module#151): verified 2026-10-05 on delivery 0.3.0 that a logos.test node
        // starts and receives Booth's announces both WITH the RLN modules (rlnState Ready) and
        // WITHOUT them (rlnState reports the start failure, node runs anyway). The layered shape is
        // what 0.3.0 wants, and it survives the coming removal of "logos.dev + clusterId" (0.9.0 warns).
        // Older deliveries (0.2.x, vpavlin's 0.9.0 = 0.1.4 code) REJECT this shape cleanly —
        // createNode fails, no context is left behind — so we then fall back to legacyCfgJson.
        // #116 delivery 0.4 (Testnet v0.4): keep RLN ON. Receiving needs no membership (validation is off today,
        // and a listener never sends), and a node this Basecamp shares with Booth must carry RLN so Booth's
        // announces are proven (RLN is mandatory for senders). Live-checked 2026-12-04 on delivery 0.4.0:
        // this config → createNode ok, rlnState Ready, Connected, announces received.
        const QJsonObject testCfg{
            {"mode", "Core"},
            {"preset", "logos.test"},
            {"messagingOverrides", QJsonObject{{"tcp-port", 0}, {"discv5-udp-port", 0}}}
        };
        const QString testCfgJson = QString::fromUtf8(QJsonDocument(testCfg).toJson(QJsonDocument::Compact));

        // #20 FIX — FIRE-AND-FORGET async. Headless findings:
        //  - SYNC createNode() deadlocks: blocks the single ui-host thread; delivery's reply needs that
        //    (now-blocked) event loop → never returns.
        //  - ASYNC createNodeAsync's *reply callback* also doesn't get delivered here — BUT the async
        //    *send* IS processed server-side (delivery logs "context created successfully").
        // So don't rely on the reply/callback at all: fire createNode, then fire start after a short
        // delay (so the context exists — the reply that would sequence them isn't coming), then subscribe.
        // The node comes up from the sends; discovery rides delivery's event-PUSH (.on) path.
        // #105 Bring-up runs ONCE, after whichever createNode produced the context. The reply
        // callback is delivered on current hosts (seen on 0.3.0 and 0.9.0, up to ~13 s late), but #20
        // showed it can go missing, so a 20 s timer fires the legacy config anyway. That is harmless
        // when the logos.test node already exists: a second createNode is rejected ("context already
        // initialized") and the running node is untouched.
        auto brought = std::make_shared<bool>(false);
        auto bringUp = [this, brought](const QString& network) {
            if (*brought) return;
            *brought = true;
            QTimer::singleShot(3000, this, [this, network]{
                diag(QStringLiteral("fire startAsync + subscribe (%1)").arg(network));
                modules().delivery_module.startAsync(
                    [this](LogosResult r){ diag(QStringLiteral("startAsync cb: ok=%1").arg(r.success)); }, Timeout());
                log(QStringLiteral("delivery node up (%1)").arg(network));
                subscribeTopic(directoryTopic());
                setDiscovering(true);
                if (connectionStatus() == QLatin1String("initializing"))
                    setConnectionStatus(QStringLiteral("connecting"));
                log("discovering on " + directoryTopic());
                wireDeliveryEvents();
            });
        };
        auto fallBack = [this, legacyCfgJson, bringUp](const QString& why) {
            diag(QStringLiteral("logos.test preset not accepted (%1): legacy cluster-2 config").arg(why));
            modules().delivery_module.createNodeAsync(legacyCfgJson,
                [this, bringUp](LogosResult r){
                    diag(QStringLiteral("legacy createNode cb: ok=%1").arg(r.success));
                    bringUp(QStringLiteral("legacy logos.dev+clusterId 2"));
                }, Timeout());
        };
        diag(QStringLiteral("startDiscovery: createNodeAsync logos.test preset"));
        modules().delivery_module.createNodeAsync(testCfgJson,
            [this, bringUp, fallBack](LogosResult r){
                diag(QStringLiteral("logos.test createNode cb: ok=%1").arg(r.success));
                if (r.success) bringUp(QStringLiteral("logos.test preset"));
                else fallBack(QStringLiteral("createNode failed"));
            }, Timeout());
        setNodeReady(true);
        QTimer::singleShot(20000, this, [brought, fallBack, bringUp]{
            if (*brought) return;
            fallBack(QStringLiteral("no createNode reply in 20 s"));
            bringUp(QStringLiteral("legacy, reply-less host"));
        });
        return QString();   // node bring-up continues in bringUp()
    }

    // Already node-ready (re-entry, e.g. QML re-calls startDiscovery): just (re)subscribe + wire.
    subscribeTopic(directoryTopic());
    setDiscovering(true);
    wireDeliveryEvents();
    return QString();
}

QString ReceiverUiBackend::stopDiscovery()
{
    if (!isContextReady()) return QStringLiteral("context_not_ready");
    for (const QString& t : m_subscribed)
        modules().delivery_module.unsubscribeAsync(t, [](LogosResult){}, Timeout());  // async — sync would deadlock (#20)
    m_subscribed.clear();
    setDiscovering(false);
    log("discovery stopped");
    return QString();
}

QString ReceiverUiBackend::addTopic(QString topic)
{
    topic = topic.trimmed();
    if (topic.isEmpty()) return QStringLiteral("empty topic");
    if (!subscribeTopic(topic)) return QStringLiteral("subscribe failed");
    log("switched to topic " + topic);
    return QString();
}

// #69 A private stream: from the shared Title + Pass, derive the SAME topic the broadcaster derived
// (hash(Title+Pass)), subscribe to it, and remember the AEAD key + segment so ingestAnnounce can
// decrypt its (encrypted) announces. A listener needs BOTH Title and Pass; a relay node sees only a
// random-hash topic it can't identify or decode. Symmetric to booth#66 (see docs/private-stream-protocol.md).
QString ReceiverUiBackend::addPrivateStream(QString title, QString pass)
{
    title = title.trimmed();
    if (title.isEmpty() || pass.isEmpty()) return QStringLiteral("need both a station name and a passphrase");
    StationCrypto::init();
    const QString topic = StationCrypto::deriveTopic(title, pass);
    const QString seg   = StationCrypto::deriveTopicSegment(title, pass);
    const QByteArray key = StationCrypto::deriveKey(title, pass);
    if (key.size() != 32) return QStringLiteral("key derivation failed");
    if (!subscribeTopic(topic)) return QStringLiteral("subscribe failed");
    m_privStreams.insert(topic, PrivStream{ seg, key });   // remembered so the announce decrypts
    log("added private stream \"" + title + "\" (encrypted)");
    // #69 push the derived topic to the UI so it switches the directory view to the just-added stream
    // (else the discovered station is hidden by the public-directory filter). A QtRO slot's RETURN
    // value can't be read synchronously from QML — must be a signal.
    emit privateStreamAdded(topic);
    return QString();
}

bool ReceiverUiBackend::subscribeTopic(const QString& topic)
{
    if (!isContextReady()) return false;
    if (m_subscribed.contains(topic)) return true;
    // async — sync subscribe() would deadlock the ui-host event loop like createNode (#20)
    // #116 delivery 0.4 REFUSES a subscribe until the node has started ("node is not started") where older
    // versions queued it, and we subscribe right after startAsync. The result used to be ignored, so the
    // directory subscription silently failed and only Mix metadata arrived. Check it; retry until it holds.
    m_subscribed.insert(topic);
    modules().delivery_module.subscribeAsync(topic, [this, topic](LogosResult r) {
        if (r.success) { diag(QStringLiteral("subscribed %1").arg(topic)); return; }
        diag(QStringLiteral("subscribe %1 failed (node not started yet?) — retry in 3 s").arg(topic));
        m_subscribed.remove(topic);
        QTimer::singleShot(3000, this, [this, topic]{ subscribeTopic(topic); });
    }, Timeout());
    return true;
}

void ReceiverUiBackend::ingestAnnounce(const QVariant& payload)
{
    // Robust decode: radio hosts send the announce JSON; on receipt the payload is a base64 string
    // (radio's proven single decode). Fall back to raw UTF-8 / raw bytes so we parse regardless.
    QByteArray json;
    const QString asStr = payload.toString();
    if (!asStr.isEmpty()) {
        QByteArray b = QByteArray::fromBase64(asStr.toUtf8());
        if (!b.isEmpty() && b.trimmed().startsWith('{')) json = b;
        else if (asStr.trimmed().startsWith('{'))        json = asStr.toUtf8();
    }
    if (json.isEmpty()) {
        const QByteArray raw = payload.toByteArray();
        if (raw.trimmed().startsWith('{')) json = raw;
        else if (!raw.isEmpty()) {   // the raw bytes may themselves be the base64 text Booth sends
            const QByteArray b = QByteArray::fromBase64(raw.trimmed());
            if (b.trimmed().startsWith('{')) json = b;
        }
    }
    // #116 delivery 0.4 types the payload as bytes (std::vector<uint8_t>). Depending on the bridge it can
    // arrive as a list of numbers or as {"_bytes": base64}; turn either back into bytes and try again.
    if (json.isEmpty() && (payload.typeId() == QMetaType::QVariantList || payload.typeId() == QMetaType::QVariantMap)) {
        QByteArray bytes;
        if (payload.typeId() == QMetaType::QVariantList) {
            for (const QVariant& x : payload.toList()) {
                bool okNum = false; const int n = x.toInt(&okNum);
                if (!okNum || n < 0 || n > 255) { bytes.clear(); break; }
                bytes.append(char(n));
            }
        } else {
            bytes = QByteArray::fromBase64(payload.toMap().value(QStringLiteral("_bytes")).toString().toUtf8());
        }
        if (!bytes.isEmpty()) { ingestAnnounce(QVariant(bytes)); return; }
    }
    // #96 EVERY drop below is diag'd. A ui_qml module's qInfo/log() is NOT captured in the Basecamp
    // log (verified: zero "[*_ui]" lines for any module), so a silently-dropped announce is otherwise
    // invisible — "messages arrive, no station appears" with nothing anywhere to say why. diag() goes
    // to /tmp/receiver-diag.log, which is the only channel we can actually read back.
    // NOTE: the delivery event carries 4 entries and only one is the payload, so a couple of
    // "not_json" lines per announce are NORMAL — judge by whether an "ingest ok" follows.
    if (json.isEmpty()) { diag(QStringLiteral("ingest drop: not_json (len=%1)").arg(asStr.size())); return; }

    // #69 private streams: an encrypted announce arrives as a {pv,enc,n,ct} envelope. Try each private
    // stream's key (the AEAD tag identifies the right one, and fails closed for all others) — on success
    // continue with the decrypted plaintext announce. A relay with no matching key just can't read it.
    if (StationCrypto::isEnvelope(QString::fromUtf8(json))) {
        const QString env = QString::fromUtf8(json);
        QByteArray plain;
        bool decrypted = false;
        for (auto it = m_privStreams.constBegin(); it != m_privStreams.constEnd(); ++it) {
            if (StationCrypto::decryptAnnounce(it.value().key, env, it.value().seg, plain)) { decrypted = true; break; }
        }
        if (!decrypted) { diag(QStringLiteral("ingest drop: encrypted envelope, no matching key (%1 private streams known)").arg(m_privStreams.size())); return; }
        json = plain;
    }

    applyAnnounce(QJsonDocument::fromJson(json).object(), StationRegistry::Source::Network);
}

// Verify + list one decoded announce (network, or #118 this Basecamp's own Booth), then the side effects:
// pinned-station metadata, the activity log, Tor prewarm on discovery, and the published list.
void ReceiverUiBackend::applyAnnounce(const QJsonObject& o, StationRegistry::Source source)
{
    const bool local = source == StationRegistry::Source::Local;
    const StationRegistry::Result r = m_registry.ingest(o, source, QDateTime::currentMSecsSinceEpoch());
    if (!r.accepted) {
        diag(QStringLiteral("ingest drop%1: %2").arg(local ? QStringLiteral(" (local)") : QString(), r.reason));
        if (r.reason.startsWith(QLatin1String("BAD SIGNATURE")))
            log("dropped forged announce for \"" + o.value(QStringLiteral("name")).toString() + "\" (bad signature)");
        return;
    }
    const Station s = m_registry.stations().value(r.key);
    // #14 keep a pinned station's last-known name/topic fresh (so it shows the right name while offline).
    if (s.verified && m_pinnedMeta.contains(s.pubkey)) {
        QJsonObject m = m_pinnedMeta.value(s.pubkey);
        m["name"] = s.name; m["topic"] = s.topic; m["streamUrl"] = s.streamUrl;
        m["privacy"] = s.privacy; m["fingerprint"] = s.fingerprint;
        m_pinnedMeta.insert(s.pubkey, m);
        savePins();
    }
    if (!r.isNew && r.previousName != s.name) log("\"" + r.previousName + "\" is now \"" + s.name + "\"");
    diag(QStringLiteral("ingest ok%1: \"%2\" verified=%3 topic=%4 url=%5")
             .arg(local ? QStringLiteral(" (local)") : QString(), s.name,
                  s.verified ? QStringLiteral("yes") : QStringLiteral("no"), s.topic, s.streamUrl.left(40)));
    if (r.isNew) {
        log((local ? QStringLiteral("this Basecamp is broadcasting \"") : QStringLiteral("discovered \"")) + s.name + "\"");
        prewarm(s.streamUrl);   // #28 warm this onion's rendezvous circuit on discovery → fast first play (no hover)
    }
    publishStations();
}

// #118 Booth in THIS Basecamp shares our delivery node, and a node never receives its own sends, so its
// announce never reaches us over the network. Ask radio_module for it instead (an optional dependency:
// never loaded or installed because of us), and run it through the same checks as a network announce.
//   Announce        → ingest it, marked as this Basecamp's station (dedups with any network copy by key)
//   NotBroadcasting → Booth answered "nothing on air": drop our local station now
//   Unavailable     → no radio_module, an older one without the method, or an unusable reply: no local
//                     station (fail closed), and poll less often. A timeout changes nothing: the entry, if
//                     any, keeps its last-seen time and expires with the normal TTL.
void ReceiverUiBackend::pollLocalStation()
{
    if (!isContextReady() || m_localPollInFlight) return;
    if (m_localPollWait > 0) { --m_localPollWait; return; }
    m_localPollInFlight = true;
    modules().radio_module.getLocalAnnounceAsyncResult([this](logos::AsyncResult<QString> res) {
        m_localPollInFlight = false;
        if (!res.ok() && res.error.code == "timeout") {
            diag(QStringLiteral("local station: radio_module timed out"));
            return;
        }
        QJsonObject announce;
        const LocalAnnounce::Reply reply = LocalAnnounce::parse(res.ok(), res.value, announce);
        if (reply != m_localLast || !m_localAnswered) {   // the first answer and every change
            diag(QStringLiteral("local station: %1%2").arg(
                reply == LocalAnnounce::Reply::Announce ? QStringLiteral("Booth is announcing")
                : reply == LocalAnnounce::Reply::NotBroadcasting ? QStringLiteral("Booth answered, not broadcasting")
                : QStringLiteral("no usable radio_module"),
                res.ok() ? QString() : QStringLiteral(" (%1: %2)").arg(QString::fromStdString(res.error.code),
                                                                        QString::fromStdString(res.error.message).left(120))));
            m_localLast = reply;
            m_localAnswered = true;
        }
        if (reply == LocalAnnounce::Reply::Announce) {
            applyAnnounce(announce, StationRegistry::Source::Local);
            return;
        }
        if (reply == LocalAnnounce::Reply::Unavailable) m_localPollWait = kLocalIdleTicks;
        if (m_registry.removeLocal()) {
            log("this Basecamp stopped broadcasting");
            publishStations();
        }
    }, Timeout(kLocalCallMs));
}

// RLN badge. Logos Messaging on Testnet v0.4 needs an RLN membership per registry (Relay, Mix); the
// node gets one by itself (an allocator found through discovery, else a funded registration), which can
// take minutes, and until then nothing tells the person why. This reads the two answers that say where it
// is, the same way rln_ui does (src/rln_status.*), and publishes them for the header badge.
// Strictly read-only: no createNode/start from here, nothing registered, nothing funded. A missing
// rln_module (optional dependency), a failed call or an unreadable answer reads as "can't check" (G2).
namespace {
QJsonObject rlnObjectOf(const QVariant& v)
{
    if (v.canConvert<QVariantMap>() && v.typeId() != QMetaType::QString)
        return QJsonObject::fromVariantMap(v.toMap());
    return QJsonDocument::fromJson(v.toString().toUtf8()).object();
}
QString rlnCallError(const logos::CallError& e)
{
    return QString::fromStdString(e.message.empty() ? e.code : e.message);
}
QVariantMap rlnUnreachable(const QString& module, const QString& why)
{
    return {{QStringLiteral("kind"), QString::fromLatin1(rln_status::kUnknown)},
            {QStringLiteral("title"), QStringLiteral("Can't check")},
            {QStringLiteral("detail"), QStringLiteral("Couldn't reach %1: %2").arg(module, why)}};
}
}  // namespace

void ReceiverUiBackend::refreshRln()
{
    if (!isContextReady()) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_rlnInFlight) {
        if (now - m_rlnStartedMs < kRlnStuckMs) return;
        diag(QStringLiteral("rln: no reply in %1 s, abandoning that read").arg(kRlnStuckMs / 1000));
        const QVariantMap row = rlnUnreachable(QStringLiteral("the messaging node"), QStringLiteral("no answer in 2 min"));
        publishRln(row, row);
    }
    m_rlnInFlight = true;
    m_rlnStartedMs = now;
    const quint64 gen = ++m_rlnGen;
    modules().delivery_module.rlnStateAsyncResult([this, gen](logos::AsyncResult<LogosResult> r) {
        if (gen != m_rlnGen) return;
        if (!r.ok() || !r.value.success) {
            const QVariantMap row = rlnUnreachable(QStringLiteral("the messaging node"),
                                                   !r.ok() ? rlnCallError(r.error) : r.value.error.toString());
            publishRln(row, row);
            return;
        }
        const QJsonObject state = rlnObjectOf(r.value.value);
        if (state.value(QStringLiteral("state")).toString() == QLatin1String("Ready")) {
            readRlnMemberships(state);
            return;
        }
        // Not Ready: is there a node at all? getConnectionStatus fails before createNode has run.
        modules().delivery_module.getConnectionStatusAsyncResult([this, gen, state](logos::AsyncResult<LogosResult> c) {
            if (gen != m_rlnGen) return;
            m_rlnNoneSinceMs.clear();   // not Ready: a later "No membership" starts a new hold
            const bool nodeCreated = c.ok() && c.value.success;
            publishRln(rln_status::rowBeforeQuery(state, rln_status::Registry::Messaging, nodeCreated),
                       rln_status::rowBeforeQuery(state, rln_status::Registry::Mix, nodeCreated));
        }, Timeout(kRlnDeliveryMs));
    }, Timeout(kRlnDeliveryMs));
}

void ReceiverUiBackend::readRlnMemberships(const QJsonObject& rlnState)
{
    // Both rows are asked in parallel; publish once both answered.
    struct Pending { QVariantMap relay, mix; int left = 2; };
    auto pending = std::make_shared<Pending>();
    const quint64 gen = m_rlnGen;
    auto finish = [this, pending, gen] {
        if (--pending->left == 0 && gen == m_rlnGen) publishRln(pending->relay, pending->mix);
    };
    for (const rln_status::Registry which : {rln_status::Registry::Messaging, rln_status::Registry::Mix}) {
        QVariantMap& slot = which == rln_status::Registry::Messaging ? pending->relay : pending->mix;
        const QVariantMap before = rln_status::rowBeforeQuery(rlnState, which, true);
        if (!before.isEmpty()) { slot = before; finish(); continue; }
        const rln_status::Scope scope = rln_status::scopeFor(rlnState, which);
        modules().rln_module.get_membership_stateAsyncResult(scope.registryId, scope.rlnIdentifier,
            [this, pending, which, scope, finish](logos::AsyncResult<QString> r) {
                QVariantMap& out = which == rln_status::Registry::Messaging ? pending->relay : pending->mix;
                if (!r.ok()) {
                    out = rlnUnreachable(QStringLiteral("the RLN module"), rlnCallError(r.error));
                } else {
                    // Two passes: the first tells whether it is delegating, the second words it with how
                    // long this app has seen that.
                    const QVariantMap first = rln_status::rowFromMembership(r.value, scope.epochSizeSec, 0);
                    out = rln_status::rowFromMembership(r.value, scope.epochSizeSec,
                                                        rlnTryingFor(scope.registryId, first));
                }
                out = rlnHoldNoMembership(scope.registryId, out);
                finish();
            }, Timeout(kRlnMembershipMs));
    }
}

qint64 ReceiverUiBackend::rlnTryingFor(const QString& registryId, const QVariantMap& row)
{
    if (row.value(QStringLiteral("step")).toString() != QLatin1String("delegating")) {
        m_rlnDelegatingSinceMs.remove(registryId);
        return 0;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 since = m_rlnDelegatingSinceMs.value(registryId, now);
    m_rlnDelegatingSinceMs.insert(registryId, since);
    return (now - since) / 1000;
}

// The node provisions its registries one after another; right after Relay turns active, Mix reads
// "No membership" for ~10 s before its own search starts. Hold that as "Checking" for 60 s from when
// this registry first read it (reset on any other answer), then show it as it is (rln_status).
QVariantMap ReceiverUiBackend::rlnHoldNoMembership(const QString& registryId, const QVariantMap& row)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 since = rln_status::noMembershipSince(row, m_rlnNoneSinceMs.value(registryId, -1), now);
    if (since < 0) m_rlnNoneSinceMs.remove(registryId);
    else m_rlnNoneSinceMs.insert(registryId, since);
    return rln_status::holdNoMembership(row, since, now);
}

void ReceiverUiBackend::publishRln(const QVariantMap& relay, const QVariantMap& mix)
{
    m_rlnInFlight = false;
    const QVariantMap badge = rln_status::badge(relay, mix);
    QVariantMap out{{QStringLiteral("badge"), badge},
                    {QStringLiteral("relay"), relay},
                    {QStringLiteral("mix"), mix},
                    {QStringLiteral("checkedAtMs"), static_cast<double>(QDateTime::currentMSecsSinceEpoch())}};
    const QVariantMap shared = rln_status::sharedTopUp(relay, mix);
    if (!shared.isEmpty()) out.insert(QStringLiteral("sharedTopUp"), shared);
    const QString state = badge.value(QStringLiteral("state")).toString();
    if (state != m_rlnLastState) {
        diag(QStringLiteral("rln: %1 (relay: %2 / %3; mix: %4 / %5)").arg(state,
             relay.value(QStringLiteral("kind")).toString(), relay.value(QStringLiteral("detail")).toString().left(120),
             mix.value(QStringLiteral("kind")).toString(), mix.value(QStringLiteral("detail")).toString().left(120)));
        m_rlnLastState = state;
    }
    setRlnJson(QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(out)).toJson(QJsonDocument::Compact)));
}

void ReceiverUiBackend::pruneStations()
{
    if (m_registry.prune(QDateTime::currentMSecsSinceEpoch(), kTtlMs)) publishStations();
    pollLocalStation();   // #118 same tick: this Basecamp's own Booth
}

void ReceiverUiBackend::publishStations()
{
    QJsonArray arr;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (const Station& s : m_registry.stations()) {
        QJsonObject o;
        o["name"]      = s.name;
        o["host"]      = s.host;
        o["streamUrl"] = s.streamUrl;
        o["privacy"]   = s.privacy;
        o["topic"]     = s.topic;
        o["nowPlaying"] = s.nowPlaying;   // #40
        o["description"] = s.description; // shown when now-playing is empty
        o["verified"]   = s.verified;     // #13 identity
        o["pubkey"]     = s.pubkey;
        o["fingerprint"] = s.fingerprint;
        o["keySource"]  = s.keySource;    // #4 keycard vs autogen (display)
        o["local"]      = s.local;        // #118 broadcast by this Basecamp's Booth
        o["uptimeS"]   = (double)((now - s.lastSeenMs) / 1000);
        arr.append(o);
    }
    // #96 the model contents + the topic the QML list filters on. If stations exist here but the list
    // renders empty, the fault is the filter (publicTopic not replicated / topic mismatch), not ingest.
    diag(QStringLiteral("publishStations: %1 station(s), publicTopic=\"%2\"%3")
             .arg(arr.size()).arg(publicTopic(),
                  arr.isEmpty() ? QString() : QStringLiteral(" topics=[%1]").arg([&]{
                      QStringList t; for (const Station& st : m_registry.stations()) t << st.topic; return t.join(QLatin1Char(','));
                  }())));
    setStationsJson(QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
    publishPinned();
}

// #14 pin a verified station by its pubkey. Only verified (signed) stations have an identity to pin to.
QString ReceiverUiBackend::pinStation(QString pubkey)
{
    pubkey = pubkey.trimmed();
    if (pubkey.isEmpty()) return QStringLiteral("only verified stations can be pinned");
    QJsonObject meta{{"pubkey", pubkey}, {"fingerprint", StationIdentity::fingerprint(pubkey)}};
    for (const Station& s : m_registry.stations())
        if (s.pubkey == pubkey) {
            meta["name"] = s.name; meta["topic"] = s.topic; meta["streamUrl"] = s.streamUrl; meta["privacy"] = s.privacy;
            break;
        }
    m_pinnedMeta.insert(pubkey, meta);
    savePins();
    publishPinned();
    log("pinned station");
    return QString();
}

QString ReceiverUiBackend::unpinStation(QString pubkey)
{
    m_pinnedMeta.remove(pubkey.trimmed());
    savePins();
    publishPinned();
    return QString();
}

// online = a live station currently carries this pubkey (the registry is already TTL-pruned). Display fields
// come from the live announce when online, else the last-known persisted meta (shows the remembered name).
void ReceiverUiBackend::publishPinned()
{
    QJsonArray arr;
    for (auto it = m_pinnedMeta.constBegin(); it != m_pinnedMeta.constEnd(); ++it) {
        QJsonObject o = it.value();
        const Station* live = nullptr;
        for (const Station& s : m_registry.stations())
            if (s.pubkey == it.key()) { live = &s; break; }
        o["online"] = (live != nullptr);
        o["pinned"] = true;
        if (live) {
            o["name"] = live->name; o["streamUrl"] = live->streamUrl; o["privacy"] = live->privacy;
            o["topic"] = live->topic; o["nowPlaying"] = live->nowPlaying; o["fingerprint"] = live->fingerprint;
            o["description"] = live->description;
        }
        arr.append(o);
    }
    setPinnedJson(QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
}

void ReceiverUiBackend::loadPins()
{
    QSettings s{QLatin1String(kSettingsOrg), QLatin1String(kSettingsApp)};
    const QJsonArray arr = QJsonDocument::fromJson(s.value(QStringLiteral("pinnedMeta")).toByteArray()).array();
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        const QString pk = o.value(QStringLiteral("pubkey")).toString();
        if (!pk.isEmpty()) m_pinnedMeta.insert(pk, o);
    }
}

void ReceiverUiBackend::savePins()
{
    QJsonArray arr;
    for (const QJsonObject& o : m_pinnedMeta) arr.append(o);
    QSettings s{QLatin1String(kSettingsOrg), QLatin1String(kSettingsApp)};
    s.setValue(QStringLiteral("pinnedMeta"), QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

QString ReceiverUiBackend::play(QString streamUrl, QString stationName)
{
    // Security seam (radio #18): a station's streamUrl is attacker-controlled (anyone can announce).
    // Only let ffplay open http/https — never file:/pipe:/concat:/device/other ffmpeg protocols.
    const QString scheme = QUrl(streamUrl).scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) {
        log("refused unsafe stream URL (only http/https): " + streamUrl);
        return QStringLiteral("unsafe_url");
    }
    m_playingUrl = streamUrl;
    m_playAttempt = 0;   // fresh user-initiated play → reset the auto-retry budget (#12)
    m_reapCount = 0;   // #23 fresh play → reset the reap budget
    setNowPlaying(stationName.isEmpty() ? streamUrl : stationName);
    const QString e = startFfplay();
    if (!e.isEmpty()) {
        m_playingUrl.clear();
        setNowPlaying(QString());
        log("playback failed: " + e);
        return e;
    }
    log("connecting to \"" + nowPlaying() + "\"");   // not "playing" yet — audio starts on the clock signal
    return QString();
}

QString ReceiverUiBackend::prewarm(QString streamUrl)
{
    // #30 (was #26/#28/#29 — the warm SOCKET couldn't beat Tor's rendezvous variability, because the warm
    // connection IS the rendezvous). Keep only the reliable win: spawn the listener Tor early on select/
    // discovery so its ~11s bootstrap is done before Play. Fast recovery is owned by the multi-reap watchdog.
    if (!isOnionUrl(streamUrl)) return QString();       // only .onion needs a listener Tor
    if (!m_playingUrl.isEmpty()) return QString();      // already playing
    if (m_torListen && m_torListen->state() == QProcess::Running) return QString();   // Tor already up
    log(QStringLiteral("Prepping Tor for playback…"));
    ensureTorListen();   // spawn + bootstrap now so Play doesn't wait for it
    return QString();
}

QString ReceiverUiBackend::startFfplay()
{
    killPlayer();
    const bool onion = isOnionUrl(m_playingUrl);
    if (onion) {
        const QString te = ensureTorListen();   // .onion needs a local tor SOCKS proxy
        if (!te.isEmpty()) return te;
    } else {
        killTorListen();
    }

    const QString ffplay = resolveBin(QStringLiteral("ffplay"), "RECEIVER_FFPLAY_BIN");
    QStringList ffargs;
    ffargs << "-nodisp" << "-autoexit" << "-loglevel" << "error" << "-infbuf"
           << "-stats"   // #23 periodic decode status line on stderr → the no-audio watchdog reads it
           // MediaMTX gates onion HLS with a Secure cookieCheck cookie ffmpeg won't return over the
           // http onion → 302 loop → no audio. Pre-supply it (radio onion fix).
           << "-cookies" << "cookieCheck=1; path=/";
    if (listenBuffer() > 0)
        ffargs << "-live_start_index" << QString::number(-listenBuffer());   // jitter buffer (segments behind live)

    QString program; QStringList args;
    QProcessEnvironment env = cleanSpawnEnv();
    // #75 A bundled ffplay is nix-built (nix glibc): its SDL2 must reach the host audio server WITHOUT
    // loading glibc-mismatched system audio libs (that segfaults). We ship libpulse from the SAME nixpkgs
    // and force SDL's pulse backend, which talks to the host pulseaudio / pipewire-pulse over the socket —
    // protocol-stable, no lib-mixing. System ffplay (has all backends) is left to auto-detect.
    // #76 priority list: pulse (host pulseaudio / pipewire-pulse — covers modern desktops) → alsa
    // (system libasound; the packaged ffplay uses the system loader/glibc so no lib-mix). SDL2 falls
    // through the list, so a pure-ALSA host still gets audio. NOT bare "pulse" — that fails with no daemon.
    // LINUX ONLY: macOS SDL2 has CoreAudio (no pulse/alsa backend), so forcing this list makes SDL
    // audio-init fail → the bundled ffplay exits instantly (#78). Leave mac to SDL's default (CoreAudio).
#if defined(__linux__)
    if (!m_moduleDir.isEmpty() && ffplay.startsWith(m_moduleDir + QStringLiteral("/bin/")))
        env.insert(QStringLiteral("SDL_AUDIODRIVER"), QStringLiteral("pulse,alsa"));
#endif
    if (onion) {
#ifdef __APPLE__
        // macOS: torsocks (LD_PRELOAD) is unusable under SIP. Route .onion playback through a local privoxy
        // HTTP proxy (forward-socks5t → listener tor SOCKS); ffplay honors -http_proxy for the HLS manifest
        // AND every child segment, and privoxy forwards ALL requests via tor (no IP/DNS leak). #7
        const QString perr = ensurePlaybackProxy();
        if (!perr.isEmpty()) { qWarning() << "receiver_ui: playback proxy failed:" << perr; return perr; }
        const QString px = QStringLiteral("http://127.0.0.1:") + QString::number(m_playProxyPort);
        ffargs << "-http_proxy" << px << m_playingUrl;
        env.insert("http_proxy", px);
        program = ffplay; args = ffargs;
#else
        // Linux: ffmpeg has no native SOCKS → route .onion playback through torsocks (LD_PRELOAD → tor SOCKS).
        ffargs << m_playingUrl;
        env.insert("TORSOCKS_TOR_ADDRESS", "127.0.0.1");            // lock torsocks onto OUR tor (Senty ISSUE-4)
        env.insert("TORSOCKS_TOR_PORT", QString::number(m_listenSocksPort));
        env.insert("TORSOCKS_ISOLATE_PID", "1");
        // #75 zero-install: when we have a bundled libtorsocks (shipped next to the bundled ffplay), LD_PRELOAD
        // it into ffplay DIRECTLY rather than shelling through the `torsocks` wrapper — nix's wrapper hardcodes
        // its own store prefix, so it can't be relocated into the module. Same effect (intercept connect→SOCKS),
        // and the .so is from the same nixpkgs as ffplay so their glibc matches (a system libtorsocks would not).
        const QString bundledTs = (!m_moduleDir.isEmpty() && ffplay.startsWith(m_moduleDir + QStringLiteral("/bin/")))
            ? m_moduleDir + QStringLiteral("/bin/libtorsocks.so") : QString();
        if (!bundledTs.isEmpty() && QFileInfo::exists(bundledTs)) {
            env.insert("LD_PRELOAD", bundledTs);
            program = ffplay; args = ffargs;
        } else {
            program = resolveBin(QStringLiteral("torsocks"), "RECEIVER_TORSOCKS_BIN");   // fall back to system torsocks
            args = QStringList() << ffplay << ffargs;
        }
#endif
    } else {
        ffargs << m_playingUrl;
        program = ffplay; args = ffargs;
    }

    m_player = new QProcess(this);
    m_player->setProcessEnvironment(env);
    m_player->start(program, args);
    if (!m_player->waitForStarted(5000)) {
        const bool notFound = m_player->error() == QProcess::FailedToStart;
        qWarning() << "receiver_ui: player failed:" << m_player->errorString();
        killPlayer();
        return notFound ? QStringLiteral("ffplay/torsocks not found") : QStringLiteral("ffplay_failed");
    }
    // A live radio stream never ends normally, so ffplay self-exiting means the stream dropped (cold HLS,
    // onion rendezvous, tor). Watch for it → reap the listener Tor + retry (#12). killPlayer() disconnects
    // this first, so an intentional stop/restart never triggers a retry.
    m_playStartMs = QDateTime::currentMSecsSinceEpoch();
    connect(m_player, &QProcess::finished, this, [this] {
        retryOrStopPlayback(QDateTime::currentMSecsSinceEpoch() - m_playStartMs);
    });

    // #23 no-audio watchdog: ffplay can connect but buffer SILENT (Tor rendezvous cold-start) without
    // exiting (-infbuf), so the finished-handler never fires. Watch ffplay's -stats output for a decode
    // status line ("aq="); if none arrives within kNoAudioMs, the stream is stuck → reap Tor + retry.
    m_audioFlowing = false;
    setPlaybackLive(false);
    setBuffering(false);
    connect(m_player, &QProcess::readyReadStandardError, this, [this] {
        if (m_audioFlowing && playbackLive()) return;   // both signals seen — nothing left to watch
        const QString e = QString::fromLatin1(m_player->readAllStandardError());
        // (1) WATCHDOG signal — a NON-ZERO audio queue means ffplay pulled real stream bytes, so the
        // connect works (not stuck). The bare initial "aq= 0KB" line prints even with no data, so require
        // aq>0 or the watchdog false-cancels (observed: 0.2% CPU, no sink-input, yet "audio flowing"). #23
        if (!m_audioFlowing) {
            static const QRegularExpression aqRe(QStringLiteral("aq=\\s*([0-9]+)KB"));
            auto it = aqRe.globalMatch(e);
            while (it.hasNext()) {
                if (it.next().captured(1).toInt() > 0) {
                    m_audioFlowing = true;
                    setBuffering(true);   // #9 bytes arriving → UI "Caching" (was "Connecting")
                    if (m_watchdog) m_watchdog->stop();
                    diag(QStringLiteral("audio buffering (aq>0) — connect works"));
                    break;
                }
            }
        }
        // (2) TRUE-PLAYING signal — ffplay's -stats leading field is the master clock: "nan" while
        // connecting/buffering, a real number the instant audio is actually OUTPUT (measured: nan→4395.23
        // exactly at first sample). Drives the UI so "Playing" == sound, not a countdown. #9
        if (!playbackLive()) {
            static const QRegularExpression liveRe(QStringLiteral("(?:^|[\\r\\n])\\s*[0-9]+\\.[0-9]+\\s+(?:M-A|A-V)"));
            if (liveRe.match(e).hasMatch()) {
                setPlaybackLive(true);
                log("▶ playing \"" + nowPlaying() + "\"");   // the honest "playing" — audio is actually out
                diag(QStringLiteral("playback LIVE (ffplay master clock ticking) — audio is out"));
            }
        }
    });
    if (!m_watchdog) {
        m_watchdog = new QTimer(this);
        m_watchdog->setSingleShot(true);
        QObject::connect(m_watchdog, &QTimer::timeout, this, &ReceiverUiBackend::onNoAudioWatchdog);
    }
    m_watchdog->start(m_reapCount > 0 ? kPatientMs : kNoAudioMs);  // patient window after the first reap
    return QString();
}

void ReceiverUiBackend::onNoAudioWatchdog()
{
    if (m_playingUrl.isEmpty() || m_audioFlowing) return;   // stopped, or audio came through
    if (m_reapCount >= kMaxReaps) {
        // Reaped kMaxReaps times, each with a full patient window, still no stream bytes — the broadcaster
        // is very likely offline (a LIVE station connects within a retry or two). Stop; the user can retry.
        diag(QStringLiteral("no-audio watchdog: still no data after %1 reaps — stopping").arg(kMaxReaps));
        killPlayer(); killTorListen();
        m_playingUrl.clear(); setNowPlaying(QString());
        log(QStringLiteral("couldn't reach the station over Tor — its onion may be down; try again"));
        return;
    }
    // No stream bytes yet. The listener Tor may be stale (cached a failed HS-descriptor lookup when the
    // broadcaster was briefly dark — measured: same ffplay is 9s on a fresh Tor vs >125s on the stale one),
    // or the fresh Tor's rendezvous is just slow. Reap for a clean circuit and wait a full patient window;
    // repeat up to kMaxReaps before concluding the station is down — one window is too eager.
    ++m_reapCount;
    diag(QStringLiteral("no-audio watchdog fired — reap Tor %1/%2, patient retry").arg(m_reapCount).arg(kMaxReaps));
    log(m_reapCount == 1 ? QStringLiteral("no sound yet — reconnecting")
                         : QStringLiteral("still connecting…"));
    killPlayer();          // disconnects the finished handler so the reap doesn't also trip #21
    killTorListen();       // drop this Tor → ensureTorListen() spawns a fresh one on the retry
    QTimer::singleShot(kRetryBackoffMs, this, [this] {
        if (m_playingUrl.isEmpty()) return;   // user stopped during the backoff
        const QString e = startFfplay();
        if (!e.isEmpty()) { m_playingUrl.clear(); setNowPlaying(QString()); }
    });
}

void ReceiverUiBackend::killPlayer()
{
    if (m_watchdog) m_watchdog->stop();             // #23 cancel the no-audio watchdog for this player
    setPlaybackLive(false);                         // #9 no player → audio is not out (UI leaves "Playing")
    setBuffering(false);                            // #9 no player → not buffering either
    killPlaybackProxy();                            // #7 tear down the macOS privoxy bridge (no-op on Linux)
    if (!m_player) return;
    disconnect(m_player, nullptr, this, nullptr);   // intentional kill — don't fire the retry handler (#12)
    m_player->terminate();
    if (!m_player->waitForFinished(2000)) m_player->kill();
    m_player->deleteLater();
    m_player = nullptr;
}

void ReceiverUiBackend::retryOrStopPlayback(qint64 ranMs)
{
    if (m_player) { m_player->deleteLater(); m_player = nullptr; }
    if (m_playingUrl.isEmpty()) return;   // already stopped by the user

    if (ranMs > kStablePlayMs) m_playAttempt = 0;   // was healthy for a while → fresh retry budget
    if (m_playAttempt < kMaxPlayRetry) {
        ++m_playAttempt;
        // Reap the listener Tor: a stale one caches a failed onion descriptor lookup and keeps returning
        // "no route", so a FRESH Tor (respawned by ensureTorListen on retry) is the actual fix (#12).
        if (isOnionUrl(m_playingUrl)) killTorListen();
        diag(QStringLiteral("player exited after %1ms — reap Tor + retry %2/%3").arg(ranMs).arg(m_playAttempt).arg(kMaxPlayRetry));
        log(QStringLiteral("stream dropped — retrying (%1/%2)").arg(m_playAttempt).arg(kMaxPlayRetry));
        QTimer::singleShot(kRetryBackoffMs, this, [this] {
            if (m_playingUrl.isEmpty()) return;   // user stopped during the backoff
            const QString e = startFfplay();
            if (!e.isEmpty()) { m_playingUrl.clear(); setNowPlaying(QString()); log("retry failed: " + e); }
        });
        return;
    }
    diag(QStringLiteral("player exited after %1ms — giving up after %2 retries").arg(ranMs).arg(kMaxPlayRetry));
    m_playingUrl.clear();
    setNowPlaying(QString());
    log(QStringLiteral("playback stopped — stream unavailable after %1 retries").arg(kMaxPlayRetry));
}

QString ReceiverUiBackend::ensureTorListen()
{
    if (m_torListen && m_torListen->state() == QProcess::Running) return QString();
    const int base = 9250;   // dedicated listener SOCKS range (avoid system tor's 9050)
    QString err;
    for (int off = 0; off < 4; ++off) {
        const int p = base + off;
        QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                      + "/receiver_ui/torlisten-" + randomHex(4);
        QString cfg;
        QTextStream s(&cfg);
        s << "SocksPort " << p << "\n"
          << "DataDirectory " << dir << "/data\n"
          << "Log notice file " << dir << "/tor.log\n";
        if (startTorProc(dir, cfg, p, err)) {
            m_torListenDir = dir; m_listenSocksPort = p;
            setTorStatus(QStringLiteral("booting"));   // #37
            if (!m_torPoll) { m_torPoll = new QTimer(this); connect(m_torPoll, &QTimer::timeout, this, &ReceiverUiBackend::pollTorStatus); }
            m_torPoll->start(1000);
            return QString();
        }
    }
    return err.isEmpty() ? QStringLiteral("tor_listen_failed — free stuck ports via Settings ▸ Kill Tor Listeners") : err;
}

void ReceiverUiBackend::killTorListen()
{
    if (!m_torListen) return;
    m_torListen->terminate();
    if (!m_torListen->waitForFinished(2000)) m_torListen->kill();
    m_torListen->deleteLater();
    m_torListen = nullptr;
    if (!m_torListenDir.isEmpty()) { QDir(m_torListenDir).removeRecursively(); m_torListenDir.clear(); }
    m_listenSocksPort = 0;
    if (m_torPoll) m_torPoll->stop();       // #37
    setTorStatus(QStringLiteral("off"));
}

// #7 macOS .onion playback bridge: ffmpeg has no native SOCKS and torsocks (LD_PRELOAD) is unusable under
// SIP, so front the listener tor SOCKS with a local privoxy HTTP proxy and point ffplay at it via
// -http_proxy. On Linux this is a no-op (torsocks is used instead). Returns "" on success, else error code.
#ifdef __APPLE__
QString ReceiverUiBackend::ensurePlaybackProxy()
{
    if (m_playProxy && m_playProxy->state() == QProcess::Running) return QString();
    const int socks = m_listenSocksPort;
    if (socks <= 0) return QStringLiteral("no_socks");
    m_playProxyDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                     + "/receiver_ui/privoxy-" + QString::number(QCoreApplication::applicationPid());
    auto fail = [&](const QString& code) {
        QDir(m_playProxyDir).removeRecursively(); m_playProxyDir.clear(); m_playProxyPort = 0; return code;
    };
    if (!QDir().mkpath(m_playProxyDir)) return fail(QStringLiteral("proxy_dir_failed"));
    QFile::setPermissions(m_playProxyDir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    // Loopback HTTP port for privoxy; offset off the SOCKS port to avoid colliding with it.
    m_playProxyPort = socks + 1000;
    const QString cfgPath = m_playProxyDir + "/privoxy.cfg";
    QFile cfg(cfgPath);
    if (!cfg.open(QIODevice::WriteOnly | QIODevice::Truncate)) return fail(QStringLiteral("proxy_cfg_failed"));
    {
        // Pure forwarder — no actionsfile/filterfile (no content filtering of the mpegts). forward-socks5t
        // (trailing t) = REMOTE DNS so the .onion resolves at the tor exit; "/ ... ." forwards ALL requests
        // through tor (no clearnet/DNS leak — preserves the torsocks no-leak property).
        QTextStream s(&cfg);
        s << "listen-address 127.0.0.1:" << m_playProxyPort << "\n"
          << "forward-socks5t / 127.0.0.1:" << socks << " .\n"
          // #78 Onion HLS over Tor is bursty: a reused keep-alive connection often maps to a Tor stream
          // the exit already closed, so privoxy returns "500 Internal Privoxy Error" on the next playlist
          // reload → ffplay drops the stream (intermittent mac disconnects). Force a FRESH Tor stream per
          // request (no connection reuse) and retry the SOCKS connect. Verified on the M1: 500s → 0.
          << "connection-sharing 0\n"
          << "keep-alive-timeout 0\n"
          << "forwarded-connect-retries 3\n"
          << "socket-timeout 120\n";
    }
    cfg.close();
    const QString bin = resolveBin(QStringLiteral("privoxy"), "RECEIVER_PRIVOXY_BIN");
    m_playProxy = new QProcess(this);
    m_playProxy->setProcessChannelMode(QProcess::MergedChannels);
    m_playProxy->setProcessEnvironment(cleanSpawnEnv());
    m_playProxy->start(bin, QStringList() << "--no-daemon" << cfgPath);
    if (!m_playProxy->waitForStarted(5000)) {
        const bool notFound = m_playProxy->error() == QProcess::FailedToStart;
        qWarning() << "receiver_ui: privoxy failed to start:" << m_playProxy->errorString();
        m_playProxy->deleteLater(); m_playProxy = nullptr;
        return fail(notFound ? QStringLiteral("privoxy_not_found (install privoxy)") : QStringLiteral("privoxy_start_failed"));
    }
    if (m_playProxy->waitForFinished(400)) {   // immediate exit ⇒ bad config or port already in use
        qWarning() << "receiver_ui: privoxy exited immediately:" << m_playProxy->readAll();
        m_playProxy->deleteLater(); m_playProxy = nullptr;
        return fail(QStringLiteral("privoxy_port_in_use"));
    }
    return QString();
}

void ReceiverUiBackend::killPlaybackProxy()
{
    if (m_playProxy) {
        m_playProxy->terminate();
        if (!m_playProxy->waitForFinished(3000)) m_playProxy->kill();
        m_playProxy->deleteLater();
        m_playProxy = nullptr;
    }
    if (!m_playProxyDir.isEmpty()) { QDir(m_playProxyDir).removeRecursively(); m_playProxyDir.clear(); }
    m_playProxyPort = 0;
}
#else
QString ReceiverUiBackend::ensurePlaybackProxy() { return QString(); }
void    ReceiverUiBackend::killPlaybackProxy() {}
#endif

void ReceiverUiBackend::pollTorStatus()
{
    // #37 surface the listener Tor's health from the bootstrap log it already writes.
    if (!m_torListen) { setTorStatus(QStringLiteral("off")); if (m_torPoll) m_torPoll->stop(); return; }
    if (m_torListen->state() != QProcess::Running) { setTorStatus(QStringLiteral("failed")); if (m_torPoll) m_torPoll->stop(); return; }
    QFile f(m_torListenDir + "/tor.log");
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return;   // not written yet — stay "booting"
    const QString log = QString::fromLatin1(f.readAll()); f.close();
    static const QRegularExpression re(QStringLiteral("Bootstrapped ([0-9]+)%"));
    int pct = -1;
    auto it = re.globalMatch(log);
    while (it.hasNext()) pct = it.next().captured(1).toInt();     // last bootstrap line wins
    if (pct >= 100) { setTorStatus(QStringLiteral("ready")); if (m_torPoll) m_torPoll->stop(); }
    else setTorStatus(QStringLiteral("booting"));
}

bool ReceiverUiBackend::startTorProc(QString& dir, const QString& cfg, int socksPort, QString& errOut)
{
    const QString bin = resolveBin(QStringLiteral("tor"), "RECEIVER_TOR_BIN");
    const QString dataDir = dir + "/data", torrc = dir + "/torrc";
    auto fail = [&](const QString& code) { QDir(dir).removeRecursively(); errOut = code; return false; };
    if (!QDir().mkpath(dataDir)) return fail(QStringLiteral("tor_dir_failed"));
    const QFileDevice::Permissions ownerOnly =
        QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;
    QFile::setPermissions(dir, ownerOnly);
    QFile::setPermissions(dataDir, ownerOnly);
    QFile f(torrc);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return fail(QStringLiteral("tor_cfg_failed"));
    f.write(cfg.toUtf8()); f.close();

    m_torListen = new QProcess(this);
    m_torListen->setProcessChannelMode(QProcess::MergedChannels);
    m_torListen->setProcessEnvironment(cleanSpawnEnv());
    m_torListen->start(bin, QStringList() << "-f" << torrc);
    if (!m_torListen->waitForStarted(5000)) {
        const bool notFound = m_torListen->error() == QProcess::FailedToStart;
        qWarning() << "receiver_ui: tor failed to start:" << m_torListen->errorString();
        m_torListen->deleteLater(); m_torListen = nullptr;
        return fail(notFound ? QStringLiteral("tor not found (install/bundle tor)") : QStringLiteral("tor_start_failed"));
    }
    if (m_torListen->waitForFinished(500)) {   // immediate exit ⇒ bad cfg / port in use
        qWarning() << "receiver_ui: tor exited immediately (port in use — try Settings ▸ Kill Tor Listeners):" << m_torListen->readAll();
        m_torListen->deleteLater(); m_torListen = nullptr;
        return fail(QStringLiteral("tor_port_in_use — free stuck ports via Settings ▸ Kill Tor Listeners"));
    }
    log(QStringLiteral("listener tor up (SOCKS %1)").arg(socksPort));   // #27 the real port — m_listenSocksPort isn't assigned until ensureTorListen returns
    return true;
}

QString ReceiverUiBackend::stopPlayback()
{
    killPlayer();
    killTorListen();
    m_playingUrl.clear();
    if (!nowPlaying().isEmpty()) { setNowPlaying(QString()); log("playback stopped"); }
    return QString();
}

QString ReceiverUiBackend::setBuffer(int sec)
{
    sec = qBound(2, sec, 60);   // #11 ceiling 60s
    setListenBuffer(sec);   // generated PROP setter → auto-syncs to QML
    QSettings{QLatin1String(kSettingsOrg), QLatin1String(kSettingsApp)}
        .setValue(QStringLiteral("listenBuffer"), sec);
    return QString();
}

QString ReceiverUiBackend::setCacheHidden(bool on)
{
    setHideCache(on);       // generated PROP setter → auto-syncs to QML
    QSettings{QLatin1String(kSettingsOrg), QLatin1String(kSettingsApp)}
        .setValue(QStringLiteral("hideCache"), on);
    if (on) clearCache();   // turning it on wipes whatever is already cached
    log(on ? "hide cache: ON (stream cache suppressed + cleared)" : "hide cache: OFF");
    return QString();
}

QString ReceiverUiBackend::clearCache()
{
    const QString dir = cacheDir();
    if (dir.isEmpty()) return QString();
    QDir d(dir);
    if (d.exists()) d.removeRecursively();
    log("cache cleared");
    return QString();
}

// #52 Reap leaked receiver_ui Tor listeners. Every Play spawns a `torlisten-<hex>` tor holding a SOCKS port
// #84/#51/#10/#2 Reap ORPHANED helpers left by a crashed/force-quit prior session — a leaked tor
// listener keeps holding its SOCKS port (next Play → "port in use"), a leaked ffplay keeps streaming
// with no window. Runs at startup (onContextReady), before we spawn anything of our own.
//
// SAFE by two guards: (1) ORPHAN = the parent is not a live receiver ui-host. A live session's tor/ffplay
// are children of the ui-host that spawned them, so a helper whose parent IS a `ui-host` is active (ours or
// another running Basecamp instance) → spared. A crashed session's helper reparents to init/launchd (PPid 1)
// OR — on a systemd user session — to the `systemd --user` subreaper (so PPid is NOT always 1); either way
// its parent is not a ui-host → reaped. (2) argv0/comm must be the real tor/ffplay binary — never SIGKILL a
// shell/agent that merely references the marker path (the pkill -f self-match footgun). Markers: the
// torlisten dir path (tor) and our distinctive -cookies "cookieCheck=1" arg (ffplay).
void ReceiverUiBackend::reapOrphans()
{
    const QByteArray torMarker = QByteArrayLiteral("receiver_ui/torlisten-");
    const QByteArray ffMarker  = QByteArrayLiteral("cookieCheck=1");   // startFfplay always passes this
    int reaped = 0;
#if defined(__linux__)
    auto isOrphan = [](int ppid) -> bool {                 // parent is not a live ui-host?
        if (ppid <= 1) return true;                        // reparented to init → orphan
        QFile c(QStringLiteral("/proc/%1/comm").arg(ppid));
        if (!c.open(QIODevice::ReadOnly)) return true;     // parent already gone → orphan
        return !c.readAll().contains("ui-host");           // parent is systemd/shell/etc → orphan; ui-host → live
    };
    const QDir proc(QStringLiteral("/proc"));
    for (const QString& pid : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        bool ok = false; const int p = pid.toInt(&ok); if (!ok) continue;
        QFile stf(QStringLiteral("/proc/%1/status").arg(pid));
        if (!stf.open(QIODevice::ReadOnly)) continue;
        const QByteArray status = stf.readAll(); stf.close();
        const int idx = status.indexOf("\nPPid:");
        if (idx < 0 || !isOrphan(status.mid(idx + 6, 16).trimmed().toInt())) continue;   // live session → skip
        QFile cf(QStringLiteral("/proc/%1/cmdline").arg(pid));
        if (!cf.open(QIODevice::ReadOnly)) continue;
        const QByteArray cmd = cf.readAll(); cf.close();
        const QByteArray argv0 = cmd.left(cmd.indexOf('\0'));
        const bool leakedTor    = cmd.contains(torMarker) && (argv0 == "tor"    || argv0.endsWith("/tor"));
        const bool leakedFfplay = cmd.contains(ffMarker)  && (argv0 == "ffplay" || argv0.endsWith("/ffplay"));
        if (!leakedTor && !leakedFfplay) continue;
        ::kill(p, SIGKILL); ++reaped;
    }
#elif defined(__APPLE__)
    // mac has no /proc → pgrep -f each marker, then confirm the parent isn't a live ui-host + it's the real binary.
    auto commOf = [](int pid) -> QByteArray {
        QProcess ps; ps.start(QStringLiteral("ps"), {QStringLiteral("-p"), QString::number(pid), QStringLiteral("-o"), QStringLiteral("comm=")});
        ps.waitForFinished(2000); return ps.readAllStandardOutput().trimmed();
    };
    for (const QByteArray& marker : { torMarker, ffMarker }) {
        QProcess pg; pg.start(QStringLiteral("pgrep"), {QStringLiteral("-f"), QString::fromUtf8(marker)});
        pg.waitForFinished(3000);
        for (const QByteArray& line : pg.readAllStandardOutput().split('\n')) {
            bool ok = false; const int p = line.trimmed().toInt(&ok); if (!ok) continue;
            if (!(commOf(p).endsWith("tor") || commOf(p).endsWith("ffplay"))) continue;   // real tor/ffplay only
            QProcess pp; pp.start(QStringLiteral("ps"), {QStringLiteral("-p"), QString::number(p), QStringLiteral("-o"), QStringLiteral("ppid=")});
            pp.waitForFinished(2000);
            const int ppid = pp.readAllStandardOutput().trimmed().toInt();
            if (ppid > 1 && commOf(ppid).contains("ui-host")) continue;   // parent is a live ui-host → active, spare it
            ::kill(p, SIGKILL); ++reaped;
        }
    }
#endif
    if (reaped) { diag(QStringLiteral("reapOrphans: killed %1 orphaned helper(s) at startup").arg(reaped));
                  log(QStringLiteral("cleaned up %1 leftover helper(s) from a previous session").arg(reaped)); }
}

// (9250–9253); a crash or an abandoned session leaves it running, so the next Play hits "port in use" /
// can't connect. This kills THIS instance's listener + any ORPHANED torlisten-* daemon (from dead or other
// instances), clears their /tmp dirs, and respawns a fresh one so the next Play works immediately.
QString ReceiverUiBackend::killTorListeners()
{
    killTorListen();   // graceful stop of our own current listener first

    int reaped = 0;
    const QByteArray marker = QByteArrayLiteral("receiver_ui/torlisten-");
#if defined(__linux__)
    // Linux: scan /proc cmdlines directly (fast, no subprocess).
    QDir proc(QStringLiteral("/proc"));
    const auto pids = proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString& pid : pids) {
        bool isNum = false;
        const int p = pid.toInt(&isNum);
        if (!isNum) continue;
        QFile f(QStringLiteral("/proc/%1/cmdline").arg(pid));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QByteArray cmd = f.readAll();   // NUL-separated argv
        f.close();
        if (!cmd.contains(marker)) continue;  // not one of our torlisten daemons
        // Require argv[0] to be the tor binary — NEVER SIGKILL a shell/editor/agent that merely
        // references the path in its command line (the classic pkill -f self-match footgun). Only real tor.
        const QByteArray argv0 = cmd.left(cmd.indexOf('\0'));
        if (argv0 != "tor" && !argv0.endsWith("/tor")) continue;
        ::kill(p, SIGKILL);                   // stuck listener → SIGKILL frees the SOCKS port immediately
        ++reaped;
    }
#elif defined(__APPLE__)
    // macOS has no /proc → enumerate via `pgrep -f`, then confirm each pid is actually `tor` via `ps -o comm=`
    // (the comm check is the argv0==tor guard's equivalent — never kill a shell/agent matching the marker).
    // NOTE: untested on-device (mac build is gated on MACOS-BUILD-PROTOCOL); verify with a physical mac run.
    QProcess pg;
    pg.start(QStringLiteral("pgrep"), {QStringLiteral("-f"), QString::fromUtf8(marker)});
    pg.waitForFinished(3000);
    for (const QByteArray& line : pg.readAllStandardOutput().split('\n')) {
        bool ok = false;
        const int p = line.trimmed().toInt(&ok);
        if (!ok) continue;
        QProcess cm;
        cm.start(QStringLiteral("ps"), {QStringLiteral("-p"), QString::number(p), QStringLiteral("-o"), QStringLiteral("comm=")});
        cm.waitForFinished(2000);
        if (!cm.readAllStandardOutput().trimmed().endsWith("tor")) continue;   // only real tor procs
        ::kill(p, SIGKILL);
        ++reaped;
    }
#endif

    int dirs = 0;   // sweep the leaked torlisten-* dirs
    QDir base(QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/receiver_ui"));
    for (const QString& d : base.entryList(QStringList() << QStringLiteral("torlisten-*"),
                                           QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (QDir(base.filePath(d)).removeRecursively()) ++dirs;
    }

    ensureTorListen();   // fresh listener on a now-free port
    const QString msg = QStringLiteral("killed %1 tor listener(s), cleared %2 dir(s)").arg(reaped).arg(dirs);
    log(msg);
    return msg;
}

QString ReceiverUiBackend::cacheDir() const
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty()) return QString();
    return base + QStringLiteral("/receiver_ui");
}

QString ReceiverUiBackend::directoryTopic() const
{
    return QString::fromLatin1(kDirTopic);
}

void ReceiverUiBackend::log(const QString& line)
{
    qInfo() << "receiver_ui:" << line;
    emit activity(line);
}
