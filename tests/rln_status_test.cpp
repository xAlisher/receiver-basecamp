// Unit tests for src/rln_status.*: every answer shape the two rows can get, and the header
// badge they add up to. Run: tests/run-rln-test.sh
// Copied from rln_ui (rln-basecamp v04-status a9d6a1e, tests/rln_status_test.cpp) with the
// Receiver changes (no-node wording, unused Mix) and the badge tests added.
// Fixtures under tests/fixtures are real answers read from a logosctl node on Testnet v0.4
// (delivery_module 0.4.0, rln_module 0.20.0) on 2026-12-06.
#include "rln_status.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QVariantMap>

#include <cstdio>

using namespace rln_status;

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)
#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        const QString _a = (a), _b = (b);                                                  \
        if (_a != _b) {                                                                    \
            std::fprintf(stderr, "FAIL %s:%d: %s\n  got:  %s\n  want: %s\n", __FILE__,     \
                         __LINE__, #a, qPrintable(_a), qPrintable(_b));                    \
            ++failures;                                                                    \
        }                                                                                  \
    } while (0)

static QString fixture(const char* name)
{
    QFile f(QStringLiteral(FIXTURES "/") + QLatin1String(name));
    if (!f.open(QIODevice::ReadOnly)) {
        std::fprintf(stderr, "missing fixture %s\n", name);
        ++failures;
        return {};
    }
    return QString::fromUtf8(f.readAll()).trimmed();
}

static QString kind(const QVariantMap& r) { return r.value(QStringLiteral("kind")).toString(); }
static QString field(const QVariantMap& r, const char* k) { return r.value(QLatin1String(k)).toString(); }

static const QString kPayer = QStringLiteral("5742382a0a0c4e64078f84541e9562110a46fc9ae575daf7fdef9c900d759b0e");

static QString funding(const QString& extra)
{
    return QStringLiteral(R"({"state":"unknown","registry_id":"logos:testnet:r","provisioning":{"step":"awaiting_funding",)"
                          R"("detail":"waiting for %1 to hold 187800000 native","payer":"%1","required":"187800000",)"
                          R"("price":"6000000","fee_reserve":"181800000"%2}})")
        .arg(kPayer, extra);
}

int main()
{
    // --- units, sums, addresses ---
    CHECK_EQ(tokensFromBaseUnits("187800000"), "0.1878");
    CHECK_EQ(tokensFromBaseUnits("1000000000"), "1");
    CHECK_EQ(tokensFromBaseUnits("1500000000"), "1.5");
    CHECK_EQ(tokensFromBaseUnits("0"), "0");
    CHECK_EQ(tokensFromBaseUnits("1"), "0.000000001");
    CHECK_EQ(tokensFromBaseUnits("000187800000"), "0.1878");
    // u128 max: past 2^53, still exact
    CHECK_EQ(tokensFromBaseUnits("340282366920938463463374607431768211455"), "340282366920938463463374607431.768211455");
    CHECK_EQ(tokensFromBaseUnits(""), "");
    CHECK_EQ(tokensFromBaseUnits("-5"), "");
    CHECK_EQ(tokensFromBaseUnits("1.5"), "");
    CHECK_EQ(addDecimal("187800000", "187800000"), "375600000");
    CHECK_EQ(addDecimal("999", "1"), "1000");
    CHECK_EQ(addDecimal("340282366920938463463374607431768211455", "1"), "340282366920938463463374607431768211456");
    CHECK_EQ(addDecimal("12", "x"), "");
    CHECK(isHex64(kPayer));
    CHECK(!isHex64(kPayer.left(63)));
    CHECK(!isHex64(kPayer + "0"));
    CHECK(!isHex64(QStringLiteral("zz") + kPayer.mid(2)));
    // vectors cross-checked with an independent Python base58
    CHECK_EQ(base58FromHex64(kPayer), "6sd2zxevgjWxdFzsqBQQAcFp9ikktmCQUzCjEcJwcknR");
    CHECK_EQ(base58FromHex64(QStringLiteral("0000") + QString("ab").repeated(30)), "11bQ6PnPGdxf4fnoorSn1WM221zEU4AnUHpS8At39vi");
    CHECK_EQ(base58FromHex64("abcd"), "");

    // --- rlnState: scopes come from the node, never from this app ---
    const QJsonObject ready = QJsonDocument::fromJson(fixture("miner-rlnState.json").toUtf8()).object();
    {
        const Scope m = scopeFor(ready, Registry::Messaging);
        CHECK_EQ(m.registryId, "logos:testnet:e72240617cdefc92c4f7ec302bbc0127e74ea426ec5680fcea4ba3058071c834");
        CHECK_EQ(m.rlnIdentifier, "5e269b6a19fce081f5808b13442dcbc3522197638dd38df5a28bc4e55236b977");
        CHECK(m.epochSizeSec == 600);
        const Scope x = scopeFor(ready, Registry::Mix);
        CHECK_EQ(x.registryId, "logos:testnet:2756ac22cb2497e09aed09b7a9ff73d433b70218c9d0226291a1650ac23ea185");
        CHECK(x.epochSizeSec == 10);
        CHECK(rowBeforeQuery(ready, Registry::Messaging, true).isEmpty());
        CHECK(rowBeforeQuery(ready, Registry::Mix, true).isEmpty());
    }
    // not Ready: say why, don't query
    {
        CHECK_EQ(kind(rowBeforeQuery({}, Registry::Messaging, false)), kNotStarted);
        // no node yet: both rows say so
        CHECK_EQ(field(rowBeforeQuery({}, Registry::Messaging, false), "detail"), "The messaging node isn't running yet.");
        CHECK_EQ(field(rowBeforeQuery({}, Registry::Mix, false), "detail"), "The messaging node isn't running yet.");
        CHECK(!rowBeforeQuery({}, Registry::Mix, false).contains("unused"));
        // a stale rlnState from before (or a Disabled one) doesn't override "no node"
        CHECK_EQ(kind(rowBeforeQuery(ready, Registry::Messaging, false)), kNotStarted);
        // once a node exists the same state reads normally
        CHECK(rowBeforeQuery(ready, Registry::Messaging, true).isEmpty());
        const QJsonObject init{{"state", "Initializing"}, {"message", ""}};
        CHECK_EQ(kind(rowBeforeQuery(init, Registry::Messaging, true)), kNotStarted);
        CHECK_EQ(field(rowBeforeQuery(init, Registry::Messaging, true), "detail"), "RLN is starting up.");
        const QJsonObject failed{{"state", "Failed"}, {"message", "no lez sequencer"}};
        CHECK(field(rowBeforeQuery(failed, Registry::Mix, true), "detail").contains("no lez sequencer"));
        const QJsonObject disabled{{"state", "Disabled"}, {"message", ""}};
        CHECK(field(rowBeforeQuery(disabled, Registry::Messaging, true), "detail").contains("without RLN"));
        CHECK_EQ(kind(rowBeforeQuery(QJsonObject{{"state", "Sideways"}}, Registry::Messaging, true)), kUnknown);
        // Ready but no Mix registry named: this node doesn't run Mix
        QJsonObject noMix = ready;
        noMix.remove("mixRegistryId");
        noMix.remove("mixRlnIdentifier");
        CHECK(rowBeforeQuery(noMix, Registry::Messaging, true).isEmpty());
        CHECK_EQ(field(rowBeforeQuery(noMix, Registry::Mix, true), "detail"), "This node doesn't use Mix.");
        CHECK(rowBeforeQuery(noMix, Registry::Mix, true).value("unused").toBool());
        // no relay registry named is not "unused": the relay row is always in use
        QJsonObject noRelay = ready;
        noRelay.remove("registryId");
        CHECK_EQ(kind(rowBeforeQuery(noRelay, Registry::Messaging, true)), kNotStarted);
        CHECK(!rowBeforeQuery(noRelay, Registry::Messaging, true).contains("unused"));
    }

    // --- active (real answers) ---
    {
        const QVariantMap r = rowFromMembership(fixture("miner-messaging-active.json"), 600, 0);
        CHECK_EQ(kind(r), kActive);
        CHECK(r.value("leafIndex").toInt() == 41);
        CHECK(r.value("rateLimit").toInt() == 600);
        CHECK_EQ(field(r, "detail"), "Leaf 41, up to 600 messages per epoch (10 min).");
        const QVariantMap x = rowFromMembership(fixture("miner-mix-active.json"), 10, 0);
        CHECK_EQ(kind(x), kActive);
        CHECK_EQ(field(x, "detail"), "Leaf 17, up to 100 messages per epoch (10 s).");
        // leaf 0 is a real leaf
        CHECK_EQ(field(rowFromMembership(R"({"state":"active","leaf_index":0,"rate_limit":5})", 0, 0), "detail"),
                 "Leaf 0, up to 5 messages per epoch.");
    }

    // --- delegating: looking for an allocator ---
    {
        const QString a = R"({"state":"unknown","provisioning":{"step":"delegating","detail":"asking allocator p at /m"}})";
        const QVariantMap r = rowFromMembership(a, 600, 0);
        CHECK_EQ(kind(r), kAutomatic);
        CHECK_EQ(field(r, "title"), "Getting one automatically");
        CHECK_EQ(field(r, "detail"), "Looking for an allocator that grants one for free.");
        CHECK_EQ(field(rowFromMembership(a, 600, 200), "detail"),
                 "Looking for an allocator that grants one for free. Trying for at least 3 min.");
        CHECK_EQ(field(rowFromMembership(a, 600, 59), "detail"), "Looking for an allocator that grants one for free.");
        CHECK_EQ(field(rowFromMembership(a, 600, 3 * 3600 + 120), "detail"),
                 "Looking for an allocator that grants one for free. Trying for at least 3 h 2 min.");
        CHECK(!rowFromMembership(a, 600, 200).contains("note"));
        const QString withWhy = R"J({"state":"unknown","provisioning":{"step":"delegating","fallback_reason":"discovery: no allocator yet (50 peers)"}})J";
        CHECK_EQ(field(rowFromMembership(withWhy, 600, 0), "note"), "Last try: discovery: no allocator yet (50 peers)");
    }
    // the other automatic steps
    for (const char* step : {"waiting_for_wallet", "registering", "done"}) {
        const QVariantMap r = rowFromMembership(QStringLiteral(R"({"state":"unknown","provisioning":{"step":"%1"}})").arg(step), 600, 0);
        CHECK_EQ(kind(r), kAutomatic);
        CHECK_EQ(field(r, "step"), QString::fromLatin1(step));
    }
    CHECK_EQ(kind(rowFromMembership(R"({"state":"pending","leaf_index":3})", 600, 0)), kAutomatic);

    // --- awaiting_funding: the top-up, from the fields only ---
    {
        const QVariantMap r = rowFromMembership(funding(""), 600, 0);
        CHECK_EQ(kind(r), kTopUp);
        CHECK_EQ(field(r, "payer"), kPayer);
        CHECK_EQ(field(r, "payerAddress"), "6sd2zxevgjWxdFzsqBQQAcFp9ikktmCQUzCjEcJwcknR");
        CHECK_EQ(field(r, "required"), "187800000");
        CHECK_EQ(field(r, "requiredTokens"), "0.1878");
        CHECK_EQ(field(r, "detail"), "Send 0.1878 TestToken to this account to register.");
        CHECK_EQ(field(r, "breakdown"), "0.006 TestToken for the membership plus 0.1818 TestToken kept for fees.");
        CHECK(!r.contains("balanceTokens"));  // no balance read yet: say nothing, don't say 0
        const QVariantMap b = rowFromMembership(funding(R"(,"balance":"0","fallback_reason":"allocation_failed: timeout")"), 600, 0);
        CHECK_EQ(kind(b), kTopUp);
        CHECK(b.contains("balanceTokens"));
        CHECK_EQ(field(b, "balanceTokens"), "0");
        CHECK_EQ(field(b, "note"), "Why not free: allocation_failed: timeout");
        const QVariantMap part = rowFromMembership(funding(R"(,"balance":"50000000")"), 600, 0);
        CHECK_EQ(field(part, "balanceTokens"), "0.05");
        // uppercase hex from the node is the same account
        const QString upper = funding("").replace(kPayer, kPayer.toUpper());
        CHECK_EQ(field(rowFromMembership(upper, 600, 0), "payer"), kPayer);
    }
    // a top-up we can't read shows no address and no amount
    {
        const QString badPayer = funding("").replace(kPayer, QStringLiteral("not-an-account"));
        const QVariantMap r = rowFromMembership(badPayer, 600, 0);
        CHECK_EQ(kind(r), kUnknown);
        CHECK(!r.contains("payer"));
        CHECK(!r.contains("payerAddress"));
        const QString noRequired = R"({"state":"unknown","provisioning":{"step":"awaiting_funding","payer":")" + kPayer + R"("}})";
        CHECK_EQ(kind(rowFromMembership(noRequired, 600, 0)), kUnknown);
        const QString numberRequired = R"({"state":"unknown","provisioning":{"step":"awaiting_funding","payer":")" + kPayer + R"(","required":187800000}})";
        CHECK_EQ(kind(rowFromMembership(numberRequired, 600, 0)), kUnknown);
        CHECK_EQ(kind(rowFromMembership(funding(R"(,"balance":"-1")"), 600, 0)), kUnknown);
        // detail alone is never parsed for numbers
        const QString detailOnly = R"({"state":"unknown","provisioning":{"step":"awaiting_funding","detail":"waiting for )" + kPayer + R"( to hold 187800000 native"}})";
        CHECK_EQ(kind(rowFromMembership(detailOnly, 600, 0)), kUnknown);
    }

    // --- both rows wait on one payer: the total once ---
    {
        const QVariantMap m = rowFromMembership(funding(R"(,"balance":"0")"), 600, 0);
        const QVariantMap x = rowFromMembership(funding(R"(,"balance":"0")"), 10, 0);
        const QVariantMap s = sharedTopUp(m, x);
        CHECK_EQ(field(s, "totalTokens"), "0.3756");
        CHECK_EQ(field(s, "payerAddress"), "6sd2zxevgjWxdFzsqBQQAcFp9ikktmCQUzCjEcJwcknR");
        CHECK_EQ(field(s, "balanceTokens"), "0");
        const QString other = QString("ab").repeated(32);
        const QVariantMap y = rowFromMembership(funding("").replace(kPayer, other), 10, 0);
        CHECK(sharedTopUp(m, y).isEmpty());  // different payers: each row on its own
        CHECK(sharedTopUp(m, rowFromMembership(fixture("miner-mix-active.json"), 10, 0)).isEmpty());
    }

    // --- refused and failed: the reason from the fields ---
    {
        const QVariantMap r = rowFromMembership(R"({"state":"unknown","provisioning":{"step":"refused","detail":"registry full"}})", 600, 0);
        CHECK_EQ(kind(r), kRefused);
        CHECK_EQ(field(r, "detail"), "registry full");
        const QVariantMap w = rowFromMembership(R"({"state":"unknown","provisioning":{"step":"refused","fallback_reason":"allocation_failed: denied"}})", 600, 0);
        CHECK_EQ(field(w, "detail"), "allocation_failed: denied");
        CHECK_EQ(field(rowFromMembership(R"({"state":"unknown","provisioning":{"step":"refused"}})", 600, 0), "detail"),
                 "The node stopped trying and gave no reason.");
        const QVariantMap f = rowFromMembership(R"({"state":"failed","failed_reason":"nonce too low","retryable":true})", 600, 0);
        CHECK_EQ(kind(f), kRefused);
        CHECK_EQ(field(f, "title"), "Registration failed");
        CHECK_EQ(field(f, "detail"), "nonce too low");
        CHECK_EQ(kind(rowFromMembership(R"({"state":"expired"})", 600, 0)), kRefused);
        CHECK_EQ(kind(rowFromMembership(R"({"state":"erased"})", 600, 0)), kRefused);
        CHECK_EQ(field(rowFromMembership(R"({"state":"erased","leaf_index":22,"failed_reason":"removed_from_registry"})", 10, 0), "detail"),
                 "This membership was removed. Reason: removed_from_registry");
    }

    // --- unknown shapes ---
    {
        CHECK_EQ(kind(rowFromMembership("", 600, 0)), kUnknown);
        CHECK_EQ(kind(rowFromMembership("not json", 600, 0)), kUnknown);
        CHECK_EQ(kind(rowFromMembership("[1,2]", 600, 0)), kUnknown);
        CHECK_EQ(kind(rowFromMembership(R"({"state":"sideways"})", 600, 0)), kUnknown);
        CHECK_EQ(kind(rowFromMembership(R"({"state":"unknown","provisioning":{"step":"teleporting"}})", 600, 0)), kUnknown);
        // no provisioning: no membership and none coming (what the Mix row showed on 2026-12-06)
        const QVariantMap n = rowFromMembership(R"({"state":"unknown","registry_id":"logos:testnet:m"})", 10, 0);
        CHECK_EQ(kind(n), kNotStarted);
        CHECK_EQ(field(n, "title"), "No membership");
        // in-band errors: not_ready is "starting", the rest unknown with the kind
        CHECK_EQ(kind(rowFromMembership(R"({"error":{"class":"not_ready","kind":"locked"}})", 600, 0)), kNotStarted);
        const QVariantMap e = rowFromMembership(R"({"error":{"class":"permanent","kind":"ambiguous_selection"}})", 600, 0);
        CHECK_EQ(kind(e), kUnknown);
        CHECK(field(e, "detail").contains("ambiguous_selection"));
    }

    // --- the header badge: worst row in use wins; active only when every row in use is ---
    {
        auto st = [](const QVariantMap& a, const QVariantMap& b) { return field(badge(a, b), "state"); };
        auto lb = [](const QVariantMap& a, const QVariantMap& b) { return field(badge(a, b), "label"); };
        const QVariantMap active = rowFromMembership(fixture("miner-messaging-active.json"), 600, 0);
        const QVariantMap mixActive = rowFromMembership(fixture("miner-mix-active.json"), 10, 0);
        const QVariantMap delegating = rowFromMembership(
            R"J({"state":"unknown","provisioning":{"step":"delegating","fallback_reason":"discovery: no allocator yet"}})J", 600, 400);
        const QVariantMap registering = rowFromMembership(R"({"state":"unknown","provisioning":{"step":"registering"}})", 600, 0);
        const QVariantMap pending = rowFromMembership(R"({"state":"pending"})", 600, 0);
        const QVariantMap wallet = rowFromMembership(R"({"state":"unknown","provisioning":{"step":"waiting_for_wallet"}})", 600, 0);
        const QVariantMap topUp = rowFromMembership(funding(R"(,"balance":"0")"), 600, 0);
        const QVariantMap refused = rowFromMembership(R"({"state":"failed","failed_reason":"nonce too low"})", 600, 0);
        const QVariantMap unreadable = rowFromMembership("not json", 600, 0);
        const QVariantMap none = rowFromMembership(R"({"state":"unknown","registry_id":"logos:testnet:m"})", 10, 0);
        const QVariantMap noNode = rowBeforeQuery({}, Registry::Messaging, false);
        QJsonObject noMixState = QJsonDocument::fromJson(fixture("miner-rlnState.json").toUtf8()).object();
        noMixState.remove("mixRegistryId");
        const QVariantMap mixUnused = rowBeforeQuery(noMixState, Registry::Mix, true);

        CHECK_EQ(st(active, mixActive), "active");
        CHECK_EQ(lb(active, mixActive), QString::fromUtf8("RLN ✓"));
        // a Mix the node doesn't use doesn't hold the badge back, and doesn't make it green alone
        CHECK_EQ(st(active, mixUnused), "active");
        CHECK_EQ(st(delegating, mixUnused), "allocator");
        // the allocator search, from either row
        CHECK_EQ(st(delegating, mixActive), "allocator");
        CHECK_EQ(st(active, delegating), "allocator");
        CHECK_EQ(lb(active, delegating), "RLN: finding allocator");
        // past the allocator but not active yet
        CHECK_EQ(st(registering, mixActive), "registering");
        CHECK_EQ(st(active, pending), "registering");
        CHECK_EQ(st(wallet, active), "registering");
        CHECK_EQ(st(delegating, registering), "allocator");
        // waiting for funds beats everything else: it's the one the person can act on
        CHECK_EQ(st(topUp, delegating), "funds");
        CHECK_EQ(st(active, topUp), "funds");
        CHECK_EQ(lb(active, topUp), "RLN: needs funds");
        CHECK_EQ(st(refused, delegating), "refused");
        CHECK_EQ(st(topUp, refused), "funds");
        // G2: no answer, an unreadable answer or a failed call never reads as active
        CHECK_EQ(st({}, mixActive), "checking");
        CHECK_EQ(st(active, {}), "checking");
        CHECK_EQ(lb({}, {}), "RLN: checking");
        CHECK_EQ(st(unreadable, mixActive), "unknown");
        CHECK_EQ(st(active, unreadable), "unknown");
        CHECK_EQ(lb(unreadable, mixActive), "RLN: can't check");
        CHECK_EQ(st(QVariantMap{{"kind", "sideways"}}, mixActive), "unknown");
        // an "unused" flag on the relay row is ignored: the relay row always counts
        QVariantMap relayUnused = noNode;
        relayUnused.insert("unused", true);
        CHECK_EQ(st(relayUnused, mixActive), "none");
        // nothing there: none
        CHECK_EQ(st(noNode, rowBeforeQuery({}, Registry::Mix, false)), "none");
        CHECK_EQ(lb(noNode, noNode), "RLN: none");
        CHECK_EQ(st(none, active), "none");
        // Relay active, Mix with none and none coming: relay only, not "none" and not active
        CHECK_EQ(st(active, none), "relayOnly");
        CHECK_EQ(lb(active, none), "RLN: relay only");
        CHECK_EQ(st(active, noNode), "relayOnly");
        CHECK_EQ(st(delegating, none), "allocator");
        CHECK_EQ(st(none, delegating), "allocator");
    }

    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("rln_status: all checks passed\n");
    return 0;
}
