import QtQuick
import QtQuick.Window
import QtMultimedia
import VideoViewer

Window {
    id: root
    width: 1280
    height: 776
    minimumWidth: 640
    minimumHeight: 400
    visible: true
    color: "#06080B"
    title: "Low-latency video viewer"

    property alias receiver: receiver
    property bool hud: true

    readonly property color cText: "#E8ECF1"
    readonly property color cDim: "#8D98A7"
    readonly property color cGood: "#3DDC97"
    readonly property color cWarn: "#F5B041"
    readonly property color cBad: "#FF6161"
    readonly property color cAccent: "#4DA3FF"
    readonly property bool live: receiver.status === VideoReceiver.Live

    function latencyColor(ms) { return ms < 60 ? cGood : ms < 180 ? cWarn : cBad }
    function statusColor() {
        switch (receiver.status) {
        case VideoReceiver.Live: return cGood
        case VideoReceiver.Waiting: return cAccent
        case VideoReceiver.NoSignal: return cWarn
        case VideoReceiver.Failed: return cBad
        default: return cDim
        }
    }
    function statusWord() {
        switch (receiver.status) {
        case VideoReceiver.Live: return "LIVE"
        case VideoReceiver.Waiting: return "WAITING"
        case VideoReceiver.NoSignal: return "NO SIGNAL"
        case VideoReceiver.Failed: return "ERROR"
        default: return "STOPPED"
        }
    }

    VideoReceiver {
        id: receiver
        videoSink: output.videoSink
    }

    Shortcut { sequence: "F"; onActivated: root.visibility = root.visibility === Window.FullScreen ? Window.Windowed : Window.FullScreen }
    Shortcut { sequence: "H"; onActivated: root.hud = !root.hud }
    Shortcut { sequence: "R"; onActivated: receiver.resetStats() }

    // ---- picture -------------------------------------------------------------------------------
    Item {
        id: stage
        anchors { left: parent.left; right: parent.right; top: parent.top; bottom: bar.top }

        VideoOutput {
            id: output
            anchors.fill: parent
            fillMode: VideoOutput.PreserveAspectFit
            opacity: receiver.status === VideoReceiver.NoSignal ? 0.35 : 1.0
        }

        // Nothing to show: say why, and how to get a picture.
        Column {
            visible: !root.live
            anchors.centerIn: parent
            width: Math.min(parent.width - 48, 620)
            spacing: 10
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: root.statusWord()
                color: root.statusColor()
                font.pixelSize: 13
                font.weight: Font.DemiBold
                font.letterSpacing: 2
            }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: receiver.statusText
                color: root.cText
                font.pixelSize: 20
                font.weight: Font.Medium
            }
            Text {
                visible: receiver.status === VideoReceiver.Waiting || receiver.status === VideoReceiver.Stopped
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: "Start the test source with  video-sender  or point any RTP/H.264 sender at this port."
                color: root.cDim
                font.pixelSize: 13
            }
            Text {
                visible: receiver.status === VideoReceiver.NoSignal
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: "The last picture is shown dimmed. Video resumes by itself."
                color: root.cDim
                font.pixelSize: 13
            }
        }

        // ---- latency card ----------------------------------------------------------------------
        Rectangle {
            id: card
            visible: root.hud && root.live
            anchors { right: parent.right; top: parent.top; margins: 16 }
            width: 268
            height: body.implicitHeight + 28
            radius: 10
            color: "#E60B0E13"
            border.width: 1
            border.color: "#1FFFFFFF"

            Column {
                id: body
                anchors { left: parent.left; right: parent.right; top: parent.top; margins: 14 }
                spacing: 10

                Text {
                    text: "LATENCY"
                    color: root.cDim
                    font.pixelSize: 10
                    font.weight: Font.DemiBold
                    font.letterSpacing: 1.4
                }
                Row {
                    visible: receiver.stamped
                    spacing: 6
                    Text {
                        id: big
                        text: receiver.latencyMs.toFixed(receiver.latencyMs < 100 ? 1 : 0)
                        color: root.latencyColor(receiver.latencyMs)
                        font.pixelSize: 44
                        font.weight: Font.DemiBold
                        font.features: { "tnum": 1 }
                    }
                    Text {
                        anchors.baseline: big.baseline
                        text: "ms"
                        color: root.cDim
                        font.pixelSize: 16
                        font.weight: Font.Medium
                    }
                }
                Text {
                    visible: !receiver.stamped
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: "This stream carries no timestamps. Latency is measured with video-sender, which paints the capture time into the picture."
                    color: root.cDim
                    font.pixelSize: 12
                }

                Item {
                    visible: receiver.stamped
                    width: parent.width
                    height: 56
                    Rectangle { anchors.fill: parent; radius: 4; color: "#0FFFFFFF" }
                    StripChart {
                        id: chart
                        anchors.fill: parent
                        anchors.margins: 1
                        samples: receiver.latencyHistory
                        color: root.latencyColor(receiver.latencyMs)
                    }
                    Text {
                        anchors { left: parent.left; top: parent.top; margins: 4 }
                        text: chart.scaleMax.toFixed(0) + " ms"
                        color: root.cDim
                        font.pixelSize: 10
                        font.features: { "tnum": 1 }
                    }
                }

                Row {
                    visible: receiver.stamped
                    spacing: 22
                    Stat { label: "p95"; value: receiver.latencyP95.toFixed(1) }
                    Stat { label: "max"; value: receiver.latencyMax.toFixed(1) }
                    Stat { label: "to display"; value: receiver.displayMs > 0 ? receiver.displayMs.toFixed(1) : "-" }
                }
                Text {
                    visible: receiver.stamped
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: "Milliseconds from the frame entering the encoder to the decoded picture; \"to display\" runs to the buffer swap."
                    color: "#6F7A89"
                    font.pixelSize: 10
                    lineHeight: 1.15
                }
            }
        }
    }

    // ---- control bar ---------------------------------------------------------------------------
    Rectangle {
        id: bar
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: 56
        color: "#0D1015"
        Rectangle { anchors { left: parent.left; right: parent.right; top: parent.top } height: 1; color: "#1AFFFFFF" }

        Row {
            id: left
            anchors { left: parent.left; leftMargin: 16; verticalCenter: parent.verticalCenter }
            spacing: 18

            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 8
                Rectangle {
                    anchors.verticalCenter: parent.verticalCenter
                    width: 8; height: 8; radius: 4
                    color: root.statusColor()
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.statusWord()
                    color: root.statusColor()
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    font.letterSpacing: 1.2
                }
            }
            Stat {
                visible: root.live
                label: "picture"
                value: receiver.resolution.width + " x " + receiver.resolution.height
            }
            Stat { visible: root.live; label: "frames/s"; value: receiver.fps.toFixed(1) }
            Stat { visible: root.live; label: "Mbit/s"; value: (receiver.bitrateKbps / 1000).toFixed(2) }
            // Missing and damaged frames are known only for streams that carry video-sender's stamp.
            Stat {
                visible: root.live && receiver.stamped && root.width >= 1100
                label: "missing"
                value: receiver.missingFrames
                valueColor: receiver.missingFrames > 0 ? root.cWarn : root.cText
            }
            Stat {
                visible: root.live && receiver.stamped && root.width >= 1240
                label: "damaged"
                value: receiver.damagedFrames
                valueColor: receiver.damagedFrames > 0 ? root.cWarn : root.cText
            }
            Stat {
                visible: root.live && root.width >= 1100
                label: "lost packets"
                value: receiver.lostPackets
                valueColor: receiver.lostPackets > 0 ? root.cWarn : root.cText
            }
        }

        Row {
            anchors { right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
            spacing: 8

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                visible: root.width >= 1000
                width: Math.max(140, Math.min(230, root.width - left.width - 640))
                height: 30
                radius: 6
                color: "#12FFFFFF"
                border.width: 1
                border.color: address.activeFocus ? root.cAccent : "#1FFFFFFF"
                TextInput {
                    id: address
                    anchors { fill: parent; leftMargin: 10; rightMargin: 10 }
                    verticalAlignment: TextInput.AlignVCenter
                    clip: true
                    selectByMouse: true
                    color: root.cText
                    selectionColor: root.cAccent
                    font.pixelSize: 12
                    text: receiver.uri
                    onAccepted: { receiver.uri = text; receiver.start(); focus = false }
                }
            }
            Chip {
                anchors.verticalCenter: parent.verticalCenter
                primary: !receiver.running
                text: receiver.running ? "Stop" : "Connect"
                onClicked: {
                    if (receiver.running) { receiver.stop() } else { receiver.uri = address.text; receiver.start() }
                }
            }
            Rectangle { anchors.verticalCenter: parent.verticalCenter; width: 1; height: 24; color: "#1FFFFFFF" }
            Chip {
                anchors.verticalCenter: parent.verticalCenter
                text: "Low latency"
                checked: receiver.lowLatency
                onClicked: receiver.lowLatency = !receiver.lowLatency
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: "Jitter buffer"
                color: root.cDim
                font.pixelSize: 12
            }
            Repeater {
                model: [0, 20, 50, 100]
                Chip {
                    required property int modelData
                    anchors.verticalCenter: parent.verticalCenter
                    enabled: receiver.lowLatency
                    text: modelData
                    checked: receiver.lowLatency && receiver.jitterMs === modelData
                    onClicked: receiver.jitterMs = modelData
                }
            }
            Chip {
                anchors.verticalCenter: parent.verticalCenter
                enabled: receiver.lowLatency
                text: "Paced"
                checked: receiver.lowLatency && receiver.paced
                onClicked: receiver.paced = !receiver.paced
            }
        }
    }
}
