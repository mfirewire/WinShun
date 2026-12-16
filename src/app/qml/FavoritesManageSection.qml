pragma ComponentBehavior: Bound
import QtQuick
import WinShun

// 收藏管理 (lean Q2, minimal): the favorites renamed, given keywords,
// put in groups and removed (confirmed), and the drop-pie switch.
// Adding, ordering, import/export and the rest of the old page stay gone;
// favorites are
// still added where they are found. Editing itself is FavoriteForm's,
// opened by the settings window (the signals below).
SettingsSection {
    id: section
    objectName: "favoritesManageSection"
    required property SettingsEditor editor
    readonly property FavoritesSettings favorites: editor.favorites
    readonly property var selectedGroupObj: {
        const id = favorites.selectedGroup
        return id.length > 0 && id !== favorites.ungroupedKey
               ? favorites.groups.find(group => group.id === id) ?? null : null
    }

    signal editRequested(var item)
    signal removeRequested(var item)
    signal createGroupRequested()
    signal renameGroupRequested(var group)

    title: qsTr("收藏管理")
    glyph: "\uE734" // FavoriteStar
    note: qsTr("改收藏的名字和关键词，把它们分到组里，也可以删除。添加收藏在搜索结果上右键“加入收藏夹”；新建命令、排序、导入导出不在这里。")

    // One group to show: 全部, a group, or 未分组 (as the old page's pills).
    component GroupPill: Item {
        id: pill

        required property string label
        required property int count
        required property bool active
        property bool isAll: false
        signal activated()

        readonly property real lead: surface.out("leadingInset", 0) > 0 ? surface.out("leadingInset", 0) : 10
        implicitWidth: Theme.snapUp(lead + pillRow.implicitWidth + 10, section.dpr)
        implicitHeight: 28
        opacity: enabled ? 1 : 0.45
        activeFocusOnTab: enabled
        Accessible.role: Accessible.RadioButton
        Accessible.name: qsTr("%1，%2 项").arg(label).arg(count)
        Accessible.checked: active
        Accessible.onPressAction: if (pill.enabled) pill.activated()
        Keys.onSpacePressed: if (pill.enabled) pill.activated()
        Keys.onReturnPressed: if (pill.enabled) pill.activated()
        Keys.onEnterPressed: if (pill.enabled) pill.activated()

        Hook {
            id: surface
            anchors.fill: parent
            part: Theme.chipSurface
            checked: pill.active
            hovered: pillArea.containsMouse
            pressed: pillArea.pressed
            isAll: pill.isAll
            role: "group"
            dpr: section.dpr
        }
        Row {
            id: pillRow
            x: pill.lead
            anchors.verticalCenter: parent.verticalCenter
            anchors.verticalCenterOffset: surface.out("contentOffsetY", 0)
            spacing: 5

            Text {
                id: pillLabel
                text: pill.label
                textFormat: Text.PlainText
                color: surface.out("foreground", pill.active && !pill.isAll ? Theme.accentText
                                                : pill.active || pillArea.containsMouse ? Theme.text : Theme.subtext)
                font.pixelSize: Theme.fontCaption
                font.weight: surface.out("fontWeight", pill.active ? Theme.fontStrong : Font.Normal)
            }
            Text {
                text: pill.count
                textFormat: Text.PlainText
                color: pill.active ? pillLabel.color : Theme.faint
                opacity: pill.active ? 0.8 : 1
                font.pixelSize: Theme.fontCaption
            }
        }
        Rectangle {
            visible: pill.activeFocus
            anchors.fill: parent
            anchors.margins: -2
            radius: Theme.chipRadius + 2
            color: "transparent"
            border.width: 2
            border.color: Theme.text
        }
        MouseArea {
            id: pillArea
            anchors.fill: parent
            enabled: pill.enabled
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: pill.activated()
        }
    }

    SettingRow {
        title: qsTr("收藏分组")
        keywords: qsTr("收藏;分组;未分组;新建分组;重命名分组;favorite;group").split(";")
        description: qsTr("选一个分组，下面只列这个分组里的收藏")

        FlatButton {
            objectName: "favoriteCreateGroup"
            dpr: section.dpr
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("新建分组")
            enabled: section.favorites.groups.length < section.favorites.maxGroups
            onClicked: section.createGroupRequested()
        }
        FlatButton {
            objectName: "favoriteRenameGroup"
            dpr: section.dpr
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("重命名分组")
            enabled: section.selectedGroupObj !== null
            onClicked: section.renameGroupRequested(section.selectedGroupObj)
        }

        body: [
            Flow {
                width: parent.width
                spacing: 6

                GroupPill {
                    objectName: "favoriteGroupTab-all"
                    label: qsTr("全部")
                    count: section.favorites.items.length
                    active: section.favorites.selectedGroup.length === 0
                    isAll: true
                    onActivated: section.favorites.selectedGroup = ""
                }
                Repeater {
                    model: section.favorites.groups

                    delegate: GroupPill {
                        required property var modelData
                        objectName: "favoriteGroupTab-" + modelData.id
                        label: modelData.name
                        count: modelData.count
                        active: section.favorites.selectedGroup === modelData.id
                        onActivated: section.favorites.selectedGroup = modelData.id
                    }
                }
                GroupPill {
                    objectName: "favoriteGroupTab-ungrouped"
                    label: qsTr("未分组")
                    count: section.favorites.ungroupedCount
                    // Nothing ungrouped: greyed out, but a selection already
                    // on it stays (the backend keeps it chosen).
                    enabled: section.favorites.ungroupedCount > 0
                    active: section.favorites.selectedGroup === section.favorites.ungroupedKey
                    onActivated: section.favorites.selectedGroup = section.favorites.ungroupedKey
                }
            },
            Text {
                visible: section.favorites.message.length > 0
                width: parent.width
                text: section.favorites.message
                textFormat: Text.PlainText
                color: Theme.subtext
                font.pixelSize: Theme.fontCaption
                wrapMode: Text.Wrap
            }
        ]
    }

    SettingRow {
        title: qsTr("收藏")
        keywords: qsTr("收藏;改名;名称;关键词;编辑;命令;favorite;keyword;rename").split(";")
        inner: section.favorites.items.map(item => item.name + (item.keyword ? " " + item.keyword : ""))
        description: qsTr("改名字、关键词和所属分组；命令收藏只改这三项，不改命令本身")

        body: [
            Text {
                visible: section.favorites.visibleItems.length === 0
                width: parent.width
                text: section.favorites.items.length === 0
                      ? qsTr("还没有收藏，在搜索结果上右键“加入收藏夹”")
                      : section.favorites.selectedGroup === section.favorites.ungroupedKey
                        ? qsTr("没有未分组的收藏")
                        : qsTr("这个分组里还没有收藏")
                color: Theme.faint
                font.pixelSize: Theme.fontCaption
                wrapMode: Text.Wrap
            },
            Column {
                width: parent.width

                Repeater {
                    model: section.favorites.visibleItems

                    delegate: Item {
                        id: favoriteRow
                        required property var modelData
                        objectName: "favoriteManageRow-" + modelData.storeIndex
                        width: parent.width
                        height: 36

                        Text {
                            id: nameText
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            width: Math.max(80, parent.width - keywordText.implicitWidth
                                            - groupText.implicitWidth - editButton.width
                                            - deleteButton.width - 44)
                            text: favoriteRow.modelData.name
                            textFormat: Text.PlainText
                            color: Theme.text
                            font.pixelSize: Theme.fontBody
                            elide: Text.ElideRight
                        }
                        Text {
                            id: keywordText
                            anchors.left: nameText.right
                            anchors.leftMargin: 12
                            anchors.verticalCenter: parent.verticalCenter
                            visible: favoriteRow.modelData.keyword.length > 0
                            text: favoriteRow.modelData.keyword
                            textFormat: Text.PlainText
                            color: Theme.subtext
                            font.pixelSize: Theme.fontCaption
                        }
                        Text {
                            id: groupText
                            anchors.right: editButton.left
                            anchors.rightMargin: 12
                            anchors.verticalCenter: parent.verticalCenter
                            text: favoriteRow.modelData.groupName.length > 0
                                  ? favoriteRow.modelData.groupName : qsTr("未分组")
                            textFormat: Text.PlainText
                            color: Theme.faint
                            font.pixelSize: Theme.fontCaption
                        }
                        FlatButton {
                            id: editButton
                            objectName: "favoriteManageEdit-" + favoriteRow.modelData.storeIndex
                            dpr: section.dpr
                            anchors.right: deleteButton.left
                            anchors.rightMargin: 4
                            anchors.verticalCenter: parent.verticalCenter
                            implicitHeight: 28
                            flat: true
                            text: qsTr("编辑")
                            Accessible.name: qsTr("编辑收藏“%1”").arg(favoriteRow.modelData.name)
                            onClicked: section.editRequested(favoriteRow.modelData)
                        }
                        FlatButton {
                            id: deleteButton
                            objectName: "favoriteManageDelete-" + favoriteRow.modelData.storeIndex
                            dpr: section.dpr
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            implicitHeight: 28
                            flat: true
                            text: qsTr("删除")
                            Accessible.name: qsTr("删除收藏“%1”").arg(favoriteRow.modelData.name)
                            onClicked: section.removeRequested(favoriteRow.modelData)
                        }
                    }
                }
            }
        ]
    }

    SettingRow {
        title: qsTr("拖文件时按 ` 键，弹出收藏圆盘")
        keywords: qsTr("收藏;圆盘;拖放;拖文件;放进去;drop;pie;favorite").split(";")
        description: qsTr("拖着文件或文件夹时按 1 左边的 ` 键，收藏的文件夹围着指针弹出，移到一个上面松手就放进去；以管理员身份运行时不生效")

        ToggleSwitch {
            objectName: "favoriteDropPieSwitch"
            dpr: section.dpr
            checked: section.editor.dropPie
            Accessible.name: qsTr("拖文件时按 ` 键，弹出收藏圆盘")
            onToggled: (on) => section.editor.dropPie = on
        }
    }
}
