import QtQuick

// A small button; `checked` gives it the selected look.
Rectangle {
    id: chip
    property alias text: label.text
    property bool checked: false
    property bool primary: false
    property color accent: "#4DA3FF"
    signal clicked()

    implicitWidth: label.implicitWidth + 22
    implicitHeight: 30
    radius: 6
    opacity: enabled ? 1.0 : 0.4
    color: primary ? (area.pressed ? Qt.darker(accent, 1.25) : accent)
         : checked ? Qt.rgba(accent.r, accent.g, accent.b, 0.20)
         : area.containsMouse ? "#1FFFFFFF" : "#12FFFFFF"
    border.width: 1
    border.color: checked && !primary ? accent : "#1FFFFFFF"

    Text {
        id: label
        anchors.centerIn: parent
        color: chip.primary ? "#06101C" : chip.checked ? "#DCEBFF" : "#C9D1DB"
        font.pixelSize: 12
        font.weight: chip.primary || chip.checked ? Font.DemiBold : Font.Medium
        font.features: { "tnum": 1 }
    }
    MouseArea {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: chip.clicked()
    }
}
