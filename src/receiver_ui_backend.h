#ifndef RECEIVER_UI_PLUGIN_H
#define RECEIVER_UI_PLUGIN_H

#include <QString>
#include <QVariantList>
#include <QHash>
#include <QSet>
#include <QDateTime>
#include "rep_receiver_ui_source.h"      // ReceiverUiSimpleSource (repc from src/receiver_ui.rep)
#include "logos_ui_plugin_context.h"     // LogosUiPluginContext: modules() + onContextReady()

class QTimer;
class QProcess;

// Universal ui_qml backend (#20) — bridges QML (logos.module("receiver_ui")) to the delivery_module
// via modules().delivery_module.*, replacing the legacy LogosAPI/getClient/requestObject/onEvent path.
class ReceiverUiBackend : public ReceiverUiSimpleSource,
                          public LogosUiPluginContext
{
public:
    explicit ReceiverUiBackend(QObject* parent = nullptr);
    ~ReceiverUiBackend() override;

    // .rep SLOTs (all return "" on success, else an error string)
    QString startDiscovery() override;
    QString stopDiscovery() override;
    QString addTopic(QString topic) override;
    QString addPrivateStream(QString title, QString pass) override;   // #69 hash(Title+Pass) topic + decrypt with Pass
    QString pinStation(QString pubkey) override;     // #14 pin/unpin a verified station by identity
    QString unpinStation(QString pubkey) override;
    QString play(QString streamUrl, QString stationName) override;
    QString prewarm(QString streamUrl) override;   // #26/#30 spawn the listener Tor early on select/discovery
    QString stopPlayback() override;
    QString setBuffer(int sec) override;
    QString setCacheHidden(bool on) override;
    QString clearCache() override;
    QString killTorListeners() override;   // #52 reap leaked torlisten-* tor daemons + free their SOCKS ports
    QString checkDeps() override;          // #55 re-run playback-helper detection → refresh depsJson

protected:
    // Fires once modules() is wired — subscribe to delivery events + kick discovery (was initLogos).
    void onContextReady() override;

private:
    struct Station {
        QString name;
        QString host;
        QString streamUrl;
        QString privacy;
        QString topic;
        QString nowPlaying;   // #40 current show/track from the announce (may be empty)
        QString description;  // station description — shown when there's no now-playing metadata
        QString pubkey;       // #13 verified station identity ("" = unverified / anonymous v:1)
        QString fingerprint;  // #13 3-word PGP fingerprint of pubkey (for display + pin)
        QString keySource;    // #4 "keycard" | "autogen" (from the signed announce) — drives the display
        bool    verified = false;
        qint64  lastSeenMs = 0;
        qint64  startedAt = 0;  // #112 from the SIGNED announce: (startedAt, seq) orders announces per station
        qint64  seq = 0;
        QString path;           // #114 stream path from the signed announce (part of the station's identity)
    };

    void wireDeliveryEvents();                       // subscribe to delivery events AFTER createNode (reentrancy)
    void ingestAnnounce(const QVariant& payload);   // robust base64/utf8 decode → JSON → registry
    void pruneStations();                            // drop stations past the TTL
    void publishStations();                          // rebuild stationsJson PROP from m_stations
    void publishPinned();                            // #14 rebuild pinnedJson (online = live station w/ same pubkey)
    void loadPins();                                 // #14 restore pinned set from QSettings
    void savePins();                                 // #14 persist pinned set to QSettings
    bool subscribeTopic(const QString& topic);
    void publishDeps();   // #55 detect tor/ffplay + torsocks(Linux)/privoxy(mac) on PATH → depsJson
    QString bundledBin(const QString& name) const;                 // #75 <moduleDir>/bin/<name> if present+exec, else ""
    QString resolveBin(const QString& name, const char* envVar) const;  // #75 override → bundled → PATH
    QString directoryTopic() const;
    QString cacheDir() const;
    void log(const QString& line);

    // playback (ported from radio-basecamp's proven listener half)
    void killPlayer();
    QString startFfplay();
    void    retryOrStopPlayback(qint64 ranMs);   // ffplay self-exited: reap Tor + retry, or give up (#12)
    void    onNoAudioWatchdog();                 // ffplay running but silent → reap Tor + retry (#23)
    void    reapOrphans();              // #84/#51/#10/#2 startup: SIGKILL orphaned (PPid==1) leaked tor listener + ffplay
    QString ensureTorListen();          // spawn a listener tor (SocksPort) for .onion playback
    void    killTorListen();
    QString ensurePlaybackProxy();      // #7 macOS: privoxy HTTP→SOCKS bridge (torsocks is SIP-blocked on mac)
    void    killPlaybackProxy();
    void    pollTorStatus();            // #37 parse tor.log bootstrap % → torStatus PROP
    bool    startTorProc(QString& dirOut, const QString& cfg, int socksPort, QString& errOut);

    QString         m_moduleDir;   // #75 …/plugins/receiver_ui (from /proc/self/maps) → bundledBin() base
    bool            m_eventsWired = false;
    QTimer*         m_pruneTimer = nullptr;

    QProcess*     m_player    = nullptr;
    QProcess*     m_torListen = nullptr;
    QString       m_torListenDir;
    QString       m_playingUrl;
    int           m_listenSocksPort = 0;
    QProcess*     m_playProxy = nullptr;   // #7 macOS privoxy bridge (SOCKS→HTTP for ffplay)
    QString       m_playProxyDir;
    int           m_playProxyPort = 0;
    qint64        m_playStartMs = 0;    // when the current ffplay started (retry timing, #12)
    int           m_playAttempt = 0;    // consecutive auto-retries for the current station (#12)
    QTimer*       m_torPoll     = nullptr;  // #37 polls tor.log for the bootstrap % → torStatus
    QTimer*       m_watchdog    = nullptr;  // #23 no-audio watchdog (single-shot per play attempt)
    bool          m_audioFlowing = false;   // #23 ffplay emitted decode stats → real audio is flowing
    int           m_reapCount   = 0;        // #23 how many times we've reaped the listener Tor this play

    QHash<QString, Station> m_stations;   // keyed by stationKey(): signed → topic|pubkey|path, unsigned → topic|name
    // #114 newest (startedAt, seq) seen per signed station (pubkey|path). Outlives the 45 s TTL, so a replayed
    // old announce can't resurrect a station or an old NAME after its entry expired.
    QHash<QString, QPair<qint64, qint64>> m_highWater;
    bool m_resubscribedOnConnect = false;   // #116 renew subscriptions once the node first reports Connected
    QSet<QString> m_subscribed;

    // #69 private streams — a derived hash(Title+Pass) topic we subscribed to, with the AEAD key +
    // topic segment to decrypt its announces. Keyed by derived topic; ingestAnnounce tries these keys
    // against any encrypted envelope (the AEAD tag identifies the right one). Pass/key kept in memory only.
    struct PrivStream { QString seg; QByteArray key; };
    QHash<QString, PrivStream> m_privStreams;

    // #14 pinned stations — keyed by station pubkey; meta = last-known {name,topic,streamUrl,privacy,fingerprint}
    // so a pin survives reload + shows offline with its remembered name until the same pubkey reappears.
    QHash<QString, QJsonObject> m_pinnedMeta;
};

#endif // RECEIVER_UI_PLUGIN_H
