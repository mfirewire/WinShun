import QtQuick
import WinShun

// The 内置↔原样 switch in the header: a spreadsheet's table, or a
// document's extracted text, against the handler's laid-out face.
FlatButton {
    id: button
    required property FilePreview preview
    property bool showLabel: false
    property real tipFloor: 0

    objectName: "previewSpreadsheet"
    visible: (preview.spreadsheet && (preview.delimited || preview.hasHandler || preview.fromInternet || !preview.tableMode))
        || (preview.document && (preview.hasHandler || preview.fromInternet || preview.handlerMode
            || preview.plain === FilePreview.HandlerFailed))
    enabled: preview.plain !== FilePreview.StaysLocked
    flat: true
    glyph: preview.document ? (preview.handlerMode ? "ph:file-text" : "ph:file-doc")
        : preview.tableMode ? "ph:file-xls" : "ph:table"
    readonly property string label: preview.document
        ? preview.handlerMode ? qsTr("内置预览")
            : preview.fromInternet ? qsTr("解除锁定并原样预览")
            : preview.plain === FilePreview.HandlerFailed ? qsTr("重试原样预览") : qsTr("原样预览")
        : !preview.tableMode ? qsTr("内置预览") : preview.delimited ? qsTr("文本预览") : preview.fromInternet ? qsTr("解除锁定并原样预览") : qsTr("原样预览")
    text: showLabel ? label : ""
    Accessible.name: label
    onClicked: {
        tip.dismiss()
        if (preview.document)
            preview.toggleDocument()
        else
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
