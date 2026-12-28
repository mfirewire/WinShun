import QtQuick
import WinShun

FlatButton {
    id: button
    required property FilePreview preview
    property bool showLabel: false
    property real tipFloor: 0

    objectName: "previewSpreadsheet"
    visible: preview.spreadsheet && (preview.delimited || preview.hasHandler || preview.fromInternet || !preview.tableMode)
    flat: true
    glyph: preview.tableMode ? "ph:file-xls" : "ph:table"
    readonly property string label: !preview.tableMode ? qsTr("内置预览") : preview.delimited ? qsTr("文本预览") : preview.fromInternet ? qsTr("解除锁定并原样预览") : qsTr("原样预览")
    text: showLabel ? label : ""
    Accessible.name: label
    onClicked: {
        tip.dismiss()
        preview.toggleTable()
    }
    HoverTip {
        id: tip
        target: button.hovered ? button : null
        text: button.Accessible.name
        dpr: button.dpr
        host: button.preview
        floor: button.tipFloor
    }
}
