import QtQuick
import WinShun

// The 内置↔原样 switch in the header: a spreadsheet's table, or a switchable
// file's built-in face (a document's text, a font's specimen, a sound file
// playing, a mail's body, a kind's facts), against the handler's face; a
// web page's 结构↔源码 switch, an .svg's 图片↔源码 switch and a
// tree/timeline file's 树形/时间轴↔文本 switch, both faces built in.
FlatButton {
    id: button
    required property FilePreview preview
    property bool showLabel: false
    property real tipFloor: 0

    objectName: "previewSpreadsheet"
    visible: preview.svg || preview.html || preview.rowsFile
        || (preview.spreadsheet && (preview.delimited || preview.hasHandler || preview.fromInternet || !preview.tableMode))
        || (preview.switchable && (preview.hasHandler || preview.fromInternet || preview.handlerMode
            || preview.plain === FilePreview.HandlerFailed))
    enabled: preview.svg || preview.html || preview.rowsFile || preview.plain !== FilePreview.StaysLocked
    flat: true
    glyph: preview.svg ? (preview.sourceMode ? "ph:image" : "ph:code")
        : preview.html ? (preview.sourceMode ? "ph:file-text" : "ph:code")
        : preview.rowsFile ? (preview.rowsMode ? "ph:file-text" : "ph:list-bullets")
        : preview.switchable ? (preview.handlerMode ? "ph:file-text" : "ph:file-doc")
        : preview.tableMode ? "ph:file-xls" : "ph:table"
    readonly property string label: preview.svg
        ? preview.sourceMode ? qsTr("图片预览") : qsTr("源码预览")
        : preview.html
        ? preview.sourceMode ? qsTr("结构预览") : qsTr("源码预览")
        : preview.rowsFile
        ? preview.rowsMode ? qsTr("文本预览") : preview.subtitle ? qsTr("时间轴预览") : qsTr("树形预览")
        : preview.switchable
        ? preview.handlerMode ? qsTr("内置预览")
            : preview.fromInternet ? qsTr("解除锁定并原样预览")
            : preview.plain === FilePreview.HandlerFailed ? qsTr("重试原样预览") : qsTr("原样预览")
        : !preview.tableMode ? qsTr("内置预览") : preview.delimited ? qsTr("文本预览") : preview.fromInternet ? qsTr("解除锁定并原样预览") : qsTr("原样预览")
    text: showLabel ? label : ""
    Accessible.name: label
    onClicked: {
        tip.dismiss()
        if (preview.svg || preview.html)
            preview.toggleSource()
        else if (preview.rowsFile)
            preview.toggleRows()
        else if (preview.switchable)
            preview.toggleHandler()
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
