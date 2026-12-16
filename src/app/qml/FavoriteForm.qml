pragma ComponentBehavior: Bound
import QtQuick
import WinShun

// Changing one favorite in the settings （收藏管理）: its name, its keyword
// and its group — for a command or keys favorite only those three, never
// the command itself — removing it (confirmed, its name shown), or naming
// a group, new or renamed. The backend
// (FavoritesSettings) checks and saves, or says what is wrong; the words
// stay in the dialog. Enter saves, Esc puts it away. As WebShortcutForm:
// the overlay keeps it in view, validation and actions always visible.
FocusScope {
    id: form
    property real dpr: Screen.devicePixelRatio // the window's, passed by a host that has it (GitHub #111)

    required property SettingsEditor editor
    // {mode: "edit", storeIndex, name, ownName, keyword, group, path} |
    // {mode: "remove", storeIndex, name, path} |
    // {mode: "createGroup"} | {mode: "renameGroup", groupId, name}
    property var request: ({ mode: "createGroup" })
    readonly property bool editing: request.mode === "edit"
    readonly property bool removing: request.mode === "remove"
    readonly property bool renaming: request.mode === "renameGroup"
    property string error
    // The group chosen for the favorite being edited ("" = 未分组）.
    property string chosenGroup: ""
    onRequestChanged: chosenGroup = request.group || "" // the request is copied in after creation
    readonly property var groupChoices: [{ id: "", name: qsTr("未分组") }].concat(editor.favorites.groups)

    signal finished()

    property bool closing: false

    function close() {
        closing = true
        finished()
    }

    function save() {
        const favorites = form.editor.favorites
        form.error = form.editing
                     ? favorites.save(form.request.storeIndex, nameField.text, keywordField.text, form.chosenGroup,
                                      form.request.path || "")
                     : form.removing ? favorites.remove(form.request.storeIndex, form.request.path || "")
                     : form.renaming ? favorites.renameGroup(form.request.groupId, nameField.text)
                                     : favorites.createGroup(nameField.text, true)
        if (form.error.length === 0)
            form.close()
    }

    focus: true
    Keys.onEscapePressed: form.close()
    Component.onCompleted: if (!removing) Qt.callLater(() => nameField.takeFocus())

    component Field: Column {
        id: field

        property string label
        property string hint
        property alias text: box.text
        property alias placeholder: box.placeholder

        signal accepted()

        function takeFocus() { box.takeFocus() }

        spacing: 4

        Row {
            width: field.width
            spacing: 8

            Text {
                width: 84
                height: box.height
                verticalAlignment: Text.AlignVCenter
                text: field.label
                color: Theme.text
                font.pixelSize: Theme.fontCaption
            }
            InputBox {
                dpr: form.dpr
                id: box
                width: field.width - 84 - parent.spacing
                onAccepted: field.accepted()
                onTextChanged: form.error = "" // an old complaint is stale once the field changes
            }
        }
        Text {
            visible: field.hint.length > 0
            x: 92
            width: field.width - x
            text: field.hint
            color: Theme.subtext
            font.pixelSize: Theme.fontCaption
            wrapMode: Text.Wrap
            lineHeight: 1.15
        }
    }

    Rectangle { // modal backdrop: page clicks and wheel events stay here
        anchors.fill: parent
        color: Theme.tok("scrim", Qt.rgba(0, 0, 0, Theme.dark ? 0.5 : 0.3))
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            hoverEnabled: true
            onWheel: (wheel) => wheel.accepted = true
        }
    }

    Item {
        id: card
        objectName: "favoriteFormCard"
        anchors.centerIn: parent
        width: Math.min(520, parent.width - 32)
        height: heading.height + fields.implicitHeight + footer.height + 56

        Hook { // the style's floating box (Theme.menuFrame)
            anchors.fill: parent
            part: Theme.menuFrame
            dpr: form.dpr
        }

        Text {
            id: heading
            x: 20
            y: 16
            width: parent.width - 40
            text: form.editing ? qsTr("编辑收藏") : form.removing ? qsTr("删除收藏")
                  : form.renaming ? qsTr("重命名分组") : qsTr("新建分组")
            color: Theme.text
            font.pixelSize: Theme.fontTitle
            font.weight: Theme.fontStrong
        }

        Column {
            id: fields
            x: 20
            y: heading.y + heading.height + 12
            width: parent.width - 40
            spacing: 8

            Text {
                objectName: "favoriteFormRemoveText"
                visible: form.removing
                width: parent.width
                text: qsTr("确定删除收藏“%1”吗？删了就没了。").arg(form.request.name || "")
                textFormat: Text.PlainText
                color: Theme.text
                font.pixelSize: Theme.fontBody
                wrapMode: Text.Wrap
            }
            Field {
                id: nameField
                visible: !form.removing
                objectName: "favoriteFormName"
                width: parent.width
                label: form.editing ? qsTr("名称") : qsTr("分组名称")
                placeholder: form.editing ? qsTr("不填就用它自己的名字") : qsTr("分组名称，如：工作")
                hint: form.editing && form.request.ownName ? qsTr("它自己的名字：%1").arg(form.request.ownName) : ""
                text: form.request.name || ""
                onAccepted: form.save()
            }
            Field {
                id: keywordField
                objectName: "favoriteFormKeyword"
                visible: form.editing
                width: parent.width
                label: qsTr("关键词")
                placeholder: qsTr("可选，例如 gz")
                hint: qsTr("只输入它，按 Enter 就打开")
                text: form.request.keyword || ""
                onAccepted: form.save()
            }
            Row {
                visible: form.editing
                width: parent.width
                spacing: 8

                Text {
                    width: 84
                    height: groupChoice.height
                    verticalAlignment: Text.AlignVCenter
                    text: qsTr("分组")
                    color: Theme.text
                    font.pixelSize: Theme.fontCaption
                }
                ChoiceBox {
                    id: groupChoice
                    objectName: "favoriteFormGroup"
                    dpr: form.dpr
                    width: Math.min(240, parent.width - 92)
                    model: form.groupChoices.map(choice => choice.name)
                    currentIndex: Math.max(0, form.groupChoices.findIndex(choice => choice.id === form.chosenGroup))
                    Accessible.name: qsTr("分组")
                    onActivated: (index) => form.chosenGroup = form.groupChoices[index].id
                }
            }
        }

        Column {
            id: footer
            x: 20
            width: parent.width - 40
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 16
            spacing: 6

            Text {
                objectName: "favoriteFormError"
                visible: form.error.length > 0
                width: parent.width
                text: form.error
                textFormat: Text.PlainText
                color: Theme.danger
                font.pixelSize: Theme.fontCaption
                wrapMode: Text.Wrap
            }

            Row {
                anchors.right: parent.right
                spacing: 8

                FlatButton {
                    dpr: form.dpr
                    objectName: "favoriteFormCancel"
                    text: qsTr("取消")
                    onClicked: form.close()
                }
                FlatButton {
                    dpr: form.dpr
                    objectName: "favoriteFormSave"
                    highlighted: true
                    text: form.removing ? qsTr("删除") : form.editing || form.renaming ? qsTr("保存") : qsTr("创建")
                    onClicked: form.save()
                }
            }
        }
    }
}
