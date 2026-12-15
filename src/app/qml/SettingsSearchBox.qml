import QtQuick
import WinShun

// The box above the settings' categories: the options on the right narrow
// down to those that fit as the words are typed (see SettingsSearch). ↑ and
// ↓ pick one of them, Enter goes to it, Esc clears the box.
Rectangle {
    id: box

    // What to look for: the text, and the letters an input method is still
    // composing ("jian'tie"), so that pinyin finds options before a
    // character is chosen.
    readonly property string query: input.text + composing
    readonly property string composing: input.preeditText.replace(/['\s]/g, "")
    readonly property bool empty: input.text.length === 0 && input.preeditText.length === 0
    readonly property bool editing: input.activeFocus

    signal moved(int delta) // ↑: -1, ↓: 1
    signal activated() // Enter
    signal escaped() // Esc with nothing typed

    function clear() { input.text = "" }
    function setText(text) { input.text = text } // App::openAiSettings: looks for a row by its title
    function focusAll() {
        input.forceActiveFocus(Qt.ShortcutFocusReason)
        input.selectAll()
    }

    // The window's, for the style's field and the key hint on whole device pixels.
    readonly property real dpr: Screen.devicePixelRatio

    implicitHeight: [32, 36, 40][Theme.step]
    radius: Theme.controlRadius
    color: "transparent" // the style's field draws it (below)

    Hook { // the style's search field (Theme.searchField, boxed): fill, edge, the focus mark
        id: fieldPart
        anchors.fill: parent
        part: Theme.searchField
        flat: false
        focused: input.activeFocus
        hovered: area.containsMouse
        dpr: box.dpr
    }

    MouseArea {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.IBeamCursor
        onPressed: (mouse) => {
            input.forceActiveFocus(Qt.MouseFocusReason)
            mouse.accepted = false // the field places the caret
        }
    }

    Glyph {
        x: 10
        anchors.verticalCenter: parent.verticalCenter
        glyph: "" // Search
        size: 18
        color: fieldPart.out("iconColor", Theme.subtext)
    }

    TextInput {
        id: input
        anchors.left: parent.left
        anchors.leftMargin: 36
        anchors.right: clearButton.visible ? clearButton.left : keyHint.visible ? keyHint.left : parent.right
        anchors.rightMargin: 6
        height: parent.height
        verticalAlignment: TextInput.AlignVCenter
        clip: true
        activeFocusOnTab: true
        color: fieldPart.out("textColor", Theme.text)
        font.pixelSize: Theme.fontBody
        selectByMouse: true
        selectionColor: Theme.textSelection
        selectedTextColor: Theme.text
        // The style's caret colour, where it has one (Qt's own caret otherwise).
        cursorDelegate: fieldPart.out("caretColor", "transparent").a > 0 ? caretPart : null
        Component {
            id: caretPart
            Caret { color: fieldPart.out("caretColor", Theme.text); dpr: box.dpr }
        }
        maximumLength: 100

        Accessible.role: Accessible.EditableText
        Accessible.name: placeholder.text

        Keys.onUpPressed: box.moved(-1)
        Keys.onDownPressed: box.moved(1)
        Keys.onReturnPressed: box.activated()
        Keys.onEnterPressed: box.activated()
        Keys.onEscapePressed: {
            if (input.text.length > 0)
                box.clear()
            else
                box.escaped()
        }

        Text {
            id: placeholder
            anchors.fill: parent
            verticalAlignment: Text.AlignVCenter
            text: qsTr("查找设置")
            color: fieldPart.out("placeholderColor", Theme.faint)
            font: input.font
            elide: Text.ElideRight
            visible: box.empty
        }
    }

    Rectangle { // clears the box
        id: clearButton
        visible: !box.empty
        anchors.right: parent.right
        anchors.rightMargin: 4
        anchors.verticalCenter: parent.verticalCenter
        width: 28
        height: 28
        radius: Theme.controlRadius
        color: "transparent"

        Hook { // the style's key, flat until hovered (Theme.keySurface)
            id: clearPart
            anchors.fill: parent
            part: Theme.keySurface
            hovered: clearArea.containsMouse
            pressed: clearArea.pressed
            flat: true
            role: "toolbar"
            dpr: box.dpr
        }

        Glyph {
            anchors.centerIn: parent
            anchors.verticalCenterOffset: clearPart.out("contentOffsetY", 0)
            inkScale: clearPart.out("contentScale", 1)
            glyph: "" // Cancel
            size: 14
            color: clearPart.out("foreground", clearArea.containsMouse ? Theme.text : Theme.subtext)
        }

        MouseArea {
            id: clearArea
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                box.clear()
                input.forceActiveFocus(Qt.MouseFocusReason)
            }
        }
    }

    Item { // the key that gets here, while nothing is typed
        id: keyHint
        visible: box.empty && !input.activeFocus
        // On whole device pixels: a keycap on a half one is soft on its sides.
        x: Theme.snap(parent.width - 7 - width, box.dpr)
        y: Theme.snap((parent.height - height) / 2, box.dpr)
        width: Theme.snapUp(keyText.implicitWidth + 10, box.dpr)
        height: [20, 22, 24][Theme.step]

        Hook { // the style's key cap (Theme.keyHint): it only tells, never pressed
            id: keyCap
            anchors.fill: parent
            part: keyHint.visible ? Theme.keyHint : null
            dpr: box.dpr
        }

        Text {
            id: keyText
            x: Theme.snap((keyHint.width - width) / 2, box.dpr)
            y: Theme.snap((keyHint.height - height) / 2 + keyCap.out("contentOffsetY", 0), box.dpr)
            text: "Ctrl+F"
            color: keyCap.out("foreground", Theme.faint)
            font.pixelSize: Theme.fontCaption
        }
    }

}
