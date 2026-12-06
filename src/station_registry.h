#ifndef STATION_REGISTRY_H
#define STATION_REGISTRY_H

#include <QHash>
#include <QJsonObject>
#include <QPair>
#include <QString>

// The live station list, split out of the backend so its rules are unit-testable (tests/registry_test.cpp).
// Holds verification (#13), replay ordering (#112/#114), the station key (#114) and the TTL (#11).
// Announces arrive from two places: the delivery network, and (#118) the radio_module of THIS Basecamp,
// which shares our delivery node; a node never receives its own sends, so Booth's announce never reaches
// us over the network. Both go through the same checks; a local copy is not trusted more.

struct Station {
    QString name;
    QString host;
    QString streamUrl;
    QString privacy;
    QString topic;
    QString nowPlaying;   // #40 current show/track from the announce (may be empty)
    QString description;  // station description, shown when there's no now-playing metadata
    QString pubkey;       // #13 verified station identity ("" = unverified / anonymous v:1)
    QString fingerprint;  // #13 3-word PGP fingerprint of pubkey (for display + pin)
    QString keySource;    // #4 "keycard" | "autogen" (from the signed announce), drives the display
    bool    verified = false;
    bool    local = false;  // #118 broadcast by the Booth of this Basecamp (read from radio_module directly)
    qint64  lastSeenMs = 0;
    qint64  startedAt = 0;  // #112 from the SIGNED announce: (startedAt, seq) orders announces per station
    qint64  seq = 0;
    QString path;           // #114 stream path from the signed announce (part of the station's identity)
};

class StationRegistry {
public:
    enum class Source { Network, Local };

    struct Result {
        bool    accepted = false;
        bool    isNew = false;     // accepted and not listed before
        QString reason;            // why it was dropped (accepted == false)
        QString key;               // the station's registry key (accepted == true)
        QString previousName;      // name before this announce, when the station was already listed
    };

    // Verify + order + insert one decoded (plaintext) announce. An invalid signature, a stale/replayed
    // announce or a missing name is refused with a reason. A Local announce may repeat the newest
    // (startedAt, seq) we hold: Booth keeps returning its last announce between heartbeats, and while its
    // sends are refused its seq doesn't advance.
    Result ingest(const QJsonObject& announce, Source source, qint64 nowMs);

    // #118 Booth stopped (or this Basecamp has no Booth that answers): drop the stations it put there.
    // A network copy of the same station is also dropped; it would be gone in one TTL anyway.
    bool removeLocal();

    // Drop stations past the TTL. Returns true when anything was removed.
    bool prune(qint64 nowMs, qint64 ttlMs);

    const QHash<QString, Station>& stations() const { return m_stations; }

private:
    QHash<QString, Station> m_stations;   // keyed by stationKey: signed → topic|pk:pubkey|path, unsigned → topic|name
    // #114 newest (startedAt, seq) seen per signed station (pubkey|path). Outlives the TTL, so a replayed
    // old announce can't resurrect a station or an old NAME after its entry expired.
    QHash<QString, QPair<qint64, qint64>> m_highWater;
};

// #118 The reply of radio_module.getLocalAnnounce(): {ok:true, announce:"<announce JSON>"|""}.
namespace LocalAnnounce {
enum class Reply {
    Announce,          // a station announce to ingest (in `announceOut`)
    NotBroadcasting,   // radio_module answered: nothing on air
    Unavailable,       // no answer we can use: no radio_module, an older one without the method, a timeout,
                       // or a reply that isn't the agreed shape. Treated as "no local station" (fail closed).
};
Reply parse(bool callOk, const QString& reply, QJsonObject& announceOut);
}

#endif // STATION_REGISTRY_H
