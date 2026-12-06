import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes

import Logos.Theme      // logos-design-system (native on RC3+ Basecamp) — skill: logos-design-system-adoption
import Logos.Controls   // LogosText / LogosButton / LogosBadge / LogosSlider / LogosSwitch / LogosTextField
import Logos.Icons      // rln-badge: LogosIcons.close for the RLN panel

// Receiver — discover & listen to decentralized Logos radio broadcasts (listen-only).
// Binds to its C++ backend (a Qt Remote Objects source) via logos.module("receiver_ui"):
//   PROPs read directly (backend.nodeReady), SIGNALs via Connections, SLOTs called directly.
Item {
    id: root
    anchors.fill: parent

    // #14 monochrome vector pin (Lucide "pin") — stroke follows iconColor; no image plugin needed.
    // Paths live in a 24×24 space; the inner Shape is scaled to fill, the outer Item carries the click.
    component PinIcon: Item {
        id: pin
        property color iconColor: root.textMuted
        implicitWidth: 16; implicitHeight: 16
        Shape {
            anchors.fill: parent
            transform: Scale { xScale: pin.width / 24; yScale: pin.height / 24 }
            ShapePath {
                strokeColor: pin.iconColor; strokeWidth: 2; fillColor: "transparent"
                capStyle: ShapePath.RoundCap; joinStyle: ShapePath.RoundJoin
                PathSvg { path: "M12 17v5" }
            }
            ShapePath {
                strokeColor: pin.iconColor; strokeWidth: 2; fillColor: "transparent"
                capStyle: ShapePath.RoundCap; joinStyle: ShapePath.RoundJoin
                PathSvg { path: "M9 10.76a2 2 0 0 1-1.11 1.79l-1.78.9A2 2 0 0 0 5 15.24V16a1 1 0 0 0 1 1h12a1 1 0 0 0 1-1v-.76a2 2 0 0 0-1.11-1.79l-1.78-.9A2 2 0 0 1 15 10.76V7a1 1 0 0 1 1-1 2 2 0 0 0 0-4H8a2 2 0 0 0 0 4 1 1 0 0 1 1 1z" }
            }
        }
    }
    // Lucide "play" — rounded triangle. filled=true → solid (button affordance); else outline.
    component PlayIcon: Item {
        id: pl
        property color iconColor: root.textMuted
        property bool filled: false
        implicitWidth: 14; implicitHeight: 14
        Shape {
            anchors.fill: parent
            transform: Scale { xScale: pl.width / 24; yScale: pl.height / 24 }
            ShapePath {
                strokeColor: pl.iconColor; strokeWidth: 2; fillColor: pl.filled ? pl.iconColor : "transparent"
                capStyle: ShapePath.RoundCap; joinStyle: ShapePath.RoundJoin
                PathSvg { path: "M5 5a2 2 0 0 1 3.008-1.728l11.997 6.998a2 2 0 0 1 .003 3.458l-12 7A2 2 0 0 1 5 19z" }
            }
        }
    }
    // Lucide "square" — the stop control. Filled + rounded (same style as the filled play).
    component StopIcon: Item {
        id: sq
        property color iconColor: root.textMuted
        implicitWidth: 14; implicitHeight: 14
        Shape {
            anchors.fill: parent
            transform: Scale { xScale: sq.width / 24; yScale: sq.height / 24 }
            ShapePath {
                strokeColor: sq.iconColor; strokeWidth: 2; fillColor: sq.iconColor
                capStyle: ShapePath.RoundCap; joinStyle: ShapePath.RoundJoin
                PathSvg { path: "M6.5 4h11a2.5 2.5 0 0 1 2.5 2.5v11a2.5 2.5 0 0 1-2.5 2.5h-11A2.5 2.5 0 0 1 4 17.5v-11A2.5 2.5 0 0 1 6.5 4z" }
            }
        }
    }

    readonly property var backend: (typeof logos !== "undefined" && logos.module)
                                   ? logos.module("receiver_ui") : null

    // ── palette aliases — semantic Theme tokens, no hardcoded hex (skill: logos-design-system-adoption) ──
    readonly property color bgPrimary:    Theme.palette.background
    readonly property color bgSecondary:  Theme.palette.backgroundSecondary
    readonly property color bgActive:     Theme.palette.surface
    readonly property color borderColor:  Theme.palette.borderHairline
    readonly property color textPrimary:  Theme.palette.text
    readonly property color textSecondary:Theme.palette.textSecondary
    readonly property color textMuted:    Theme.palette.textMuted
    readonly property color accent:       Theme.palette.primary
    readonly property color ok:           Theme.palette.success
    readonly property color standby:      Theme.palette.warning          // partial/connecting amber
    readonly property color rowBase:      Theme.palette.surfaceRecessed  // recessed row inset inside the panel
    // Monospace family for code-like values (topics, buffer read-out, activity trace). The design system
    // ships no mono token, so keep the generic family here — Qt maps it to the platform fixed-pitch font.
    readonly property string monoFont:    "monospace"

    property bool settingsOpen: false
    property bool rlnOpen: false      // rln-badge: RLN detail panel, opened by tapping the RLN badge
    property var  events: []

    // #9 true play-state, DERIVED from the backend (never a timer):
    //   connecting = Tor rendezvous, no bytes yet · caching = bytes arriving (aq>0) · playing = audio out (clock)
    readonly property string playPhase:
        (!backend || backend.nowPlaying.length === 0) ? "idle"
        : backend.playbackLive ? "playing"
        : backend.buffering    ? "caching"
        : "connecting"
    readonly property color cachingYellow: Theme.palette.warning
    // #35 self-match-safe reap for an orphaned stream — the [n]/[c] brackets stop the pattern from matching
    // the shell that runs it, while still matching the receiver's Tor (receiver_ui/torlisten) + ffplay (cookieCheck).
    readonly property string reapCmd: "pkill -f 'receiver_ui/torliste[n]|ffplay.*cookieChe[c]k'"

    // #32 player-bar line 2 while connecting: reassurance messages (Tor/p2p/patience), SHUFFLED —
    // a shuffle-bag so each shows once per pass in random order, then re-shuffles (no repeats within a pass).
    property int connectMsgIndex: 0
    property string loadingDots: ""   // #5 animated "…" for the loading block
    Timer {
        running: root.playPhase === "connecting" || root.playPhase === "caching"
        interval: 400; repeat: true
        onRunningChanged: if (!running) root.loadingDots = ""
        onTriggered: root.loadingDots = root.loadingDots.length >= 3 ? "" : root.loadingDots + "."
    }
    property var msgBag: []
    property int msgBagPos: 0
    function reshuffleMsgs() {
        var a = []
        for (var i = 0; i < root.connectMsgs.length; i++) a.push(i)
        for (var j = a.length - 1; j > 0; j--) {          // Fisher–Yates
            var k = Math.floor(Math.random() * (j + 1))
            var t = a[j]; a[j] = a[k]; a[k] = t
        }
        root.msgBag = a; root.msgBagPos = 0
        if (a.length) root.connectMsgIndex = a[0]
    }
    function nextMsg() {
        root.msgBagPos = root.msgBagPos + 1
        if (root.msgBagPos >= root.msgBag.length) reshuffleMsgs()   // full pass done → re-shuffle
        else root.connectMsgIndex = root.msgBag[root.msgBagPos]
    }
    readonly property var connectMsgs: [
        // — the vibe: patience over an onion connection —
        "Tor connection can be slow — that's what protects the streamer's privacy.",
        "Connecting, hang loose.",
        "The only good system is a sound system.",
        "Radio waves are owned by governments — that's why we went p2p.",
        "No central server means decentralisation (and patience while we connect).",
        "Routing through onion layers — three hops for your anonymity.",
        "No middlemen, no ads, no logs — just the signal.",
        "Building a circuit through volunteers' relays worldwide.",
        "Slow radio is free radio.",
        "Nobody knows who's listening. Not even us. That's the point.",
        "Can't be deplatformed if there's no platform.",
        "Handshaking with the hidden service.",
        "Patience is a small price for a station no one can shut down.",
        "The evolution will not be centralised.",
        // — this module's lineage —
        "This module is inspired by “Farewell to Westphalia”, by Jarrad Hope & Peter Ludlow.",
        "Farewell to Westphalia: exit the nation-state, enter the network.",
        "“Exit is culture.” — Alisher Sherali",
        // — the OG cypherpunks —
        "“Cypherpunks write code.” — Eric Hughes",
        "“Privacy is necessary for an open society in the electronic age.” — Eric Hughes",
        "“We must defend our own privacy if we expect to have any.” — Eric Hughes",
        "“Encryption is fundamentally a private act.” — Eric Hughes",
        "“Privacy in an open society requires anonymous transaction systems.” — Eric Hughes",
        "“The Net interprets censorship as damage and routes around it.” — John Gilmore",
        "“A specter is haunting the modern world — the specter of crypto anarchy.” — Timothy May",
        "“Arise, you have nothing to lose but your barbed wire fences!” — Timothy May",
        "“Cryptography is the ultimate form of non-violent direct action.” — Julian Assange",
        "“The universe believes in encryption.” — Julian Assange",
        "“If privacy is outlawed, only outlaws will have privacy.” — Phil Zimmermann",
        "“Trusted third parties are security holes.” — Nick Szabo",
        "“Privacy is normal? It sounds so boring and dull. No, privacy is exceptional. It's special.” — Amir Taaki"
    ]
    // #32 player-bar line 2 while playing: the station's host label + privacy (matches the list row)
    // #32 secondary line for a station (shared by the list row AND the player bar):
    //   onion → "Anonymous over Tor" (or "<host> over Tor"); otherwise "<host> · <privacy>".
    // #13/#24 secondary line. onion → "IP hidden by Tor" (a persistent fingerprint makes a station
    // pseudonymous, not anonymous, so this is the honest framing); append " · <pgp words>" when the
    // announce is signed + verified. Direct → "<host> · <privacy>" + the words when verified.
    // #118 local = broadcast by the Booth of THIS Basecamp (read from radio_module, not the network).
    function hostLine(host, privacy, fingerprint, keySource, local) {
        var fp = (fingerprint && fingerprint.length) ? " · " + fingerprint : ""
        var onion = (privacy || "").toLowerCase() === "onion"
        if (local)                                   // #118 "This Basecamp" stands in for the host label
            return "This Basecamp" + (onion ? " · IP hidden by Tor" : "") + fp
        if (onion)
            return "IP hidden by Tor" + fp        // all Tor stations: "IP hidden by Tor · <fingerprint>"
        var h = (host && host.length) ? host : "anonymous"
        return h + (privacy ? " · " + privacy : "") + fp
    }
    function playingHostLine() {
        var ss = root.stations()
        for (var i = 0; i < ss.length; i++)
            if (ss[i].name === root.nowPlaying) return root.hostLine(ss[i].host, ss[i].privacy, ss[i].fingerprint, ss[i].keySource, ss[i].local)
        return "IP hidden by Tor"
    }
    // #40 current show of the station we're playing (for the player bar)
    function playingNowText() {
        var ss = root.stations()
        for (var i = 0; i < ss.length; i++)
            if (ss[i].name === root.nowPlaying) return ss[i].nowPlaying || ""
        return ""
    }
    function playingDescription() {   // station description — shown in the bar when there's no now-playing
        var ss = root.stations()
        for (var i = 0; i < ss.length; i++)
            if (ss[i].name === root.nowPlaying) return ss[i].description || ""
        return ""
    }

    readonly property string status:      backend ? backend.connectionStatus : "no backend"
    readonly property bool   nodeReady:    backend ? backend.nodeReady    : false
    readonly property bool   discovering:  backend ? backend.discovering  : false
    readonly property string torStatus:    backend ? backend.torStatus    : "off"
    readonly property string nowPlaying:   backend ? backend.nowPlaying   : ""
    readonly property int    listenBuffer: backend ? backend.listenBuffer : 20
    readonly property bool   hideCache:    backend ? backend.hideCache    : false

    // #55 preflight — parse the backend's depsJson into an object the welcome card binds to. Only a real
    // payload (one that defines `ok`) can hide/show the card; the "{}" default and any parse error read as
    // ok:true so the card never flashes spuriously before the backend has published.
    function parseDeps(s) {
        var def = { ok: true, os: "", items: [], installCmd: "" }
        if (!s) return def
        try { var d = JSON.parse(s); return (d && typeof d.ok !== "undefined") ? d : def }
        catch (e) { return def }
    }
    readonly property var deps: parseDeps(backend ? backend.depsJson : "")

    // RLN badge: the backend reads the node (read-only) and publishes {badge, relay, mix, sharedTopUp?,
    // checkedAtMs}; this view only renders it. Until the first read, or on a parse error, it is {} and the
    // badge says "checking" (never a guessed state, G8).
    readonly property var rln: {
        if (!backend || !backend.rlnJson) return ({})
        try { var o = JSON.parse(backend.rlnJson); return (o && o.badge) ? o : ({}) }
        catch (e) { return ({}) }
    }
    readonly property string rlnState: root.rln.badge ? root.rln.badge.state : "checking"

    // #44 a private topic REPLACES the view: selectedTopic ("" = public directory) → activeTopic filters the list
    property string selectedTopic: ""
    readonly property string activeTopic: selectedTopic.length > 0 ? selectedTopic : (backend ? backend.publicTopic : "")
    // #4 friendly label for the directory indicator ("Public" or the private directory's <id>)
    function directoryLabel() {
        if (root.selectedTopic.length === 0) return "Public"
        var m = root.selectedTopic.match(/\/radio-basecamp\/1\/([^/]+)\/json/)
        return m ? m[1] : root.selectedTopic
    }
    function stations() {
        if (!backend) return []
        var all
        try { all = JSON.parse(backend.stationsJson) } catch (e) { return [] }
        var at = root.activeTopic
        // #96 fail OPEN, not closed. activeTopic is empty until backend.publicTopic replicates over
        // QtRO; filtering on "" matched nothing, so every discovered station was hidden with no error
        // anywhere — announces arriving, list stubbornly empty. An empty filter now means "no filter".
        if (!at || at.length === 0) return all
        return all.filter(function(s) { return (s.topic || "") === at })
    }
    // #14 pinned stations (by pubkey), online/offline — survives reload
    readonly property var pinnedList: {
        if (!backend) return []
        try { return JSON.parse(backend.pinnedJson) } catch (e) { return [] }
    }
    function isPinned(pubkey) {
        if (!pubkey) return false
        for (var i = 0; i < root.pinnedList.length; i++) if (root.pinnedList[i].pubkey === pubkey) return true
        return false
    }
    function togglePin(pubkey) {
        if (!backend || !pubkey) return
        if (root.isPinned(pubkey)) logos.watch(backend.unpinStation(pubkey), function(){}, function(){})
        else logos.watch(backend.pinStation(pubkey), function(){}, function(){})
    }

    // Basecamp notifications (basecamp.notifications.post, NOTIFICATIONS-SPEC.md in
    // xAlisher/basecamp-theming@notifications): tell the user when a station appears.
    // One notification, tagged "stations", so a burst reads "3 new stations" instead of
    // three toasts. Basecamp hides it while Receiver is the open tab. A Basecamp without
    // the intent answers not_declared/unavailable; that is ignored.
    property var seenStations: ({})
    property var freshNames: []
    property double freshSince: 0
    function noticeNewStations() {
        if (!backend || typeof logos === "undefined" || !logos.request) return
        var all
        try { all = JSON.parse(backend.stationsJson) } catch (e) { return }
        var fresh = []
        for (var i = 0; i < all.length; i++) {
            var key = all[i].pubkey || all[i].name
            if (!key || root.seenStations[key]) continue
            root.seenStations[key] = true
            fresh.push(all[i].name || "Unnamed station")
        }
        if (fresh.length === 0) return
        var now = Date.now()
        if (now - root.freshSince > 10 * 60 * 1000) root.freshNames = []   // a new burst after 10 min
        root.freshSince = now
        root.freshNames = fresh.concat(root.freshNames).slice(0, 20)
        var n = root.freshNames.length
        logos.request("basecamp.notifications.post", {
            title: n === 1 ? "New station" : n + " new stations",
            body: root.freshNames.slice(0, 5).join(", ") + (n > 5 ? "…" : ""),
            level: "info",
            tag: "stations"
        }, function (res) {
            if (!res.ok) console.log("Receiver: notification not posted:", res.error)
        })
    }

    function startPlay(url, name) { if (backend) backend.play(url, name) }   // phase derives from the backend
    function stopPlay()           { if (backend) backend.stopPlayback() }

    Connections {
        target: backend
        ignoreUnknownSignals: true
        function onStationsJsonChanged() { root.noticeNewStations() }
        function onActivity(line) {
            var next = root.events.slice()
            next.unshift("[" + Qt.formatTime(new Date(), "hh:mm:ss") + "] " + line)
            if (next.length > 100) next = next.slice(0, 100)
            root.events = next
        }
        // #69 after a private stream is added, switch the directory view to its derived topic so the
        // discovered station isn't hidden by the public-directory filter.
        function onPrivateStreamAdded(topic) {
            root.selectedTopic = topic
            privNameField.text = ""
        }
    }

    Rectangle { anchors.fill: parent; color: root.bgPrimary }

    // #65 universal one-command deps fix (macOS) — installs Homebrew if missing, installs the
    // playback tools, and points Receiver at them. Shown in the dependency overlay.
    // No inline "#" comments or apostrophes here: macOS Terminal is zsh, which (unlike bash) doesn't
    // treat "#" as a comment interactively, so a comment's apostrophe would open a quote and hang at
    // "quote>". Double-quotes + $(...) only; the card's description explains what it does.
    // #68 non-interactive AND self-contained: HOMEBREW_NO_INSTALL_UPGRADE=1 skips brew's dependency-
    // upgrade "[y/n]" confirm, HOMEBREW_NO_AUTO_UPDATE=1 skips the auto-update noise, NONINTERACTIVE=1
    // silences the Homebrew installer's RETURN prompt, and "</dev/null" on each install detaches stdin
    // so NO following pasted line (the launchctl setenv lines) can ever be read as a prompt answer.
    readonly property string macFastPath:
        "[ -x /opt/homebrew/bin/brew ] || NONINTERACTIVE=1 /bin/bash -c \"$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)\" </dev/null\n" +
        "eval \"$(/opt/homebrew/bin/brew shellenv)\"\n" +
        "HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_INSTALL_UPGRADE=1 brew install tor ffmpeg privoxy </dev/null\n" +
        "launchctl setenv RECEIVER_TOR_BIN \"$(brew --prefix)/bin/tor\"\n" +
        "launchctl setenv RECEIVER_FFPLAY_BIN \"$(brew --prefix)/bin/ffplay\"\n" +
        "launchctl setenv RECEIVER_PRIVOXY_BIN \"$(brew --prefix)/sbin/privoxy\""

    // clipHelper: was visible:false — invisible TextEdits skip document updates, so copy() silently
    // no-ops on the 2nd+ click. Keep it rendered off-screen so selectAll/copy work every time.
    function copyText(t) { clipHelper.text = t; clipHelper.selectAll(); clipHelper.copy() }
    TextEdit { id: clipHelper; opacity: 0; width: 1; height: 1; clip: true }

    // #57 reusable copy-command box (multi-line) for the dependency card — declared at file root so it
    // resolves everywhere (nested inline components fail qmllint's resolver / can blank the card).
    // #65 primary CTA — filled orange button (design system ships only an outline LogosButton)
    component PrimaryBtn: Rectangle {
        id: pbRoot
        property alias text: pbLabel.text
        property bool filled: true          // #65: false = outline (secondary) until promoted to primary
        signal clicked()
        implicitHeight: 40
        implicitWidth: pbLabel.implicitWidth + Theme.spacing.large * 2
        radius: Theme.spacing.radiusLarge
        color: !pbRoot.filled ? "transparent"
             : (pbArea.pressed ? Qt.darker(root.accent, 1.35)
             : (pbArea.containsMouse ? Qt.darker(root.accent, 1.15) : root.accent))
        border.width: pbRoot.filled ? 0 : 1
        border.color: root.accent
        Behavior on color { ColorAnimation { duration: 120 } }
        LogosText {
            id: pbLabel
            anchors.centerIn: parent
            color: pbRoot.filled ? "#FFFFFF" : root.accent
            font.pixelSize: Theme.typography.secondaryText
            font.weight: Theme.typography.weightBold
        }
        MouseArea {
            id: pbArea; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
            onClicked: pbRoot.clicked()
        }
    }

    // #65 copy box — the command(s) with a big, obvious primary "Copy commands" button beneath
    component CmdBox: Rectangle {
        property string cmd: ""
        Layout.fillWidth: true
        implicitHeight: cbText.implicitHeight + Theme.spacing.medium
        radius: Theme.spacing.radiusSmall
        color: root.bgPrimary; border.color: root.borderColor; border.width: 1
        TextEdit {                                       // read-only but selectable — drag-select + ⌘C if the button is missed
            id: cbText
            anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter
                      leftMargin: Theme.spacing.small; rightMargin: Theme.spacing.small }
            text: cmd
            readOnly: true
            selectByMouse: true
            persistentSelection: true
            wrapMode: TextEdit.WrapAnywhere
            font.pixelSize: Theme.typography.secondaryText; font.family: root.monoFont
            color: root.textSecondary
            selectionColor: root.accent
            selectedTextColor: "#FFFFFF"
        }
    }

    // rln-badge: RLN detail panel: one block per registry (Relay, Mix) with what the node reports, and for a
    // top-up the account and amount, copyable. Wording comes from the backend (src/rln_status.cpp, the same
    // as rln_ui); this only lays it out. Data in, one signal out (G4).
    component RlnPanel: Rectangle {
        id: rlnPanel
        property var relay: ({})
        property var mix: ({})
        property var shared: ({})
        property real checkedAtMs: 0
        property real maxHeight: Number.POSITIVE_INFINITY   // taller content scrolls inside the panel
        signal closeRequested()
        readonly property bool hasShared: rlnPanel.shared.totalTokens !== undefined

        implicitHeight: Math.min(rlnCol.implicitHeight + 2 * Theme.spacing.medium, rlnPanel.maxHeight)
        color: root.bgSecondary; radius: Theme.spacing.radiusMedium
        border.color: root.borderColor; border.width: 1

        LogosScrollView {
            id: rlnScroll
            anchors { fill: parent; topMargin: Theme.spacing.medium; bottomMargin: Theme.spacing.medium }
            contentHeight: rlnCol.implicitHeight

            ColumnLayout {
                id: rlnCol
                x: Theme.spacing.medium
                width: rlnScroll.width - 2 * Theme.spacing.medium
                spacing: Theme.spacing.medium

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing.small
                    LogosText {
                        Layout.fillWidth: true
                        text: "RLN membership"
                        font.pixelSize: Theme.typography.primaryText
                        font.weight: Theme.typography.weightBold
                        elide: Text.ElideRight
                    }
                    LogosIconButton {
                        objectName: "rlnPanelClose"
                        iconSource: LogosIcons.close
                        flat: true
                        size: Theme.controls.copyButton.size; iconSize: Theme.controls.copyButton.iconSize
                        onClicked: rlnPanel.closeRequested()
                    }
                }
                LogosText {
                    Layout.fillWidth: true
                    text: "Logos Messaging needs an RLN membership on each registry this node uses. The node gets them by itself: first from an allocator it looks for on the network, else by paying for one. Receiver only reads where that is."
                    color: root.textSecondary; font.pixelSize: Theme.typography.secondaryText
                    wrapMode: Text.WordWrap
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: rlnPanel.hasShared
                    spacing: Theme.spacing.small
                    LogosText {
                        Layout.fillWidth: true
                        text: "Both need a top-up from the same account"
                        font.weight: Theme.typography.weightBold
                        wrapMode: Text.WordWrap
                    }
                    RlnTopUp {
                        Layout.fillWidth: true
                        amountLabel: "Send in total"
                        amountTokens: rlnPanel.shared.totalTokens || ""
                        payer: rlnPanel.shared.payer || ""
                        payerAddress: rlnPanel.shared.payerAddress || ""
                        balanceTokens: rlnPanel.shared.balanceTokens || ""
                        hasBalance: rlnPanel.shared.balanceTokens !== undefined
                    }
                }

                RlnRegistryRow {
                    objectName: "rlnRelayRow"
                    Layout.fillWidth: true
                    name: "Relay"
                    purpose: "To send messages on Logos Messaging."
                    row: rlnPanel.relay
                    sharedTopUp: rlnPanel.hasShared
                }
                RlnRegistryRow {
                    objectName: "rlnMixRow"
                    Layout.fillWidth: true
                    name: "Mix"
                    purpose: "To send through Mix, which hides who sent a message."
                    row: rlnPanel.mix
                    sharedTopUp: rlnPanel.hasShared
                }

                LogosText {
                    Layout.fillWidth: true
                    text: rlnPanel.checkedAtMs > 0
                          ? "Checked at " + Qt.formatTime(new Date(rlnPanel.checkedAtMs), "hh:mm:ss") + ". Rechecks every 10 seconds."
                          : "Checking the messaging node…"
                    color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
                    wrapMode: Text.WordWrap
                }
            }
        }
    }

    component RlnRegistryRow: ColumnLayout {
        id: regRow
        property string name
        property string purpose
        property var row: ({})
        property bool sharedTopUp: false
        readonly property string kind: regRow.row.kind || ""
        readonly property bool topUp: regRow.kind === "topup"
        spacing: Theme.spacing.tiny

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spacing.small
            LogosText {
                Layout.fillWidth: true
                text: regRow.name
                font.weight: Theme.typography.weightBold
                elide: Text.ElideRight
            }
            LogosBadge {
                objectName: regRow.objectName + ".badge"
                text: ({ active: "Active", automatic: "In progress", topup: "Top-up needed",
                         refused: "Refused", notStarted: "Not started", checking: "Checking" })[regRow.kind] || (regRow.kind ? "Unknown" : "Checking")
                color: regRow.kind === "active" ? root.ok
                     : regRow.kind === "automatic" ? root.standby
                     : (regRow.kind === "topup" || regRow.kind === "refused") ? Theme.palette.error
                     : root.textSecondary
            }
        }
        LogosText {
            Layout.fillWidth: true
            text: regRow.purpose
            color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
            wrapMode: Text.WordWrap
        }
        LogosText {
            objectName: regRow.objectName + ".title"
            Layout.fillWidth: true
            visible: text.length > 0
            text: regRow.row.title || ""
            font.weight: Theme.typography.weightMedium
            wrapMode: Text.WordWrap
        }
        LogosText {
            objectName: regRow.objectName + ".detail"
            Layout.fillWidth: true
            visible: text.length > 0
            text: regRow.topUp && regRow.sharedTopUp
                  ? regRow.row.requiredTokens + " TestToken of the total above is for this one."
                  : (regRow.row.detail || "")
            color: root.textSecondary
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
        }
        RlnTopUp {
            Layout.fillWidth: true
            visible: regRow.topUp && !regRow.sharedTopUp
            amountLabel: "Amount"
            amountTokens: regRow.row.requiredTokens || ""
            payer: regRow.row.payer || ""
            payerAddress: regRow.row.payerAddress || ""
            balanceTokens: regRow.row.balanceTokens || ""
            hasBalance: regRow.row.balanceTokens !== undefined
        }
        LogosText {
            Layout.fillWidth: true
            visible: text.length > 0
            text: regRow.row.breakdown || ""
            color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
            wrapMode: Text.WordWrap
        }
        LogosText {
            objectName: regRow.objectName + ".note"
            Layout.fillWidth: true
            visible: text.length > 0
            text: regRow.row.note || ""
            color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
        }
        // What to do about the funded fallback, worded by the backend from fallback_reason (rln_status::fallbackHint).
        LogosText {
            objectName: regRow.objectName + ".hint"
            Layout.fillWidth: true
            visible: text.length > 0
            text: regRow.row.hint || ""
            color: root.textSecondary; font.pixelSize: Theme.typography.secondaryText
            wrapMode: Text.WordWrap
        }
    }

    // Where to send, how much. Copy buttons put the full values on the clipboard: the LEZ address as the
    // LEZ wallet takes it (base58), the hex form, and the amount in TestToken.
    component RlnTopUp: ColumnLayout {
        id: topUp
        property string amountLabel
        property string amountTokens
        property string payer
        property string payerAddress
        property string balanceTokens
        property bool hasBalance: false
        function middle(s) { return s.length > 16 ? s.slice(0, 6) + "…" + s.slice(-6) : s }
        spacing: Theme.spacing.small

        GridLayout {
            Layout.fillWidth: true
            columns: Theme.windowClass(topUp.width) === "phone" ? 1 : 2   // labels above values on a phone
            columnSpacing: Theme.spacing.medium
            rowSpacing: Theme.spacing.tiny
            LogosText { text: topUp.amountLabel; color: root.textSecondary }
            LogosCopyableText {
                objectName: "rlnCopyAmount"
                Layout.fillWidth: true
                text: topUp.amountTokens + " TestToken"
                copyText: topUp.amountTokens
            }
            LogosText { text: "To account"; color: root.textSecondary }
            LogosCopyableText {
                objectName: "rlnCopyAddress"
                Layout.fillWidth: true
                text: topUp.middle(topUp.payerAddress)
                copyText: topUp.payerAddress
            }
            LogosText { text: "Same, in hex"; color: root.textMuted; font.pixelSize: Theme.typography.secondaryText }
            LogosCopyableText {
                objectName: "rlnCopyHex"
                Layout.fillWidth: true
                text: topUp.middle(topUp.payer)
                copyText: topUp.payer
                textColor: root.textMuted
            }
            LogosText { visible: topUp.hasBalance; text: "Balance now"; color: root.textSecondary }
            LogosText {
                Layout.fillWidth: true
                visible: topUp.hasBalance
                text: topUp.balanceTokens + " TestToken"
            }
        }
        LogosText {
            Layout.fillWidth: true
            text: "Send it from the LEZ wallet app. The node registers by itself once the balance arrives; there is nothing to click here."
            color: root.textSecondary; font.pixelSize: Theme.typography.secondaryText
            wrapMode: Text.WordWrap
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.spacing.medium
        spacing: Theme.spacing.medium

        // ── Header: title + status badges + cogwheel ──
        // rln-badge: the badges sit in a Flow: right-aligned between the title and the cogwheel on a wide window,
        // on their own row under the title on a phone (Theme.windowClass), wrapping when they still don't
        // fit. Placed by hand, not a GridLayout: one that switches columns on its own width latched the
        // phone layout at 0 px.
        Item {
            id: header
            Layout.fillWidth: true
            readonly property bool phone: Theme.windowClass(width) === "phone"
            readonly property real gap: Theme.spacing.small
            implicitHeight: header.phone
                ? titleCol.implicitHeight + header.gap + badgeFlow.implicitHeight
                : Math.max(titleCol.implicitHeight, badgeFlow.implicitHeight, gear.height)

            ColumnLayout {
                id: titleCol
                x: 0
                y: header.phone ? 0 : (header.height - height) / 2
                width: Math.min(implicitWidth, header.width - gear.width - header.gap)
                spacing: 0
                LogosText {
                    text: "Receiver"
                    font.pixelSize: Theme.typography.panelTitleText
                    font.weight: Theme.typography.weightBold
                }
                LogosText {
                    text: "Discover & listen — decentralized radio"
                    color: root.textSecondary
                    font.pixelSize: Theme.typography.secondaryText
                }
            }
            Flow {
                id: badgeFlow
                objectName: "headerBadges"
                // badges' own width on one row; a wide window gives them that much (or what is left) at the right
                readonly property real contentWidth: {
                    var w = 0, n = 0
                    for (var i = 0; i < children.length; i++)
                        if (children[i].visible) { w += children[i].implicitWidth; n++ }
                    return w + Math.max(0, n - 1) * spacing
                }
                readonly property real room: header.width - titleCol.width - gear.width - 2 * header.gap
                x: header.phone ? 0 : header.width - gear.width - header.gap - width
                y: header.phone ? titleCol.height + header.gap : (header.height - height) / 2
                width: header.phone ? header.width : Math.min(badgeFlow.room, badgeFlow.contentWidth)
                spacing: Theme.spacing.small

                // status badge — same design + logic as delivery-demo's LogosBadge, on the delivery node's real,
                // live connection state: Connected→success, PartiallyConnected→warning, Disconnected→error, and
                // neutral textSecondary while starting. (LogosBadge renders AllUppercase; source stays lowercase.)
                LogosBadge {
                    id: statusBadge
                    text:  root.status === "Connected"         ? "discovering"
                         : root.status === "PartiallyConnected" ? "partial peers"
                         : root.status === "Disconnected"       ? "disconnected"
                         : root.status === "connecting"         ? "connecting…"
                         :                                        "starting…"
                    color: root.status === "Connected"         ? root.ok
                         : root.status === "PartiallyConnected" ? root.standby
                         : root.status === "Disconnected"       ? Theme.palette.error
                         : root.status === "connecting"         ? root.standby
                         :                                        root.textSecondary
                }

                // RLN badge: the messaging node's RLN memberships (Relay + Mix), summed up by the backend
                // (rln_status::badge). Colour = what it asks of you: green ok, amber the node is working on it,
                // red it needs you (funds) or gave up, grey nothing to do or can't tell. Tap for the detail.
                LogosBadge {
                    id: rlnBadge
                    objectName: "rlnBadge"
                    text: root.rln.badge ? root.rln.badge.label : "RLN: checking"
                    color: root.rlnState === "active" ? root.ok
                         : (root.rlnState === "allocator" || root.rlnState === "registering") ? root.standby
                         : (root.rlnState === "funds" || root.rlnState === "refused") ? Theme.palette.error
                         : root.textSecondary
                    MouseArea {
                        id: rlnBadgeArea
                        objectName: "rlnBadgeTap"
                        // tap target at least touch height, the badge itself stays badge-sized
                        anchors.fill: parent
                        anchors.topMargin: -Math.max(0, (Theme.size.touchTarget - parent.height) / 2)
                        anchors.bottomMargin: anchors.topMargin
                        hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onClicked: root.rlnOpen = !root.rlnOpen
                    }
                    LogosToolTip {
                        // a desktop hover hint only; on a phone the tap is the way in (and a tip would run off the edge)
                        visible: rlnBadgeArea.containsMouse && !root.rlnOpen && !header.phone
                        placement: 7   // LogosToolTip.Bottom (see LogosToolTip.qml on the enum name)
                        text: (root.rln.relay ? "Relay: " + (root.rln.relay.title || "") + ". " : "")
                            + (root.rln.mix ? "Mix: " + (root.rln.mix.title || "") + ". " : "")
                            + "Tap for details."
                    }
                }

                // #37 Tor service badge — listener Tor health (visible once spawned/pre-warmed)
                LogosBadge {
                    visible: root.torStatus !== "off"
                    text:  root.torStatus === "ready"  ? "tor ready"
                         : root.torStatus === "failed" ? "tor failed" : "tor booting"
                    color: root.torStatus === "ready"  ? root.ok
                         : root.torStatus === "failed" ? Theme.palette.error : root.standby
                }

                // #37 Player (ffplay) service badge — only while a station is playing
                LogosBadge {
                    visible: root.nowPlaying.length > 0
                    text:  root.playPhase === "playing" ? "playing"
                         : root.playPhase === "caching" ? "buffering" : "connecting"
                    color: root.playPhase === "playing" ? root.ok : root.standby
                }
            }

            // cogwheel — no gear icon asset ships with the module, so a tokenized custom toggle
            // (LogosIconButton needs an iconSource url). Active state borders in the accent colour.
            Rectangle {
                id: gear
                // #31 match the status badge height (keeper cogwheel pattern) — not a hardcoded 28
                width: statusBadge.implicitHeight; height: statusBadge.implicitHeight
                x: header.width - width
                y: header.phone ? (titleCol.height - height) / 2 : (header.height - height) / 2
                radius: Theme.spacing.radiusSmall
                color: gearArea.containsMouse ? root.bgSecondary : "transparent"
                border.color: root.settingsOpen ? root.accent : root.borderColor; border.width: 1
                LogosText {
                    anchors.fill: parent
                    horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                    text: "⚙"
                    font.pixelSize: Theme.typography.primaryText
                    color: root.settingsOpen ? root.accent : root.textSecondary
                }
                MouseArea {
                    id: gearArea; anchors.fill: parent; hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.settingsOpen = !root.settingsOpen
                }
            }
        }

        // rln-badge: RLN detail, opened from the RLN badge. Data in only (G4): the panel never reads the backend.
        RlnPanel {
            objectName: "rlnPanel"
            Layout.fillWidth: true
            visible: root.rlnOpen
            relay: root.rln.relay || ({})
            mix: root.rln.mix || ({})
            shared: root.rln.sharedTopUp || ({})
            checkedAtMs: root.rln.checkedAtMs || 0
            maxHeight: root.height * 0.6
            onCloseRequested: root.rlnOpen = false
        }

        // ── Settings pane (cogwheel) ──
        Rectangle {
            Layout.fillWidth: true
            visible: root.settingsOpen
            implicitHeight: setCol.implicitHeight + Theme.spacing.large
            color: root.bgSecondary; radius: Theme.spacing.radiusMedium
            border.color: root.borderColor; border.width: 1

            ColumnLayout {
                id: setCol
                anchors { top: parent.top; left: parent.left; right: parent.right; margins: Theme.spacing.medium }
                spacing: Theme.spacing.medium   // clearer separation between setting blocks

                // #2/#3/#44 Private directory — subscribe to a private directory instead of the public one
                ColumnLayout {
                    Layout.fillWidth: true; spacing: Theme.spacing.tiny
                    LogosText { text: "Private directory"; font.pixelSize: Theme.typography.primaryText }
                    LogosText {
                        text: "Paste a private directory to see only its stations. ✕ returns to the public directory."
                        color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
                        Layout.fillWidth: true; wrapMode: Text.WordWrap
                    }
                    Item {
                        id: dirRow
                        Layout.fillWidth: true
                        implicitHeight: dirField.implicitHeight
                        readonly property string tt: dirField.text.trim()
                        readonly property bool active: tt.length > 0 && tt === root.selectedTopic
                        function submit() { if (backend && dirRow.tt.length) { backend.addTopic(dirRow.tt); root.selectedTopic = dirRow.tt } }
                        LogosTextField {
                            id: dirField
                            width: parent.width
                            placeholderText: "Private directory (/radio-basecamp/1/<id>/json)"
                        }
                        LogosButton {
                            visible: dirRow.tt.length > 0 && !dirRow.active
                            anchors { right: parent.right; verticalCenter: parent.verticalCenter; rightMargin: Theme.spacing.tiny }
                            text: "Switch"; implicitHeight: Math.max(24, dirField.implicitHeight - 8)
                            onClicked: dirRow.submit()
                        }
                        LogosText {
                            visible: dirRow.active
                            anchors { right: parent.right; verticalCenter: parent.verticalCenter; rightMargin: Theme.spacing.small }
                            text: "✕"; font.pixelSize: Theme.typography.secondaryText
                            color: dirClearArea.containsMouse ? root.accent : root.textMuted
                            MouseArea { id: dirClearArea; anchors.fill: parent; anchors.margins: -6
                                hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                onClicked: { dirField.text = ""; root.selectedTopic = "" } }
                        }
                    }
                    Connections {
                        target: dirField.textInput
                        function onAccepted() { var t = dirField.text.trim(); if (backend && t.length) { backend.addTopic(t); root.selectedTopic = t } }
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: root.borderColor }

                // #69 Private stream (encrypted) — enter the station name + passphrase the broadcaster
                // shared. Receiver derives the same hash(name+passphrase) topic and decrypts the announce;
                // a relay node sees only a random-hash topic it can't identify or decode.
                ColumnLayout {
                    Layout.fillWidth: true; spacing: Theme.spacing.tiny
                    LogosText { text: "Private stream (encrypted)"; font.pixelSize: Theme.typography.primaryText }
                    LogosText {
                        text: "Enter the station name + passphrase you were given. You need both to find and decode it."
                        color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
                        Layout.fillWidth: true; wrapMode: Text.WordWrap
                    }
                    LogosTextField { id: privNameField; Layout.fillWidth: true; placeholderText: "Station name (the shared Title)" }
                    LogosTextField { id: privPassField; Layout.fillWidth: true; placeholderText: "Passphrase" }
                    LogosButton {
                        text: "Add private stream"
                        enabled: privNameField.text.trim().length > 0 && privPassField.text.length > 0
                        onClicked: {
                            if (!backend) return
                            // fires backend.addPrivateStream; the view switch happens in
                            // Connections.onPrivateStreamAdded (QtRO slot returns can't reach QML).
                            backend.addPrivateStream(privNameField.text.trim(), privPassField.text)
                            privPassField.text = ""
                        }
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: root.borderColor }

                // Listener buffer
                ColumnLayout {
                    Layout.fillWidth: true; spacing: Theme.spacing.tiny
                    RowLayout {
                        Layout.fillWidth: true
                        LogosText { text: "Listener buffer"; color: root.textPrimary; font.pixelSize: Theme.typography.primaryText }
                        Item { Layout.fillWidth: true }
                        LogosText { text: root.listenBuffer + "s"; font.pixelSize: Theme.typography.secondaryText; font.family: root.monoFont }
                    }
                    LogosSlider {
                        id: bufSlider
                        Layout.fillWidth: true
                        from: 2; to: 60; stepSize: 1
                        value: root.listenBuffer
                        onPressedChanged: if (!pressed && backend) backend.setBuffer(Math.round(value))
                    }
                    LogosText {
                        text: "Seconds behind live — rides out Tor latency so audio doesn't chop."
                        color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
                        Layout.fillWidth: true; wrapMode: Text.WordWrap
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: root.borderColor }

                // Hide cache (privacy)
                RowLayout {
                    Layout.fillWidth: true; spacing: Theme.spacing.small
                    ColumnLayout {
                        Layout.fillWidth: true; spacing: 0
                        LogosText { text: "Hide cache"; font.pixelSize: Theme.typography.primaryText }
                        LogosText {
                            text: "Suppress + clear on-disk cache of streamed audio (privacy)."
                            color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
                            Layout.fillWidth: true; wrapMode: Text.WordWrap
                        }
                    }
                    LogosSwitch {
                        id: hideSw
                        Layout.alignment: Qt.AlignVCenter
                        checked: root.hideCache
                        onToggled: if (backend) backend.setCacheHidden(checked)
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: root.borderColor }

                LogosButton {
                    Layout.alignment: Qt.AlignLeft
                    text: "Clear cache now"
                    implicitWidth: 140; implicitHeight: 32
                    onClicked: if (backend) backend.clearCache()
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: root.borderColor }

                // #52 Kill Tor Listeners — reap leaked torlisten-* tor daemons still holding the listener SOCKS ports
                ColumnLayout {
                    Layout.fillWidth: true; spacing: Theme.spacing.tiny
                    LogosButton {
                        Layout.alignment: Qt.AlignLeft
                        text: "Kill Tor Listeners"
                        implicitWidth: 160; implicitHeight: 32
                        onClicked: if (backend) backend.killTorListeners()
                    }
                    LogosText {
                        text: "Reap leaked Tor proxies (torlisten-*) still holding SOCKS ports 9250–9253 — fixes 'port in use' / stuck play after a crash. Result appears in the activity trace below."
                        color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
                        Layout.fillWidth: true; wrapMode: Text.WordWrap
                    }
                }

                Rectangle { Layout.fillWidth: true; height: 1; color: root.borderColor }

                // #35 orphan-stream guidance (subtle) — ffplay+Tor keep running if you close the module
                // mid-play (#2/#10). Warn to Stop first; give a copy-able reap command for when you forget.
                ColumnLayout {
                    Layout.fillWidth: true; spacing: Theme.spacing.tiny
                    LogosText {
                        text: "⚠ Stop the station before closing this module — otherwise the stream keeps playing in the background."
                        color: root.textPrimary; font.pixelSize: Theme.typography.primaryText
                        Layout.fillWidth: true; wrapMode: Text.WordWrap
                    }
                    LogosText {
                        text: "Forgot? Reap the orphaned stream from a terminal:"
                        color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
                        Layout.fillWidth: true; wrapMode: Text.WordWrap
                    }
                    Rectangle {                       // command box + copy icon
                        Layout.fillWidth: true
                        implicitHeight: cmdRow.implicitHeight + Theme.spacing.small
                        radius: Theme.spacing.radiusSmall
                        color: root.bgPrimary; border.color: root.borderColor; border.width: 1
                        RowLayout {
                            id: cmdRow
                            anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter
                                      leftMargin: Theme.spacing.small; rightMargin: Theme.spacing.small }
                            spacing: Theme.spacing.small
                            LogosText {
                                text: root.reapCmd
                                font.pixelSize: Theme.typography.secondaryText; font.family: root.monoFont
                                color: root.textSecondary
                                Layout.fillWidth: true; elide: Text.ElideRight
                            }
                            Rectangle {               // copy icon — matches the Activity-log copy button
                                id: reapCopyBtn
                                implicitWidth: 20; implicitHeight: 20; color: "transparent"
                                opacity: reapCopyArea.containsMouse ? 0.9 : 0.5
                                Behavior on opacity { NumberAnimation { duration: 150 } }
                                Rectangle { x: 3; y: 6; width: 10; height: 10; color: "transparent"; border.color: root.textMuted; border.width: 1; radius: 2 }
                                Rectangle { x: 6; y: 3; width: 10; height: 10; color: root.bgPrimary; border.color: root.textMuted; border.width: 1; radius: 2 }
                                Timer { id: reapCopyFb; interval: 200; onTriggered: reapCopyBtn.opacity = reapCopyArea.containsMouse ? 0.9 : 0.5 }
                                MouseArea {
                                    id: reapCopyArea; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onClicked: { root.copyText(root.reapCmd); reapCopyBtn.opacity = 0.25; reapCopyFb.restart() }
                                }
                            }
                        }
                    }
                }
            }
        }

        // ── #14 Pinned stations — above the topic search; survive reload; online/offline matched by pubkey ──
        ColumnLayout {
            Layout.fillWidth: true; spacing: Theme.spacing.tiny
            visible: root.pinnedList.length > 0
            LogosText { text: "Pinned stations"; color: root.textMuted; font.pixelSize: Theme.typography.secondaryText }
            Repeater {
                model: root.pinnedList
                delegate: Rectangle {
                    Layout.fillWidth: true
                    height: (modelData.online && ((modelData.nowPlaying || "").length > 0 || (modelData.description || "").length > 0)) ? 76 : 56
                    radius: Theme.spacing.radiusMedium
                    color: pinRowArea.containsMouse && modelData.online ? root.bgActive : root.rowBase   // #2 surface (not page bg) so hover doesn't blend
                    opacity: modelData.online ? 1.0 : 0.55
                    Rectangle {                          // dot: online → ok, offline → muted
                        id: pdot
                        anchors.left: parent.left; anchors.leftMargin: Theme.spacing.medium
                        anchors.verticalCenter: parent.verticalCenter
                        width: 8; height: 8; radius: 4; color: modelData.online ? root.ok : root.textMuted
                    }
                    Column {
                        anchors.left: pdot.right; anchors.leftMargin: Theme.spacing.small
                        anchors.right: pinCtl.left; anchors.rightMargin: Theme.spacing.small
                        anchors.verticalCenter: parent.verticalCenter; spacing: Theme.spacing.tiny
                        LogosText { text: (modelData.name || "(unnamed)") + (modelData.online ? "" : " · offline")
                               color: modelData.online ? root.textPrimary : root.textMuted
                               font.pixelSize: Theme.typography.primaryText; width: parent.width; elide: Text.ElideRight }
                        LogosText { visible: modelData.online && ((modelData.nowPlaying || "").length > 0 || (modelData.description || "").length > 0)
                               text: (modelData.nowPlaying || "").length > 0 ? modelData.nowPlaying : (modelData.description || "")
                               color: (modelData.nowPlaying || "").length > 0 ? root.accent : root.textSecondary
                               font.pixelSize: Theme.typography.secondaryText; width: parent.width; elide: Text.ElideRight }
                        LogosText { text: root.hostLine(modelData.host, modelData.privacy, modelData.fingerprint, modelData.keySource)
                               color: root.textSecondary; font.pixelSize: Theme.typography.secondaryText; width: parent.width; elide: Text.ElideRight }
                    }
                    MouseArea {                          // row click → play (only when online)
                        id: pinRowArea; anchors.fill: parent; hoverEnabled: true
                        cursorShape: modelData.online ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: if (modelData.online) root.startPlay(modelData.streamUrl, modelData.name)
                    }
                    Row {                                // right controls — declared last so they're on top of pinRowArea
                        id: pinCtl
                        anchors.right: parent.right; anchors.rightMargin: Theme.spacing.medium
                        anchors.verticalCenter: parent.verticalCenter; spacing: Theme.spacing.small
                        PinIcon {                        // #1 pin LEFT of play — unpin (pinned → accent; hover gray = will remove)
                            anchors.verticalCenter: parent.verticalCenter
                            width: 15; height: 15
                            iconColor: unpinArea.containsMouse ? root.textMuted : root.accent
                            MouseArea { id: unpinArea; anchors.fill: parent; anchors.margins: -6
                                hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                onClicked: root.togglePin(modelData.pubkey) }
                        }
                        Item {                           // #3 play button, OR the play-state dot when this pinned station is active
                            id: pinState
                            width: 26; height: 26
                            anchors.verticalCenter: parent.verticalCenter
                            readonly property bool active: (root.nowPlaying === modelData.name)
                            LogosText {                   // active + loading → breathing yellow dot
                                id: pinDot
                                visible: pinState.active && root.playPhase !== "playing"
                                anchors.centerIn: parent; text: "●"; color: root.cachingYellow
                                font.pixelSize: Theme.typography.primaryText; transformOrigin: Item.Center
                                SequentialAnimation on opacity {
                                    running: pinDot.visible; loops: Animation.Infinite
                                    NumberAnimation { from: 1.0; to: 0.3; duration: 750; easing.type: Easing.InOutSine }
                                    NumberAnimation { from: 0.3; to: 1.0; duration: 750; easing.type: Easing.InOutSine }
                                }
                            }
                            Rectangle {                   // active + playing → STOP button
                                visible: pinState.active && root.playPhase === "playing"
                                anchors.centerIn: parent; width: 26; height: 26; radius: 13
                                color: pinStopArea.containsMouse ? root.accent : "transparent"
                                border.width: 1; border.color: pinStopArea.containsMouse ? root.accent : root.textPrimary
                                Rectangle { anchors.centerIn: parent; width: 10; height: 10; radius: 2.5
                                    color: pinStopArea.containsMouse ? root.bgPrimary : root.textPrimary }
                                MouseArea { id: pinStopArea; anchors.fill: parent; hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor; onClicked: root.stopPlay() }
                            }
                            Rectangle {                   // play circle (when not the active playback)
                                visible: !pinState.active
                                anchors.centerIn: parent; width: 26; height: 26; radius: 13
                                color: (modelData.online && pinPlayArea.containsMouse) ? root.ok : "transparent"
                                border.width: 1; border.color: modelData.online ? root.ok : root.textMuted
                                PlayIcon {
                                    anchors.centerIn: parent; anchors.horizontalCenterOffset: 1
                                    width: 12; height: 12; filled: true
                                    iconColor: !modelData.online ? root.textMuted
                                             : (pinPlayArea.containsMouse ? root.bgPrimary : root.ok)
                                }
                                MouseArea {
                                    id: pinPlayArea; anchors.fill: parent; hoverEnabled: true; enabled: modelData.online
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: root.startPlay(modelData.streamUrl, modelData.name)
                                }
                            }
                        }
                    }
                }
            }
        }

        // #4 Directory indicator (H2 subtitle) — input lives in Settings; ✎ (right after the name) opens it
        RowLayout {
            Layout.fillWidth: true; spacing: Theme.spacing.small
            LogosText {
                text: "Directory: " + root.directoryLabel()
                color: root.textPrimary
                font.pixelSize: Theme.typography.primaryText; font.weight: Theme.typography.weightBold
                elide: Text.ElideRight
            }
            LogosText {                              // ✎ edit → open Settings — right after the label, not far right
                text: "✎"; font.pixelSize: Theme.typography.secondaryText
                color: dirEditArea.containsMouse ? root.accent : root.textMuted
                Layout.alignment: Qt.AlignVCenter
                MouseArea {
                    id: dirEditArea; anchors.fill: parent; anchors.margins: -6
                    hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onClicked: root.settingsOpen = true
                }
            }
            Item { Layout.fillWidth: true }          // filler keeps label + ✎ left-aligned
        }

        // ── Station list ──
        Rectangle {
            Layout.fillWidth: true; Layout.fillHeight: true
            color: root.bgSecondary; radius: Theme.spacing.radiusMedium
            border.color: root.borderColor; border.width: 1

            ListView {
                id: list
                anchors.fill: parent; anchors.margins: Theme.spacing.tiny; clip: true; spacing: Theme.spacing.tiny
                model: root.stations()
                delegate: Rectangle {
                    width: list.width; radius: Theme.spacing.radiusMedium
                    height: ((modelData.nowPlaying || "").length > 0 || (modelData.description || "").length > 0) ? 76 : 56   // taller for the info line
                    // recessed row inset (surfaceRecessed, subtle vs the panel); hover lifts to the page bg
                    color: rowArea.containsMouse ? root.bgPrimary : root.rowBase
                    // anchor-based row — deterministic positions, no RowLayout slack distribution
                    Rectangle {                 // status dot, far left
                        id: dot
                        anchors.left: parent.left; anchors.leftMargin: Theme.spacing.medium
                        anchors.verticalCenter: parent.verticalCenter
                        width: 8; height: 8; radius: 4; color: root.ok
                    }
                    // #19: right-side control — a perfect-round ▶ play button (idle) or the
                    // status label (playing/caching). Circle fills accent on hover.
                    Item {
                        id: statusText
                        z: 1                            // sit above rowArea (declared later) so the STOP button
                                                        // intercepts its click instead of falling through → replay
                        anchors.right: parent.right; anchors.rightMargin: Theme.spacing.medium
                        anchors.verticalCenter: parent.verticalCenter
                        readonly property bool active: (root.nowPlaying === modelData.name)
                        width: 26
                        height: 26
                        Rectangle {                     // circular play button — unified green (matches pinned/live)
                            visible: !statusText.active
                            anchors.centerIn: parent; width: 26; height: 26; radius: 13
                            color: rowArea.containsMouse ? root.ok : "transparent"
                            border.width: 1; border.color: root.ok
                            PlayIcon {
                                anchors.centerIn: parent; anchors.horizontalCenterOffset: 1  // optical nudge
                                width: 12; height: 12; filled: true
                                iconColor: rowArea.containsMouse ? root.bgPrimary : root.ok
                            }
                        }
                        LogosText {                     // #6 active + loading → breathing yellow dot
                            id: lbl
                            visible: statusText.active && root.playPhase !== "playing"
                            anchors.centerIn: parent
                            text: "●"; color: root.cachingYellow
                            font.pixelSize: Theme.typography.primaryText
                            transformOrigin: Item.Center
                            SequentialAnimation on opacity {
                                running: lbl.visible; loops: Animation.Infinite
                                NumberAnimation { from: 1.0; to: 0.3; duration: 750; easing.type: Easing.InOutSine }
                                NumberAnimation { from: 0.3; to: 1.0; duration: 750; easing.type: Easing.InOutSine }
                            }
                        }
                        Rectangle {                     // active + playing → STOP button (stop from the row)
                            visible: statusText.active && root.playPhase === "playing"
                            anchors.centerIn: parent; width: 26; height: 26; radius: 13
                            color: stopArea.containsMouse ? root.accent : "transparent"
                            border.width: 1; border.color: stopArea.containsMouse ? root.accent : root.textPrimary
                            Rectangle { anchors.centerIn: parent; width: 10; height: 10; radius: 2.5
                                color: stopArea.containsMouse ? root.bgPrimary : root.textPrimary }
                            MouseArea { id: stopArea; anchors.fill: parent; hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor; onClicked: root.stopPlay() }
                        }
                    }
                    Column {                     // name + host, exactly small-gap right of the dot
                        anchors.left: dot.right; anchors.leftMargin: Theme.spacing.small
                        anchors.right: statusText.left; anchors.rightMargin: Theme.spacing.small
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: Theme.spacing.tiny
                        LogosText { text: modelData.name || "(unnamed)"; font.pixelSize: Theme.typography.primaryText; width: parent.width; elide: Text.ElideRight }
                        LogosText {                     // now-playing, or the station description when there's no metadata
                               visible: (modelData.nowPlaying || "").length > 0 || (modelData.description || "").length > 0
                               text: (modelData.nowPlaying || "").length > 0 ? modelData.nowPlaying : (modelData.description || "")
                               color: (modelData.nowPlaying || "").length > 0 ? root.accent : root.textSecondary
                               font.pixelSize: Theme.typography.secondaryText; width: parent.width; elide: Text.ElideRight }
                        LogosText { text: root.hostLine(modelData.host, modelData.privacy, modelData.fingerprint, modelData.keySource, modelData.local)
                               color: root.textSecondary; font.pixelSize: Theme.typography.secondaryText; width: parent.width; elide: Text.ElideRight }
                    }
                    MouseArea {
                        id: rowArea; anchors.fill: parent; hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        // #26 hovering a station = intent to play → pre-build its Tor circuit so Play is fast
                        onEntered: if (backend) backend.prewarm(modelData.streamUrl)
                        onClicked: root.startPlay(modelData.streamUrl, modelData.name)
                    }
                    // #14 pin toggle — verified stations only (pin anchors on pubkey). Declared after rowArea so
                    // it sits on top and captures its own click without triggering play.
                    PinIcon {                        // #6 gray by default → orange when pinned or hovered
                        visible: (modelData.pubkey || "").length > 0
                        anchors.right: statusText.left; anchors.rightMargin: Theme.spacing.small
                        anchors.verticalCenter: parent.verticalCenter
                        width: 15; height: 15
                        iconColor: (root.isPinned(modelData.pubkey) || pinArea.containsMouse) ? root.accent : root.textMuted
                        MouseArea {
                            id: pinArea; anchors.fill: parent; anchors.margins: -6
                            hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onClicked: root.togglePin(modelData.pubkey)
                        }
                    }
                }

                // empty state
                LogosText {
                    anchors.centerIn: parent
                    visible: list.count === 0
                    horizontalAlignment: Text.AlignHCenter
                    color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
                    // #34 don't claim "none announced" until the network is actually up (badge not yellow/red)
                    text: (root.status === "Connected" || root.status === "PartiallyConnected")
                            ? (root.discovering ? "Looking for stations…" : "Starting discovery…")
                        : root.status === "Disconnected" ? "Disconnected — retrying…"
                        : "Connecting to the network…"
                }
            }
        }

        // #5 Loading block — reserved above the player bar while connecting/caching. The patience lines live
        // here (centered, bigger) so the player bar itself shows the real station content the whole time.
        Rectangle {
            Layout.fillWidth: true; radius: Theme.spacing.radiusMedium
            visible: root.nowPlaying.length > 0 && (root.playPhase === "connecting" || root.playPhase === "caching")
            implicitHeight: loadCol.implicitHeight + 2 * Theme.spacing.medium
            Behavior on implicitHeight { NumberAnimation { duration: 200; easing.type: Easing.InOutQuad } }
            color: root.bgSecondary; border.width: 1; border.color: root.borderColor
            ColumnLayout {
                id: loadCol
                anchors.centerIn: parent; width: parent.width - 2 * Theme.spacing.medium
                spacing: Theme.spacing.small
                // "Connecting to station" stays put; the dots animate in a fixed-width slot so nothing jumps
                Row {
                    Layout.alignment: Qt.AlignHCenter
                    LogosText {
                        text: root.playPhase === "caching" ? "Caching from station" : "Connecting to station"
                        color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
                    }
                    LogosText {
                        width: 18                  // reserves space for "…" so the centered label doesn't shift
                        text: root.loadingDots
                        color: root.textMuted; font.pixelSize: Theme.typography.secondaryText
                    }
                }
                LogosText {                        // patience lines — white + bigger, centered
                    Layout.fillWidth: true
                    text: root.connectMsgs[root.connectMsgIndex % root.connectMsgs.length]
                    color: root.textPrimary; font.pixelSize: Theme.typography.panelTitleText
                    horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                    Behavior on opacity { NumberAnimation { duration: 250 } }
                }
            }
        }

        // ── Player bar (#9: Connecting… / Caching… breathing-yellow → orange ▶ Playing) ──
        Rectangle {
            id: playerBar
            Layout.fillWidth: true; radius: Theme.spacing.radiusMedium; clip: true
            implicitHeight: Math.max(52, barRow.implicitHeight + 2 * Theme.spacing.small)   // grows for wrapped quotes
            Behavior on implicitHeight { NumberAnimation { duration: 200; easing.type: Easing.InOutQuad } }
            visible: root.nowPlaying.length > 0
            readonly property bool live: root.playPhase === "playing"   // audio actually out (ffplay clock)
            color: root.bgSecondary; border.width: 1
            border.color: playerBar.live ? root.accent : root.cachingYellow

            RowLayout {
                id: barRow
                anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter
                          leftMargin: Theme.spacing.medium; rightMargin: Theme.spacing.medium }
                spacing: Theme.spacing.small
                Item {
                    id: phaseSym
                    implicitWidth: 12; implicitHeight: 12
                    Layout.preferredWidth: 12; Layout.alignment: Qt.AlignVCenter
                    transformOrigin: Item.Center
                    LogosText {                            // connecting → breathing filled dot
                        anchors.centerIn: parent; visible: !playerBar.live
                        text: "●"; color: root.cachingYellow; font.pixelSize: Theme.typography.secondaryText
                        horizontalAlignment: Text.AlignHCenter
                    }
                    PlayIcon {                             // playing → vector play (matches the list)
                        anchors.centerIn: parent; visible: playerBar.live
                        width: 11; height: 11; filled: true; iconColor: root.accent
                    }
                    // prominent breath: fade + pulse the filled dot until audio is out
                    SequentialAnimation {
                        id: breathe; running: !playerBar.live; loops: Animation.Infinite
                        ParallelAnimation {
                            NumberAnimation { target: phaseSym; property: "opacity"; from: 1.0; to: 0.25; duration: 750; easing.type: Easing.InOutSine }
                            NumberAnimation { target: phaseSym; property: "scale";   from: 1.0; to: 1.5;  duration: 750; easing.type: Easing.InOutSine }
                        }
                        ParallelAnimation {
                            NumberAnimation { target: phaseSym; property: "opacity"; from: 0.25; to: 1.0; duration: 750; easing.type: Easing.InOutSine }
                            NumberAnimation { target: phaseSym; property: "scale";   from: 1.5;  to: 1.0; duration: 750; easing.type: Easing.InOutSine }
                        }
                        onRunningChanged: if (!running) { phaseSym.opacity = 1; phaseSym.scale = 1 }
                    }
                }
                Column {   // #32 two lines, like the station row
                    Layout.fillWidth: true; Layout.alignment: Qt.AlignVCenter; spacing: Theme.spacing.tiny
                    LogosText {                    // line 1 — always the station name
                        text: root.nowPlaying
                        font.pixelSize: Theme.typography.primaryText
                        width: parent.width; elide: Text.ElideRight
                    }
                    LogosText {                    // now-playing, or the station description when there's no metadata
                        visible: playerBar.live && (root.playingNowText().length > 0 || root.playingDescription().length > 0)
                        text: root.playingNowText().length > 0 ? root.playingNowText() : root.playingDescription()
                        color: root.playingNowText().length > 0 ? root.accent : root.textSecondary
                        font.pixelSize: Theme.typography.secondaryText
                        width: parent.width; elide: Text.ElideRight
                    }
                    LogosText {                    // #5 identity line — always (patience lines moved to the loading block)
                        text: root.playingHostLine()
                        color: root.textSecondary
                        font.pixelSize: Theme.typography.secondaryText
                        width: parent.width; elide: Text.ElideRight
                    }
                }
                // #38 small animated soundwave near the stop button — centred rounded bars, wave-shaped
                // (tall in the middle), gently bouncing while playing. Decorative (no real FFT).
                Row {
                    id: wave
                    visible: playerBar.live
                    Layout.alignment: Qt.AlignVCenter
                    height: 28; spacing: 2
                    property real phase: 0
                    // one animated phase drives all bars; ×2 (integer) → the loop wraps seamlessly.
                    NumberAnimation on phase { running: wave.visible; from: 0; to: 6.2832; duration: 900; loops: Animation.Infinite }
                    Repeater {
                        model: 11
                        delegate: Rectangle {
                            width: 3; radius: width / 2
                            anchors.verticalCenter: parent.verticalCenter    // grows both ways from the centre line
                            color: root.accent
                            readonly property real d: Math.abs(index - 5)     // distance from the centre bar → symmetric ripple
                            // full-range amplitude, rippling outward from the centre (bars at equal d move together)
                            height: 3 + (wave.height - 3) * (0.5 + 0.5 * Math.sin(wave.phase * 2 - d * 0.85))
                        }
                    }
                }
                LogosButton {   // #19: perfect-round stop button, Lucide "square" glyph
                    id: stopBtn
                    text: ""
                    implicitWidth: 30; implicitHeight: 30
                    radius: 15      // width/2 → perfect circle, not a rounded rect
                    Layout.alignment: Qt.AlignVCenter
                    onClicked: root.stopPlay()
                    StopIcon {
                        anchors.centerIn: parent
                        width: 12; height: 12
                        iconColor: stopBtn.hovered ? root.accent : root.textPrimary
                    }
                }
            }
            // #32 rotate the connecting messages every ~4.5s; random start for variety; only while not live
            Timer {
                id: msgRotate
                interval: 7000; repeat: true   // slow enough to read a full line (incl. wrapped quotes)
                running: playerBar.visible && !playerBar.live
                onRunningChanged: if (running) root.reshuffleMsgs()   // fresh shuffled bag each connect
                onTriggered: root.nextMsg()
            }
        }

        // ── Activity log ──
        Rectangle {
            Layout.fillWidth: true; height: 96; radius: Theme.spacing.radiusMedium
            color: root.bgSecondary; border.color: root.borderColor; border.width: 1
            ColumnLayout {
                anchors.fill: parent; anchors.margins: Theme.spacing.small; spacing: Theme.spacing.tiny / 2
                RowLayout {
                    Layout.fillWidth: true; spacing: Theme.spacing.tiny
                    LogosText { text: "Activity"; color: root.textSecondary; font.pixelSize: Theme.typography.secondaryText }
                    Item { Layout.fillWidth: true }
                    // copy-all icon — two overlapping rectangles (keycard ActivityLog style)
                    Rectangle {
                        id: copyBtn
                        visible: root.events.length > 0
                        implicitWidth: 20; implicitHeight: 20; color: "transparent"
                        opacity: copyArea.containsMouse ? 0.9 : 0.5
                        Behavior on opacity { NumberAnimation { duration: 150 } }
                        Rectangle { x: 3; y: 6; width: 10; height: 10; color: "transparent"; border.color: root.textMuted; border.width: 1; radius: 2 }
                        Rectangle { x: 6; y: 3; width: 10; height: 10; color: root.bgSecondary; border.color: root.textMuted; border.width: 1; radius: 2 }
                        Timer { id: copyFb; interval: 200; onTriggered: copyBtn.opacity = copyArea.containsMouse ? 0.9 : 0.5 }
                        MouseArea {
                            id: copyArea; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onClicked: { root.copyText(root.events.join("\n")); copyBtn.opacity = 0.25; copyFb.restart() }
                        }
                    }
                }
                ListView {
                    Layout.fillWidth: true; Layout.fillHeight: true; clip: true
                    model: root.events
                    delegate: LogosText { text: modelData; color: root.textMuted; font.pixelSize: Theme.typography.secondaryText; font.family: root.monoFont }
                }
            }
        }
    }

    // #65 dependency gate — overlay the whole panel while playback tools are missing, so the user
    // resolves deps before reaching the stations (they read the list and skip an inline card).
    Rectangle {
        anchors.fill: parent
        visible: !root.deps.ok
        color: Qt.rgba(0, 0, 0, 0.72)                      // scrim dims + gates the stations behind
        MouseArea { anchors.fill: parent; hoverEnabled: true }   // block clicks reaching the stations
        Rectangle {
            id: gateCard
            z: 1                                           // sit above the scrim's click-blocker so the card's buttons receive clicks
            anchors.centerIn: parent
            width: Math.min(parent.width - Theme.spacing.large * 2, 560)
            implicitHeight: depCol.implicitHeight + Theme.spacing.medium * 2
            radius: Theme.spacing.radiusSmall
            color: root.bgSecondary; border.color: root.standby; border.width: 1
            ColumnLayout {
                id: depCol
                anchors { left: parent.left; right: parent.right; top: parent.top
                          leftMargin: Theme.spacing.medium; rightMargin: Theme.spacing.medium; topMargin: Theme.spacing.medium }
                spacing: Theme.spacing.small
                property bool installedClicked: false   // #65: flips to the restart message after the user clicks the button
                property bool copied: false             // #65: flips true once the command is copied → promotes the "I installed" button
                property string depCmd: Qt.platform.os === "osx" ? root.macFastPath : (root.deps.installCmd || root.deps.setenvBlock || "")

                LogosText {
                    visible: !depCol.installedClicked
                    text: "⚠ Playback needs a few tools"
                    color: root.textPrimary
                    font.pixelSize: Theme.typography.primaryText; font.weight: Theme.typography.weightBold
                    Layout.fillWidth: true; wrapMode: Text.WordWrap
                }

                // per-helper checklist: ✓ present · ⚠ installed-but-invisible · ✗ missing
                Repeater {
                    model: root.deps.items
                    RowLayout {
                        visible: !depCol.installedClicked
                        Layout.fillWidth: true; spacing: Theme.spacing.small
                        LogosText {
                            text: modelData.state === "present" ? "✓" : modelData.state === "found_offpath" ? "⚠" : "✗"
                            color: modelData.state === "present" ? root.ok : modelData.state === "found_offpath" ? root.standby : Theme.palette.error
                            font.pixelSize: Theme.typography.primaryText; font.family: root.monoFont
                        }
                        LogosText {
                            text: modelData.name
                            color: modelData.state === "present" ? root.textSecondary : root.textPrimary
                            font.pixelSize: Theme.typography.secondaryText; font.family: root.monoFont
                        }
                        LogosText {
                            text: modelData.state === "present" ? "found"
                                : modelData.state === "found_offpath" ? "installed — not visible to the app"
                                : "missing"
                            color: modelData.state === "present" ? root.textMuted
                                 : modelData.state === "found_offpath" ? root.standby : Theme.palette.error
                            font.pixelSize: Theme.typography.secondaryText
                            Layout.fillWidth: true; elide: Text.ElideRight
                        }
                    }
                }

                // ── STEP 1 (default): the single universal command ──
                LogosText {
                    visible: !depCol.installedClicked
                    text: Qt.platform.os === "osx"
                          ? "Open Terminal and paste this. It installs Homebrew if you don't have it, installs the playback tools, and points Receiver at them. The terminal may ask you to continue or for your password — press return / y and type your password when asked."
                          : "Open a terminal and run this to install the playback tools:"
                    color: root.textPrimary; font.pixelSize: Theme.typography.secondaryText
                    Layout.fillWidth: true; wrapMode: Text.WordWrap
                }
                CmdBox {
                    visible: !depCol.installedClicked
                    cmd: depCol.depCmd
                }
                RowLayout {
                    visible: !depCol.installedClicked
                    Layout.fillWidth: true; spacing: Theme.spacing.small
                    PrimaryBtn {                                  // Copy — left, primary from the start
                        text: depCol.copied ? "Copied!  Copy again?" : "Copy commands"
                        onClicked: { root.copyText(depCol.depCmd); depCol.copied = true }
                    }
                    Item { Layout.fillWidth: true }
                    PrimaryBtn {                                  // I installed — right, outline until the command is copied
                        filled: depCol.copied
                        text: "I installed dependencies"
                        onClicked: depCol.installedClicked = true
                    }
                }

                // ── STEP 2 (after the button): restart instructions ──
                LogosText {
                    visible: depCol.installedClicked
                    text: Qt.platform.os === "osx"
                          ? "✓ Almost there — now fully quit Basecamp (⌘Q — closing the window isn't enough), reopen it, and open Receiver again."
                          : "✓ Almost there — fully quit Basecamp, reopen it, and open Receiver again."
                    color: root.textPrimary; font.weight: Theme.typography.weightBold
                    font.pixelSize: Theme.typography.primaryText
                    Layout.fillWidth: true; wrapMode: Text.WordWrap
                }
            }
        }
    }
}
