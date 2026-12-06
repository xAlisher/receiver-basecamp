// #118 Headless test of the station registry + the radio_module.getLocalAnnounce reply parser.
// Compiles src/station_registry.cpp + src/station_identity.cpp directly against Qt Core + secp256k1;
// no Basecamp load. Covers the local (same-Basecamp Booth) station: listed, deduplicated with a network
// copy, removed when Booth stops, an older radio_module without the method, and a bad signature refused.
// Plus the network rules it shares (#112 replay drop) so the extraction from the backend can't regress them.
//
// Build+run: tests/run-registry-test.sh
#include "../src/station_registry.h"
#include "../src/station_identity.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

static int fails = 0;
static void check(const char* name, bool ok)
{
    printf("  %-66s %s\n", name, ok ? "OK" : "FAIL");
    if (!ok) ++fails;
}

static const char* kTopic = "/radio-basecamp/1/directory/json";

// Sign an announce exactly like radio_module's buildAnnouncePayload: v:2, pubkey + keySource inside the
// signed bytes, sig over the compact JSON without "sig".
static QJsonObject signedAnnounce(const StationIdentity& id, const QString& name, qint64 startedAt, qint64 seq,
                                  const QString& path = QStringLiteral("abc123"))
{
    QJsonObject a{
        {"v", 2}, {"name", name}, {"host", "booth"}, {"path", path},
        {"streamUrl", "http://192.168.1.5:8888/" + path + "/index.m3u8"}, {"visibility", "public"},
        {"description", "test station"}, {"startedAt", startedAt}, {"seq", seq}, {"announceTopic", kTopic},
        {"keySource", "autogen"}, {"pubkey", id.pubkeyHex()}
    };
    a["sig"] = id.signHex(QJsonDocument(a).toJson(QJsonDocument::Compact));
    return a;
}

static QString reply(const QJsonObject& announce)
{
    return QString::fromUtf8(QJsonDocument(QJsonObject{
        {"ok", true}, {"announce", QString::fromUtf8(QJsonDocument(announce).toJson(QJsonDocument::Compact))}})
        .toJson(QJsonDocument::Compact));
}

int main()
{
    using Src = StationRegistry::Source;
    using R = LocalAnnounce::Reply;

    StationIdentity booth, other;
    check("test identities", booth.fromSeckeyHex(QString(64, QLatin1Char('1')))
                             && other.fromSeckeyHex(QString(64, QLatin1Char('2'))));
    qint64 now = 1000000;

    printf("\n  local station listed\n");
    {
        StationRegistry reg;
        QJsonObject a;
        check("parse: Booth reply with an announce → Announce",
              LocalAnnounce::parse(true, reply(signedAnnounce(booth, "My Station", 500, 3)), a) == R::Announce);
        const auto r = reg.ingest(a, Src::Local, now);
        check("local announce accepted + new", r.accepted && r.isNew);
        const Station s = reg.stations().value(r.key);
        check("listed once, marked local, verified", reg.stations().size() == 1 && s.local && s.verified);
        check("same signed announce polled again is a refresh (Booth's seq is stuck)",
              reg.ingest(a, Src::Local, now + 5000).accepted && reg.stations().size() == 1
              && reg.stations().value(r.key).lastSeenMs == now + 5000);
        check("seq 0 (first announce, sends refused) is listed",
              StationRegistry().ingest(signedAnnounce(booth, "Fresh", 600, 0), Src::Local, now).accepted);
    }

    printf("\n  deduplicated with a network copy\n");
    {
        StationRegistry reg;
        const auto l = reg.ingest(signedAnnounce(booth, "My Station", 500, 3), Src::Local, now);
        const auto n = reg.ingest(signedAnnounce(booth, "My Station", 500, 4), Src::Network, now + 1000);
        check("network copy lands on the same key", l.accepted && n.accepted && l.key == n.key && !n.isNew);
        check("one entry, still marked local", reg.stations().size() == 1 && reg.stations().value(l.key).local);
        check("local poll of an older seq after the network copy is dropped (no flip-back)",
              !reg.ingest(signedAnnounce(booth, "My Station", 500, 3), Src::Local, now + 2000).accepted);

        StationRegistry reg2;   // network first, then the local read
        reg2.ingest(signedAnnounce(booth, "My Station", 500, 7), Src::Network, now);
        const auto l2 = reg2.ingest(signedAnnounce(booth, "My Station", 500, 7), Src::Local, now + 1000);
        check("network first, then local with the same seq: one entry, marked local",
              l2.accepted && reg2.stations().size() == 1 && reg2.stations().value(l2.key).local);
        reg2.ingest(signedAnnounce(other, "Their Station", 100, 1), Src::Network, now);
        check("another station from the network is listed next to it, not local",
              reg2.stations().size() == 2 && [&]{
                  for (const Station& s : reg2.stations()) if (s.name == "Their Station") return !s.local;
                  return false; }());
    }

    printf("\n  removed when Booth stops\n");
    {
        StationRegistry reg;
        reg.ingest(signedAnnounce(booth, "My Station", 500, 3), Src::Local, now);
        reg.ingest(signedAnnounce(other, "Their Station", 100, 1), Src::Network, now);
        QJsonObject a;
        check("parse: {ok:true, announce:\"\"} → NotBroadcasting",
              LocalAnnounce::parse(true, "{\"ok\":true,\"announce\":\"\"}", a) == R::NotBroadcasting && a.isEmpty());
        check("removeLocal drops this Basecamp's station", reg.removeLocal());
        check("network station stays", reg.stations().size() == 1
              && reg.stations().constBegin().value().name == "Their Station");
        check("removeLocal with nothing local reports no change", !reg.removeLocal());
        StationRegistry reg3;
        reg3.ingest(signedAnnounce(booth, "My Station", 500, 3), Src::Local, now);
        check("an unrefreshed local station also expires with the TTL", reg3.prune(now + 46000, 45000)
              && reg3.stations().isEmpty());
    }

    printf("\n  older radio_module / no radio_module (fail closed)\n");
    {
        QJsonObject a;
        check("call failed (method missing, module absent) → Unavailable",
              LocalAnnounce::parse(false, QString(), a) == R::Unavailable && a.isEmpty());
        check("empty reply → Unavailable", LocalAnnounce::parse(true, QString(), a) == R::Unavailable);
        check("{ok:false} → Unavailable", LocalAnnounce::parse(true, "{\"ok\":false,\"error\":\"x\"}", a) == R::Unavailable);
        check("announce not a string → Unavailable",
              LocalAnnounce::parse(true, "{\"ok\":true,\"announce\":{\"name\":\"x\"}}", a) == R::Unavailable);
        check("announce not JSON → Unavailable",
              LocalAnnounce::parse(true, "{\"ok\":true,\"announce\":\"not json\"}", a) == R::Unavailable && a.isEmpty());
        check("announce a JSON array → Unavailable",
              LocalAnnounce::parse(true, "{\"ok\":true,\"announce\":\"[1,2]\"}", a) == R::Unavailable);
    }

    printf("\n  bad signature refused (local is not trusted more)\n");
    {
        StationRegistry reg;
        QJsonObject forged = signedAnnounce(booth, "My Station", 500, 3);
        forged["name"] = "Renamed After Signing";
        QJsonObject a;
        check("parse passes the shape through", LocalAnnounce::parse(true, reply(forged), a) == R::Announce);
        const auto r = reg.ingest(a, Src::Local, now);
        check("tampered local announce refused with BAD SIGNATURE",
              !r.accepted && r.reason.startsWith("BAD SIGNATURE") && reg.stations().isEmpty());
        QJsonObject wrongKey = signedAnnounce(booth, "My Station", 500, 3);
        wrongKey["pubkey"] = other.pubkeyHex();   // claims another station's identity
        check("announce signed by one key but claiming another refused",
              !reg.ingest(wrongKey, Src::Local, now).accepted && reg.stations().isEmpty());
        check("announce with no name refused", !reg.ingest(QJsonObject{{"v", 1}}, Src::Local, now).accepted);
    }

    printf("\n  network rules unchanged (#112/#114)\n");
    {
        StationRegistry reg;
        reg.ingest(signedAnnounce(other, "Their Station", 100, 10), Src::Network, now);
        check("network replay of the same seq dropped",
              !reg.ingest(signedAnnounce(other, "Their Station", 100, 10), Src::Network, now).accepted);
        check("network older seq dropped",
              !reg.ingest(signedAnnounce(other, "Their Station", 100, 9), Src::Network, now).accepted);
        const auto ren = reg.ingest(signedAnnounce(other, "Renamed", 100, 11), Src::Network, now);
        check("rename replaces the entry (key = pubkey + path)", ren.accepted && !ren.isNew
              && ren.previousName == "Their Station" && reg.stations().size() == 1);
        check("restart (new startedAt, seq from 0) accepted",
              reg.ingest(signedAnnounce(other, "Renamed", 200, 0), Src::Network, now).accepted);
        const auto v1 = reg.ingest(QJsonObject{{"v", 1}, {"name", "Anon"}, {"announceTopic", kTopic}}, Src::Network, now);
        check("unsigned v:1 kept as unverified", v1.accepted && !reg.stations().value(v1.key).verified);
    }

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "ALL PASSED", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
