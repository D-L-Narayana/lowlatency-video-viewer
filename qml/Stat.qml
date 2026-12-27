import QtQuick

// A caption above a value.
Column {
    property alias label: caption.text
    property alias value: figure.text
    property alias valueColor: figure.color
    spacing: 2
    Text {
        id: caption
        color: "#8D98A7"
        font.pixelSize: 10
        font.weight: Font.Medium
        font.letterSpacing: 0.6
        font.capitalization: Font.AllUppercase
    }
    Text {
        id: figure
        color: "#E8ECF1"
        font.pixelSize: 14
        font.weight: Font.DemiBold
        font.features: { "tnum": 1 }
    }
}
