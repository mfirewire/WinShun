pragma ComponentBehavior: Bound
import QtQuick
import WinShun

// 复制全部 (GitHub #755): all of the preview's text as shown, one click,
// beside the preview's other buttons wherever it stands (the preview
// window, the search panel's 预览 tab, the clipboard's file preview). Only
// while the face has text to take whole (FilePreview.hasSelectableText).
// The host copies on copyRequested -- the clipboard's as a new entry, the
// others straight to the clipboard -- and the button says so for a moment.
FlatButton {
    id: button

    required property FilePreview preview
    signal copyRequested()

    objectName: "previewCopyAll"
    visible: preview.hasSelectableText
    flat: true
    glyph: copied.running ? "ph:check-circle" : "ph:copy"
    Accessible.name: qsTr("复制全部")
    onClicked: {
        // No word back from the host: only ask, and only say 已复制, when
        // there is text to copy (visible already says there is).
        if (preview.allText().length > 0) {
            copyRequested()
            copied.restart()
        }
    }

    Timer {
        id: copied
        interval: 1600
    }
    HoverTip {
        target: button.hovered ? button : null
        text: copied.running ? qsTr("已复制") : qsTr("复制全部已显示内容")
        dpr: button.dpr
    }
}
