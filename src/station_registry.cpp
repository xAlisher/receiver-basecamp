#include "station_registry.h"
#include "station_identity.h"

#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>

namespace {
bool isOnionUrl(const QString& url) { return QUrl(url).host().endsWith(QLatin1String(".onion")); }
}

StationRegistry::Result StationRegistry::ingest(const QJsonObject& o, Source source, qint64 nowMs)
{
    Result r;
    const QString name = o.value(QStringLiteral("name")).toString();
    if (name.isEmpty()) {
        r.reason = QStringLiteral("no name field (keys=[%1])").arg(QStringList(o.keys()).join(QLatin1Char(',')));
        return r;
    }

    Station s;
    s.name      = name;
    s.host      = o.value(QStringLiteral("hostLabel")).toString();
    s.streamUrl = o.value(QStringLiteral("streamUrl")).toString();
    // Detect onion from the stream URL (the announce doesn't carry a privacy field) so the UI shows
    // "IP hidden by Tor" instead of the "anonymous" host label. Falls back to any announced privacy.
    s.privacy   = isOnionUrl(s.streamUrl) ? QStringLiteral("onion") : o.value(QStringLiteral("privacy")).toString();
    s.topic     = o.value(QStringLiteral("announceTopic")).toString();
    // #40 now-playing: attacker-controllable announce data, cap length + strip control chars before render
    s.nowPlaying = o.value(QStringLiteral("nowPlaying")).toString()
                     .remove(QRegularExpression(QStringLiteral("[\\x00-\\x1F\\x7F]"))).left(120);
    s.description = o.value(QStringLiteral("description")).toString()
                     .remove(QRegularExpression(QStringLiteral("[\\x00-\\x1F\\x7F]"))).left(200);
    s.lastSeenMs = nowMs;

    // #13 verify station identity. v:2 carries pubkey + sig over the canonical (sig-less) announce bytes;
    // an invalid signature is a forgery/tamper → DROP. v:1 (unsigned) is kept as anonymous/unverified.
    // #118 the same rule for an announce read from this Basecamp's radio_module: local is not trusted more.
    const int ver = o.value(QStringLiteral("v")).toInt(1);
    const QString pubkey = o.value(QStringLiteral("pubkey")).toString();
    const QString sig    = o.value(QStringLiteral("sig")).toString();
    if (ver >= 2 && !pubkey.isEmpty() && !sig.isEmpty()) {
        QJsonObject signedObj = o;
        signedObj.remove(QStringLiteral("sig"));
        const QByteArray canon = QJsonDocument(signedObj).toJson(QJsonDocument::Compact);
        if (!StationIdentity::verify(pubkey, sig, canon)) {
            r.reason = QStringLiteral("BAD SIGNATURE for \"%1\" v=%2 pubkey=%3… canon=%4B")
                           .arg(s.name).arg(ver).arg(pubkey.left(16)).arg(canon.size());
            return r;
        }
        // #112 drop replays. Old announces (validly signed, minutes old) get re-gossiped once the relay's
        // duplicate cache has forgotten them; taking the last-arrived one made now-playing flip every second
        // between the current and earlier tracks. seq/startedAt are inside the verified bytes, so ordering
        // can't be forged without the key. A Booth restart gets a new startedAt, so seq starting over is fine.
        s.startedAt = signedObj.value(QStringLiteral("startedAt")).toVariant().toLongLong();
        s.seq       = signedObj.value(QStringLiteral("seq")).toVariant().toLongLong();
        // #114 compare against a per-station HIGH-WATER mark (pubkey + stream path), not the current list entry:
        // the entry is pruned after the TTL and is keyed by name, so a replayed announce from an earlier session
        // (e.g. before a rename) arrived "new" and brought the old name back every few minutes.
        // #118 a Local read may equal the mark: Booth returns its latest announce on every poll.
        const QString hwKey = pubkey + QLatin1Char('|') + signedObj.value(QStringLiteral("path")).toString();
        const auto hw = m_highWater.constFind(hwKey);
        if (hw != m_highWater.constEnd() && s.seq > 0) {
            const bool older = s.startedAt < hw->first || (s.startedAt == hw->first && s.seq < hw->second);
            const bool same  = s.startedAt == hw->first && s.seq == hw->second;
            if (older || (same && source == Source::Network)) {
                r.reason = QStringLiteral("stale/replayed announce for \"%1\" seq=%2 startedAt=%3 (have %4/%5)")
                               .arg(s.name).arg(s.seq).arg(s.startedAt).arg(hw->second).arg(hw->first);
                return r;
            }
        }
        if (m_highWater.size() > 2000) m_highWater.clear();   // bound memory; a reset only re-learns order
        m_highWater.insert(hwKey, qMakePair(s.startedAt, s.seq));
        s.path        = signedObj.value(QStringLiteral("path")).toString();
        s.pubkey      = pubkey;
        s.fingerprint = StationIdentity::fingerprint(pubkey);
        s.keySource   = signedObj.value(QStringLiteral("keySource")).toString();  // #4 inside the verified bytes
        s.verified    = true;
    }

    // #114 a signed station is its key + stream path, not its name: renaming it replaces the entry instead
    // of leaving the old name listed next to the new one. #118 the same key dedups the local and network copies.
    const QString key = (s.verified && !s.pubkey.isEmpty())
        ? s.topic + QStringLiteral("|pk:") + s.pubkey + QLatin1Char('|') + s.path
        : s.topic + QLatin1Char('|') + s.name;
    const auto prev = m_stations.constFind(key);
    r.isNew = prev == m_stations.constEnd();
    if (!r.isNew) r.previousName = prev->name;
    // #118 once this Basecamp's Booth vouched for the station it stays marked as ours while it is listed,
    // even when a network copy refreshes it.
    s.local = source == Source::Local || (!r.isNew && prev->local);
    m_stations.insert(key, s);
    r.accepted = true;
    r.key = key;
    return r;
}

bool StationRegistry::removeLocal()
{
    bool changed = false;
    for (auto it = m_stations.begin(); it != m_stations.end(); ) {
        if (it.value().local) { it = m_stations.erase(it); changed = true; }
        else ++it;
    }
    return changed;
}

bool StationRegistry::prune(qint64 nowMs, qint64 ttlMs)
{
    bool changed = false;
    for (auto it = m_stations.begin(); it != m_stations.end(); ) {
        if (nowMs - it.value().lastSeenMs > ttlMs) { it = m_stations.erase(it); changed = true; }
        else ++it;
    }
    return changed;
}

LocalAnnounce::Reply LocalAnnounce::parse(bool callOk, const QString& reply, QJsonObject& announceOut)
{
    announceOut = QJsonObject();
    if (!callOk) return Reply::Unavailable;
    const QJsonObject o = QJsonDocument::fromJson(reply.toUtf8()).object();
    if (!o.value(QStringLiteral("ok")).toBool() || !o.value(QStringLiteral("announce")).isString())
        return Reply::Unavailable;
    const QString a = o.value(QStringLiteral("announce")).toString();
    if (a.isEmpty()) return Reply::NotBroadcasting;
    const QJsonDocument d = QJsonDocument::fromJson(a.toUtf8());
    if (!d.isObject()) return Reply::Unavailable;
    announceOut = d.object();
    return Reply::Announce;
}
