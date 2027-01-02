pragma ComponentBehavior: Bound

import QtQuick
import WinShun

// What a FilePreview shows, without a frame: a picture fitted in (the wheel
// zooms, a double click goes to its own size and back), a video playing
// (VideoPreview), the start of a text
// file, the files inside an archive, a document through the handler
// Explorer's preview pane uses (a
// window of its own over the content area, see PreviewHost), a PDF's pages
// where there is none (PdfPreview), or a large
// thumbnail and what is known about the file. In the preview's own window
// (PreviewWindow.qml) and in the search panel's 预览 tab (ContentPreviewView,
// GitHub #224), the same.
Item {
    id: body

    required property FilePreview preview
    required property real dpr
    property int padding: 16
    property real resizeMargin: 0

    function onPixel(v) { return Math.round(v * dpr) / dpr }

    // Left heading-outline sidebar for Markdown documents with >= 2 headings
    // (GitHub #843), and the same rail for a code file with >= 2 symbols
    // (heuristic, FilePreview.codeSymbols): a click brings its line into
    // sight. Declared on body, not inside faces below: the rails and the
    // text faces read them as body.showMarkdownOutline / body.showCodeOutline.
    readonly property bool showMarkdownOutline: markdown.shown && body.preview.markdownOutline
        && body.preview.markdownHeadings.length >= 2 && body.width >= 560
    readonly property bool showCodeOutline: lines.shown && body.preview.codeSymbols.length >= 2
        && body.width >= 560
    readonly property int markdownOutlineWidth: 192 // multiple of 4: whole device pixels at 100/125/150/175 %

    clip: true

    // The faces, under a member's bar when a file inside an archive shows
    // in its list's place (memberBar below).
    Item {
        id: faces
        anchors.fill: parent
        anchors.topMargin: memberBar.visible ? memberBar.height : 0

    // Ctrl+A took the whole text (FilePreview.selectAll): draw it whole,
    // the rows and blocks off the screen with the rest.
    Connections {
        target: body.preview
        function onSelectAllRequested() {
            if (lines.shown && lines.count > 0)
                lines.pick(0, 0, lines.count - 1, body.preview.lineAt(lines.count - 1).length)
            else if (hex.shown && hexList.count > 0)
                hexList.pick(0, 0, hexList.count - 1, body.preview.hexRowAt(hexList.count - 1).length)
            else if (markdown.shown)
                markdown.showAllPick()
        }
    }

    Loader {
        anchors.fill: parent
        anchors.margins: 8
        active: body.preview.kind === FilePreview.Table
        sourceComponent: Item {
            ListView {
                id: sheets
                width: parent.width
                height: visible ? 28 : 0
                visible: count > 1
                orientation: ListView.Horizontal
                clip: true
                spacing: 4
                model: body.preview.sheetNames
                RowWheel { view: sheets }
                delegate: ContentChip {
                    required property int index
                    required property string modelData
                    objectName: "previewSheet" + index
                    text: modelData
                    maximumWidth: Math.min(280, sheets.width)
                    checked: grid.tableModel.activeSheet === index
                    checkable: false
                    focusPolicy: Qt.NoFocus
                    onClicked: if (!checked) body.preview.showSheet(index)
                    Accessible.role: Accessible.RadioButton
                    Accessible.checked: checked
                }
            }
            ContentTableView {
                id: grid
                objectName: "previewTable"
                anchors.fill: parent
                anchors.topMargin: sheets.visible ? sheets.height + 6 : 0
                preview: body.preview
                textView: true
                dpr: body.dpr
            }
            // The pointer in the table, for Ctrl+A: over the grid (its
            // header bar and the blank under a short sheet count), not
            // over the sheet chips above it. No cursorShape: the grid's
            // own (a column edge's split) stands. A click in a cell is
            // the interacted word (ContentTableView's rowMouse).
            Item {
                objectName: "previewTableHover"
                property var capturedPreview: null
                Component.onCompleted: capturedPreview = body.preview
                Component.onDestruction: if (capturedPreview) capturedPreview.setPointerInText(FilePreview.TableFace, false)
                anchors.fill: grid
                anchors.rightMargin: 14 // the scroll bar's strip is not the text
                HoverHandler {
                    enabled: body.preview.kind === FilePreview.Table
                    onHoveredChanged: body.preview.setPointerInText(FilePreview.TableFace, hovered)
                }
            }
        }
    }

    // A font collection's faces: one chip each, the specimen's checked;
    // another face is drawn in the reader's process again.
    ListView {
        id: fontFaces
        objectName: "previewFontFaces"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: 8
        height: visible ? 28 : 0
        visible: body.preview.kind === FilePreview.Picture && body.preview.fontFaces.length > 1
        orientation: ListView.Horizontal
        clip: true
        spacing: 4
        z: 2
        model: body.preview.fontFaces
        RowWheel { view: fontFaces }
        delegate: ContentChip {
            required property int index
            required property string modelData
            objectName: "previewFontFace" + index
            text: modelData.length > 0 ? modelData : qsTr("字体 %1").arg(index + 1)
            maximumWidth: Math.min(280, fontFaces.width)
            checked: body.preview.fontFaceIndex === index
            checkable: false
            focusPolicy: Qt.NoFocus
            onClicked: if (!checked) body.preview.showFontFace(index)
            Accessible.role: Accessible.RadioButton
            Accessible.checked: checked
        }
    }

    // A picture: fitted in, never larger than its own size (one pixel of
    // it on one of the screen's); the wheel zooms about the pointer, a
    // double click toggles fitted and its own size.
    Flickable {
        id: picture
        readonly property bool shown: body.preview.kind === FilePreview.Picture
        readonly property size natural: Qt.size(body.preview.imageSize.width / body.dpr,
                                                body.preview.imageSize.height / body.dpr)
        readonly property real fitScale: natural.width > 0 && natural.height > 0
            ? Math.min(1, (width - 2 * body.padding) / natural.width, (height - 2 * body.padding) / natural.height) : 1
        property real zoom: 0 // 0: fitted
        readonly property real scale: zoom > 0 ? zoom : fitScale
        readonly property bool atNative: Math.abs(scale - 1) < 0.0001

        function zoomAt(factor, px, py) { // px, py: in the view
            const old = scale
            const next = Math.max(Math.min(fitScale, 0.05), Math.min(16, old * factor))
            if (Math.abs(next - old) < 0.0001)
                return
            const cx = (contentX + px - image.x) / old
            const cy = (contentY + py - image.y) / old
            zoom = next
            returnToBounds()
            contentX = Math.max(0, Math.min(contentWidth - width, image.x + cx * next - px))
            contentY = Math.max(0, Math.min(contentHeight - height, image.y + cy * next - py))
        }

        visible: shown
        anchors.fill: parent
        anchors.topMargin: fontFaces.visible ? fontFaces.height + 8 : 0
        contentWidth: Math.max(width, natural.width * scale + 2 * body.padding)
        contentHeight: Math.max(height, natural.height * scale + 2 * body.padding)
        boundsBehavior: Flickable.StopAtBounds
        interactive: zoom > 0 && (contentWidth > width || contentHeight > height)

        Connections {
            target: body.preview
            function onContentChanged() { picture.zoom = 0; picture.contentX = 0; picture.contentY = 0 }
        }

        // An .svg's transparent parts over a checkerboard, so a white
        // drawing is not lost on a light window nor a black one on a dark
        // window; other pictures keep the window's own ground. Only the
        // part of the picture in view is painted, the squares a fixed
        // 10 logical pixels on screen however far it is zoomed, anchored
        // to the picture so they travel with it as it is panned.
        Canvas {
            id: checker
            objectName: "previewSvgChecker"
            visible: picture.shown && body.preview.svg
            readonly property real cell: 10
            x: Math.max(image.x, picture.contentX)
            y: Math.max(image.y, picture.contentY)
            width: Math.max(0, Math.min(image.x + image.width, picture.contentX + picture.width) - x)
            height: Math.max(0, Math.min(image.y + image.height, picture.contentY + picture.height) - y)
            onXChanged: requestPaint()
            onYChanged: requestPaint()
            onWidthChanged: requestPaint()
            onHeightChanged: requestPaint()
            onVisibleChanged: if (visible) requestPaint()
            readonly property bool dark: Theme.dark
            onDarkChanged: requestPaint()
            onPaint: {
                const ctx = getContext("2d")
                ctx.fillStyle = dark ? "#3d3d3d" : "#ffffff"
                ctx.fillRect(0, 0, width, height)
                ctx.fillStyle = dark ? "#2b2b2b" : "#cfcfcf"
                const dx = x - image.x
                const dy = y - image.y
                const col0 = Math.floor(dx / cell)
                for (let rowY = -(dy % cell), row = Math.floor(dy / cell); rowY < height; rowY += cell, ++row)
                    for (let colX = -(dx % cell) + ((row + col0) % 2 === 0 ? cell : 0); colX < width; colX += cell * 2)
                        ctx.fillRect(colX, rowY, cell, cell)
            }
        }

        Image {
            id: image
            objectName: "previewPicture"
            // On whole device pixels: at its own size, each of its pixels on one of the screen's.
            x: body.onPixel(Math.max(body.padding, (picture.contentWidth - width) / 2))
            y: body.onPixel(Math.max(body.padding, (picture.contentHeight - height) / 2))
            width: body.onPixel(picture.natural.width * picture.scale)
            height: body.onPixel(picture.natural.height * picture.scale)
            source: picture.shown ? body.preview.imageUrl : ""
            cache: false
            fillMode: Image.Stretch
            smooth: !picture.atNative
            mipmap: !picture.atNative && picture.scale < 1
        }

        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onWheel: (event) => {
                const steps = event.angleDelta.y / 120
                if (steps !== 0)
                    picture.zoomAt(Math.pow(1.2, steps), event.x, event.y)
            }
        }
        TapHandler {
            // A member picture: one tap back to the list, as upstream has
            // it; a double tap still zooms (the single tap waits it out).
            exclusiveSignals: TapHandler.DoubleTap
            onTapped: {
                if (body.preview.archiveMember >= 0)
                    body.preview.closeArchiveMember()
            }
            onDoubleTapped: (eventPoint) => {
                if (picture.zoom > 0)
                    picture.zoom = 0
                else
                    picture.zoomAt(1 / picture.scale, eventPoint.position.x, eventPoint.position.y)
            }
        }
    }
    ListScrollBar {
        objectName: "previewPictureBar"
        visible: picture.shown
        dpr: body.dpr
        flickable: picture
        anchors.right: parent.right
        anchors.rightMargin: body.resizeMargin
        anchors.top: parent.top
        anchors.bottom: parent.bottom
    }

    // The start of a text file, a line a row (long ones in pieces): numbered, monospaced, wrapped.
    // Picked with the mouse (the area over it; it does not flick), across rows;
    // Ctrl+C in the launcher copies it (FilePreview.selectedText).
    ListView {
        id: lines
        objectName: "previewTextLines"
        readonly property bool shown: body.preview.kind === FilePreview.Text && !body.preview.markdownRendered
        readonly property int digits: Math.max(2, String(body.preview.lineCount).length)
        readonly property real numberWidth: digitMetrics.advanceWidth * digits + 12

        // What is picked: from where the press was (the anchor) to where
        // the mouse is (the focus), each a row and a position in it.
        property int anchorRow: 0
        property int anchorPos: 0
        property int focusRow: 0
        property int focusPos: 0
        readonly property bool backwards: focusRow < anchorRow || (focusRow === anchorRow && focusPos < anchorPos)
        readonly property int fromRow: backwards ? focusRow : anchorRow
        readonly property int fromPos: backwards ? focusPos : anchorPos
        readonly property int toRow: backwards ? anchorRow : focusRow
        readonly property int toPos: backwards ? anchorPos : focusPos

        function pick(aRow: int, aPos: int, fRow: int, fPos: int) {
            anchorRow = aRow
            anchorPos = aPos
            focusRow = fRow
            focusPos = fPos
            body.preview.setSelection(fromRow, fromPos, toRow, toPos)
        }
        // The row and position under (x, y) of this view; above or below it, the start or end of the row at its edge.
        function pointAt(x: real, y: real): var {
            if (count === 0)
                return null
            const row = indexAt(1, contentY + Math.max(0, Math.min(height - 1, y)))
            if (row < 0) // under the last row
                return {row: count - 1, pos: itemAtIndex(count - 1)?.length ?? 0}
            const item = itemAtIndex(row)
            if (!item)
                return null
            return {row: row, pos: y < 0 ? 0 : y >= height ? item.length : item.positionAt(x, y)}
        }

        visible: shown
        anchors.fill: parent
        anchors.leftMargin: body.showCodeOutline ? body.markdownOutlineWidth : 0
        anchors.topMargin: 8
        anchors.bottomMargin: why.visible ? why.height : 8
        clip: true
        model: shown ? body.preview.lines : null
        boundsBehavior: Flickable.StopAtBounds
        reuseItems: true

        TextMetrics {
            id: digitMetrics
            font: lineFont.font
            text: "0"
        }
        // Chinese and other words Consolas has no letters for: from one
        // font for the whole line, not a different one now and then (a
        // character's own fallback mixed two weights in a line).
        Text {
            id: lineFont
            visible: false
            font.family: "Consolas"
            font.pixelSize: Theme.uiCaption + 1
            font.contextFontMerging: true
        }

        // The colours of code, data files and Markdown (GitHub #291), by
        // syntax::Kind: comment, string, number, keyword, type, key, tag;
        // Markdown's headings (three), strong, emphasis, code, link, quote
        // and its marks. Each reads on the card in its theme (>= 4.5:1).
        readonly property list<color> syntaxColors: Theme.dark
            ? ["#8B949E", "#7EE787", "#FFA657", "#D2A8FF", "#79C0FF", "#79C0FF", "#D2A8FF",
               Theme.text, Theme.text, Theme.text, Theme.text, Theme.text, "#FFA657", "#58A6FF", Theme.subtext, Theme.faint]
            : ["#636C76", "#116329", "#953800", "#8250DF", "#0550AE", "#0550AE", "#8250DF",
               Theme.text, Theme.text, Theme.text, Theme.text, Theme.text, "#953800", "#0969DA", Theme.subtext, Theme.faint]

        // The words searched for (GitHub #482): a marker's fill with the
        // text's own colour on it, bold. A colour alone was one more among
        // the colours of code (a blue word in a blue string). Both read
        // on the fill at 4.5:1 or more; the line of the first of them,
        // which is brought into sight, has a band across the card.
        readonly property color markFill: Theme.dark ? "#7A5A00" : "#FFE08A"
        readonly property color markText: Theme.dark ? "#FFFFFF" : "#1B1B1B"

        Connections {
            target: body.preview
            function onContentChanged() {
                lines.pick(0, 0, 0, 0)
                // The page of a PDF that was being looked at (togglePages);
                // else the first line with a word searched for in it, in sight.
                const start = body.preview.startRow
                const row = start > 0 ? start : body.preview.firstMarkRow
                if (lines.shown && row > 0)
                    Qt.callLater(() => lines.positionViewAtIndex(Math.min(row, lines.count - 1),
                                                                 start > 0 ? ListView.Beginning : ListView.Center))
            }
        }

        delegate: Item {
            id: line
            required property int index
            // Asked of the preview by row, anew with every text (revision):
            // a row kept for reuse and given the same number again in the
            // next file's list keeps what the model told it before.
            readonly property string content: (body.preview.revision, body.preview.lineAt(index))
            readonly property int number: (body.preview.revision, body.preview.lineNumberAt(index))
            // syntax::LineRole: 1 log error, 2 warn, 3 debug, 4 diff
            // added, 5 diff removed, 6 diff hunk, 7 diff header.
            readonly property int role: (body.preview.revision, body.preview.roleAt(index))
            readonly property int length: lineText.length
            readonly property bool inPick: index >= lines.fromRow && index <= lines.toRow
            readonly property int pickFrom: inPick && index === lines.fromRow ? lines.fromPos : 0
            readonly property int pickTo: !inPick ? 0 : index === lines.toRow ? lines.toPos : lineText.length
            width: lines.width
            height: lineText.height

            Rectangle { // a diff line's ground: green added, red removed
                anchors.fill: parent
                visible: line.role === 4 || line.role === 5
                color: line.role === 4 ? (Theme.dark ? "#12261A" : "#E6F4EA")
                                       : (Theme.dark ? "#2B1618" : "#FDECEA")
            }
            Rectangle { // the line the list's match is on
                anchors.fill: parent
                visible: (body.preview.revision, line.index === body.preview.firstMarkRow)
                color: Theme.hover
            }

            function positionAt(x: real, y: real): int {
                const p = lines.mapToItem(lineText, x, y)
                return lineText.positionAt(p.x, p.y)
            }
            function wordAt(position: int): var {
                lineText.cursorPosition = position
                lineText.selectWord()
                return {from: lineText.selectionStart, to: lineText.selectionEnd}
            }
            function showPick() { lineText.select(pickFrom, pickTo) }
            onPickFromChanged: showPick()
            onPickToChanged: showPick()
            Component.onCompleted: showPick()
            ListView.onReused: showPick()

            Text {
                width: lines.numberWidth
                horizontalAlignment: Text.AlignRight
                text: line.number > 0 ? line.number : ""
                color: Theme.faint
                font: lineFont.font
            }
            TextEdit {
                id: lineText
                x: lines.numberWidth + 12
                width: lines.width - x - body.padding
                text: line.content
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
                readOnly: true
                activeFocusOnPress: false
                persistentSelection: true
                selectionColor: Theme.textSelection
                selectedTextColor: Theme.text
                color: line.role === 1 ? (Theme.dark ? "#FF7B72" : "#B42318")
                     : line.role === 2 ? (Theme.dark ? "#E3B341" : "#8A6100")
                     : line.role === 3 ? Theme.faint
                     : line.role === 6 ? (Theme.dark ? "#58A6FF" : "#0969DA")
                     : Theme.text
                font.family: lineFont.font.family
                font.pixelSize: lineFont.font.pixelSize
                font.contextFontMerging: true
                font.weight: line.role === 7 ? Theme.fontStrong : Font.Normal
            }
            LineHighlighter {
                textDocument: lineText.textDocument
                spans: (body.preview.revision, body.preview.spansAt(line.index))
                marks: (body.preview.revision, body.preview.marksAt(line.index))
                colors: lines.syntaxColors
                markColor: lines.markText
                markFill: lines.markFill
                basePixelSize: lineFont.font.pixelSize
            }
        }
    }
    MouseArea {
        id: picker
        objectName: "previewTextPicker"
        property real lastX: 0
        property real lastY: 0
        visible: lines.shown
        anchors.fill: lines
        acceptedButtons: Qt.LeftButton
        cursorShape: Qt.IBeamCursor
        function extend() {
            const at = lines.pointAt(lastX, lastY)
            if (at)
                lines.pick(lines.anchorRow, lines.anchorPos, at.row, at.pos)
        }
        onPressed: (mouse) => {
            if (mouse.source !== Qt.MouseEventNotSynthesized) { // touch flicks the text
                mouse.accepted = false
                return
            }
            body.preview.markTextInteracted() // Ctrl+A is the preview's from here
            const at = lines.pointAt(mouse.x, mouse.y)
            if (at)
                lines.pick(at.row, at.pos, at.row, at.pos)
        }
        onPositionChanged: (mouse) => {
            if (!pressed)
                return
            lastX = mouse.x
            lastY = mouse.y
            extend()
        }
        onDoubleClicked: (mouse) => {
            const at = lines.pointAt(mouse.x, mouse.y)
            const item = at ? lines.itemAtIndex(at.row) : null
            if (item) {
                const word = item.wordAt(at.pos)
                lines.pick(at.row, word.from, at.row, word.to)
            }
        }
        // Held beyond the top or bottom edge, the text runs on.
        Timer {
            interval: 30
            repeat: true
            running: picker.pressed && (picker.lastY < 0 || picker.lastY > picker.height)
            onTriggered: {
                const step = Math.min(60, 4 + Math.abs(picker.lastY < 0 ? picker.lastY : picker.lastY - picker.height) / 4)
                lines.contentY = Math.max(lines.originY, Math.min(lines.originY + lines.contentHeight - lines.height,
                                                                     lines.contentY + (picker.lastY < 0 ? -step : step)))
                picker.extend()
            }
        }
    }
    // The pointer in the text, for Ctrl+A (FilePreview.setPointerInText):
    // an overlay the face's own size, never the ListView itself (a handler
    // there may land in its content). The scroll bar's strip is not the
    // text: the right margin leaves it out, and the bar stays above.
    Item {
        objectName: "previewTextHover"
        property var capturedPreview: null
        Component.onCompleted: capturedPreview = body.preview
        Component.onDestruction: if (capturedPreview) capturedPreview.setPointerInText(FilePreview.LinesFace, false)
        visible: lines.shown
        anchors.fill: lines
        anchors.rightMargin: 14
        HoverHandler {
            enabled: lines.shown
            cursorShape: Qt.IBeamCursor // as the picker under it
            onHoveredChanged: body.preview.setPointerInText(FilePreview.LinesFace, hovered)
        }
    }
    ListScrollBar {
        dpr: body.dpr
        visible: lines.shown && lines.contentHeight > lines.height // none when it all fits
        flickable: lines
        anchors.right: parent.right
        anchors.rightMargin: body.resizeMargin
        anchors.top: lines.top
        anchors.bottom: lines.bottom
    }

    // Read-only hex dump for binary files (GitHub #895): offset + grouped hex
    // bytes + printable ASCII in a virtualized list. Auto-switches from 16 to 8
    // bytes/row in narrow windows so columns stay aligned with no wrapping or
    // horizontal clipping at any DPI scale or UI size.
    Item {
        id: hex
        objectName: "previewHexView"
        readonly property bool shown: body.preview.kind === FilePreview.Hex
        readonly property int sidePad: width < 420 ? 12 : body.padding
        readonly property real rightReserve: Math.max(sidePad, body.resizeMargin + 16)
        readonly property real usableWidth: Math.max(0, width - sidePad - rightReserve)
        readonly property int targetBytes: usableWidth >= hexSample16.advanceWidth ? 16 : 8
        // Keep font size even so 150% DPI renders crisp whole physical pixels.
        readonly property int fontSize: targetBytes === 8 && usableWidth < hexSample8.advanceWidth && Theme.uiCaption > 12
            ? 12 : Theme.uiCaption
        readonly property real rowHeight: body.onPixel(Math.max(hexSampleRow.implicitHeight, fontSize + 6))
        readonly property list<color> hexColors: [Theme.faint, Theme.subtext]

        function syncColumns() {
            if (shown && width > 0)
                body.preview.hexRows.bytesPerRow = targetBytes
        }

        visible: shown
        anchors.fill: parent
        Accessible.role: Accessible.Pane
        Accessible.name: qsTr("十六进制预览")
        onShownChanged: syncColumns()
        onTargetBytesChanged: syncColumns()
        onWidthChanged: syncColumns()
        Component.onCompleted: syncColumns()

        Text {
            id: hexBaseFont
            visible: false
            font.family: "Consolas"
            font.pixelSize: Theme.uiCaption
        }
        Text {
            id: hexFont
            visible: false
            font.family: "Consolas"
            font.pixelSize: hex.fontSize
            font.contextFontMerging: true
        }
        Text {
            id: hexSampleRow
            visible: false
            font: hexFont.font
            text: "00000000"
        }
        TextMetrics {
            id: hexSample16
            font: hexBaseFont.font
            text: "00000000  00 01 02 03 04 05 06 07  08 09 0A 0B 0C 0D 0E 0F  0123456789ABCDEF"
        }
        TextMetrics {
            id: hexSample8
            font: hexBaseFont.font
            text: "00000000  00 01 02 03  04 05 06 07  01234567"
        }
        TextMetrics {
            id: hexOffsetCol
            font: hexFont.font
            text: "00000000"
        }
        TextMetrics {
            id: hexBytesStart
            font: hexFont.font
            text: "00000000  "
        }
        TextMetrics {
            id: hexAsciiStart
            font: hexFont.font
            text: "00000000  " + body.preview.hexRows.hexHeader + "  "
        }

        Item {
            id: hexHead
            objectName: "previewHexHeader"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: body.onPixel(Math.max(28, hexOffsetLabel.implicitHeight + 12))
            Accessible.role: Accessible.Grouping

            Text {
                id: hexOffsetLabel
                objectName: "previewHexOffsetHeader"
                x: hex.sidePad
                y: body.onPixel((parent.height - height) / 2)
                width: hexOffsetCol.advanceWidth + 4
                text: qsTr("偏移")
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: Theme.faint
                font: hexFont.font
            }
            Text {
                id: hexBytesLabel
                objectName: "previewHexBytesHeader"
                x: hex.sidePad + hexBytesStart.advanceWidth
                y: body.onPixel((parent.height - height) / 2)
                text: body.preview.hexRows.hexHeader
                textFormat: Text.PlainText
                color: Theme.faint
                font: hexFont.font
            }
            Text {
                id: hexAsciiLabel
                objectName: "previewHexAsciiHeader"
                x: hex.sidePad + hexAsciiStart.advanceWidth
                y: body.onPixel((parent.height - height) / 2)
                width: Math.max(0, parent.width - x - hex.sidePad)
                text: "ASCII"
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: Theme.faint
                font: hexFont.font
            }
            Hook {
                anchors.bottom: parent.bottom
                width: parent.width
                height: Theme.edge(body.dpr)
                part: Theme.separator
                dpr: body.dpr
            }
        }

        ListView {
            id: hexList
            objectName: "previewHexRows"
            property int anchorRow: 0
            property int anchorPos: 0
            property int focusRow: 0
            property int focusPos: 0
            readonly property bool backwards: focusRow < anchorRow || (focusRow === anchorRow && focusPos < anchorPos)
            readonly property int fromRow: backwards ? focusRow : anchorRow
            readonly property int fromPos: backwards ? focusPos : anchorPos
            readonly property int toRow: backwards ? anchorRow : focusRow
            readonly property int toPos: backwards ? anchorPos : focusPos

            function pick(aRow: int, aPos: int, fRow: int, fPos: int) {
                anchorRow = aRow
                anchorPos = aPos
                focusRow = fRow
                focusPos = fPos
                body.preview.setSelection(fromRow, fromPos, toRow, toPos)
            }
            function pointAt(x: real, y: real): var {
                if (count === 0)
                    return null
                const row = indexAt(1, contentY + Math.max(0, Math.min(height - 1, y)))
                if (row < 0)
                    return {row: count - 1, pos: itemAtIndex(count - 1)?.length ?? 0}
                const item = itemAtIndex(row)
                if (!item)
                    return null
                return {row: row, pos: y < 0 ? 0 : y >= height ? item.length : item.positionAt(x, y)}
            }

            anchors.top: hexHead.bottom
            anchors.topMargin: 4
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 6
            clip: true
            model: hex.shown ? body.preview.hexRows : null
            boundsBehavior: Flickable.StopAtBounds
            reuseItems: true
            Accessible.role: Accessible.List
            Accessible.name: qsTr("十六进制内容")

            Connections {
                target: body.preview
                function onContentChanged() {
                    hexList.pick(0, 0, 0, 0)
                    if (hex.shown)
                        hexList.positionViewAtBeginning()
                }
            }
            Connections {
                target: body.preview.hexRows
                function onLayoutChanged() { hexList.pick(0, 0, 0, 0) }
            }

            delegate: Item {
                id: hexRow
                required property int index
                readonly property int rev: body.preview.revision
                readonly property int bpr: body.preview.hexRows.bytesPerRow
                readonly property string content: (rev, bpr, body.preview.hexRowAt(index))
                readonly property int length: hexRowText.length
                readonly property bool inPick: (hexList.fromRow !== hexList.toRow || hexList.fromPos !== hexList.toPos)
                    && index >= hexList.fromRow && index <= hexList.toRow
                readonly property int pickFrom: inPick && index === hexList.fromRow ? hexList.fromPos : 0
                readonly property int pickTo: !inPick ? 0 : index === hexList.toRow ? hexList.toPos : hexRowText.length

                width: hexList.width
                height: hex.rowHeight
                Accessible.role: Accessible.ListItem
                Accessible.name: content

                function positionAt(x: real, y: real): int {
                    const p = hexList.mapToItem(hexRowText, x, y)
                    return hexRowText.positionAt(Math.max(0, Math.min(hexRowText.width, p.x)),
                                                 Math.max(0, Math.min(hexRowText.height, p.y)))
                }
                function wordAt(position: int): var {
                    hexRowText.cursorPosition = position
                    hexRowText.selectWord()
                    return {from: hexRowText.selectionStart, to: hexRowText.selectionEnd}
                }
                function showPick() { hexRowText.select(pickFrom, pickTo) }
                onPickFromChanged: showPick()
                onPickToChanged: showPick()
                Component.onCompleted: showPick()
                ListView.onReused: showPick()

                TextEdit {
                    id: hexRowText
                    x: hex.sidePad
                    y: body.onPixel((parent.height - height) / 2)
                    width: Math.max(1, hexList.width - hex.sidePad - hex.rightReserve)
                    text: hexRow.content
                    textFormat: TextEdit.PlainText
                    wrapMode: TextEdit.NoWrap
                    readOnly: true
                    activeFocusOnPress: false
                    persistentSelection: true
                    selectionColor: Theme.textSelection
                    selectedTextColor: Theme.text
                    color: Theme.text
                    font: hexFont.font
                }
                LineHighlighter {
                    textDocument: hexRowText.textDocument
                    spans: (hexRow.rev, hexRow.bpr, body.preview.hexSpansAt(hexRow.index))
                    colors: hex.hexColors
                    basePixelSize: hexFont.font.pixelSize
                }
            }
        }
        MouseArea {
            id: hexPicker
            objectName: "previewHexPicker"
            property real lastX: 0
            property real lastY: 0
            visible: hex.shown
            anchors.fill: hexList
            acceptedButtons: Qt.LeftButton
            cursorShape: Qt.IBeamCursor

            ListWheelScroll {
                view: hexList
                lineHeight: hex.rowHeight
                snapRows: true
                animate: SystemTheme.animations
            }

            function extend() {
                const at = hexList.pointAt(lastX, lastY)
                if (at)
                    hexList.pick(hexList.anchorRow, hexList.anchorPos, at.row, at.pos)
            }
            onPressed: (mouse) => {
                if (mouse.source !== Qt.MouseEventNotSynthesized) {
                    mouse.accepted = false
                    return
                }
                body.preview.markTextInteracted()
                const at = hexList.pointAt(mouse.x, mouse.y)
                if (at)
                    hexList.pick(at.row, at.pos, at.row, at.pos)
            }
            onPositionChanged: (mouse) => {
                if (!pressed)
                    return
                lastX = mouse.x
                lastY = mouse.y
                extend()
            }
            onDoubleClicked: (mouse) => {
                const at = hexList.pointAt(mouse.x, mouse.y)
                const item = at ? hexList.itemAtIndex(at.row) : null
                if (item) {
                    const word = item.wordAt(at.pos)
                    hexList.pick(at.row, word.from, at.row, word.to)
                }
            }
            Timer {
                interval: 30
                repeat: true
                running: hexPicker.pressed && (hexPicker.lastY < 0 || hexPicker.lastY > hexPicker.height)
                onTriggered: {
                    const step = Math.min(60, 4 + Math.abs(hexPicker.lastY < 0 ? hexPicker.lastY : hexPicker.lastY - hexPicker.height) / 4)
                    hexList.contentY = Math.max(hexList.originY, Math.min(hexList.originY + hexList.contentHeight - hexList.height,
                                                                          hexList.contentY + (hexPicker.lastY < 0 ? -step : step)))
                    hexPicker.extend()
                }
            }
        }
        Item {
            objectName: "previewHexHover"
            property var capturedPreview: null
            Component.onCompleted: capturedPreview = body.preview
            Component.onDestruction: if (capturedPreview) capturedPreview.setPointerInText(FilePreview.HexFace, false)
            visible: hex.shown
            anchors.fill: hexList
            anchors.rightMargin: 14 // the scroll bar's strip, as the lines'
            HoverHandler {
                enabled: hex.shown
                cursorShape: Qt.IBeamCursor
                onHoveredChanged: body.preview.setPointerInText(FilePreview.HexFace, hovered)
            }
        }
        ListScrollBar {
            objectName: "previewHexBar"
            dpr: body.dpr
            visible: hex.shown && hexList.contentHeight > hexList.height
            flickable: hexList
            anchors.right: parent.right
            anchors.rightMargin: body.resizeMargin
            anchors.top: hexList.top
            anchors.bottom: hexList.bottom
        }
    }

    Item {
        id: mdOutlineRail
        objectName: "previewMarkdownOutline"
        visible: body.showMarkdownOutline
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: why.visible ? why.top : parent.bottom
        width: visible ? body.markdownOutlineWidth : 0
        clip: true
        Accessible.role: Accessible.Pane
        Accessible.name: qsTr("文档目录")

        Rectangle {
            anchors.fill: parent
            color: Theme.layer
            opacity: Theme.backdrop && SystemTheme.materials ? 0.6 : 1
        }

        Text {
            id: mdOutlineHeader
            x: 12
            y: 10
            width: parent.width - 24
            text: qsTr("目录")
            textFormat: Text.PlainText
            elide: Text.ElideRight
            color: Theme.faint
            font.pixelSize: Theme.uiSmall
            font.weight: Theme.fontStrong
        }

        ListView {
            id: mdOutlineList
            objectName: "previewMarkdownOutlineList"
            anchors.left: parent.left
            anchors.right: mdOutlineRule.left
            anchors.top: mdOutlineHeader.bottom
            anchors.topMargin: 6
            anchors.bottom: parent.bottom
            bottomMargin: 8
            spacing: 2
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: body.showMarkdownOutline ? body.preview.markdownHeadings : []
            Accessible.role: Accessible.List
            Accessible.name: qsTr("文档目录")

            ListWheelScroll {
                view: mdOutlineList
                logicalPixelSteps: true
                animate: SystemTheme.animations
            }

            delegate: Item {
                id: headingItem
                objectName: "previewMarkdownHeading"
                required property int index
                required property var modelData
                readonly property bool current: markdown.currentHeading === index
                readonly property real indentPx: 10 + (modelData.indent ?? 0) * 10

                function jump() {
                    markdown.cancelFlick()
                    markdown.currentHeading = index
                    markdown.positionViewAtIndex(modelData.block, ListView.Beginning)
                }

                width: mdOutlineList.width
                height: Math.max(26, headingLabel.implicitHeight + 10)
                Accessible.role: Accessible.ListItem
                Accessible.name: modelData.title ?? ""
                Accessible.onPressAction: jump()

                Rectangle {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    radius: Theme.smallControlRadius
                    color: headingItem.current ? Theme.selection : headingArea.containsMouse ? Theme.hover : "transparent"
                }

                Text {
                    id: headingLabel
                    anchors.left: parent.left
                    anchors.leftMargin: headingItem.indentPx + 4
                    anchors.right: parent.right
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    text: headingItem.modelData.title ?? ""
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: headingItem.current ? Theme.accent : (headingItem.modelData.indent ?? 0) === 0 ? Theme.text : Theme.subtext
                    font.pixelSize: Theme.uiCaption
                    font.weight: headingItem.current || (headingItem.modelData.indent ?? 0) === 0 ? Theme.fontStrong : Font.Normal
                    font.contextFontMerging: true
                }

                MouseArea {
                    id: headingArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: headingItem.jump()
                }
            }
        }

        ListScrollBar {
            objectName: "previewMarkdownOutlineBar"
            dpr: body.dpr
            visible: body.showMarkdownOutline && mdOutlineList.contentHeight > mdOutlineList.height
            flickable: mdOutlineList
            anchors.right: mdOutlineRule.left
            anchors.top: mdOutlineList.top
            anchors.bottom: mdOutlineList.bottom
        }

        Hook {
            id: mdOutlineRule
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: Theme.edge(body.dpr)
            part: Theme.separator
            orientation: Qt.Vertical
            dpr: body.dpr
        }
    }


    Item {
        id: codeOutlineRail
        objectName: "previewCodeOutline"
        visible: body.showCodeOutline
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: why.visible ? why.top : parent.bottom
        width: visible ? body.markdownOutlineWidth : 0
        clip: true
        Accessible.role: Accessible.Pane
        Accessible.name: qsTr("符号大纲")

        Rectangle {
            anchors.fill: parent
            color: Theme.layer
            opacity: Theme.backdrop && SystemTheme.materials ? 0.6 : 1
        }
        Text {
            x: 12
            y: 10
            width: parent.width - 24
            text: qsTr("大纲")
            textFormat: Text.PlainText
            elide: Text.ElideRight
            color: Theme.faint
            font.pixelSize: Theme.uiSmall
            font.weight: Theme.fontStrong
        }
        ListView {
            id: codeOutlineList
            objectName: "previewCodeOutlineList"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.topMargin: 36
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 8
            spacing: 2
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: body.showCodeOutline ? body.preview.codeSymbols : []
            Accessible.role: Accessible.List
            Accessible.name: qsTr("符号大纲")

            ListWheelScroll {
                view: codeOutlineList
                logicalPixelSteps: true
                animate: SystemTheme.animations
            }
            delegate: Item {
                id: symbolItem
                objectName: "previewCodeSymbol"
                required property int index
                required property var modelData
                function jump() {
                    lines.positionViewAtIndex(Math.min(modelData.row, lines.count - 1),
                                              ListView.Beginning)
                }
                width: codeOutlineList.width
                height: Math.max(26, symbolLabel.implicitHeight + 10)
                Accessible.role: Accessible.ListItem
                Accessible.name: modelData.title ?? ""
                Accessible.onPressAction: jump()

                Rectangle {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    radius: Theme.smallControlRadius
                    color: symbolArea.containsMouse ? Theme.hover : "transparent"
                }
                Text {
                    id: symbolLabel
                    anchors.left: parent.left
                    anchors.leftMargin: 14 + (symbolItem.modelData.indent ?? 0) * 10
                    anchors.right: parent.right
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    text: symbolItem.modelData.title ?? ""
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: (symbolItem.modelData.indent ?? 0) === 0 ? Theme.text : Theme.subtext
                    font.pixelSize: Theme.uiCaption
                    font.weight: (symbolItem.modelData.indent ?? 0) === 0 ? Theme.fontStrong : Font.Normal
                    font.contextFontMerging: true
                }
                MouseArea {
                    id: symbolArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: symbolItem.jump()
                }
            }
        }
        Hook {
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: Theme.edge(body.dpr)
            part: Theme.separator
            orientation: Qt.Vertical
            dpr: body.dpr
        }
    }

    // A Markdown file laid out as virtualized blocks (GitHub #691): parsed off
    // the GUI thread into Rich / Code / Image / Rule chunks so long documents
    // with tables and local images open in milliseconds and resize/scroll smoothly.
    ListView {
        id: markdown
        objectName: "previewMarkdown"
        readonly property bool shown: body.preview.markdownRendered
        readonly property real ruleWidth: Theme.edge(body.dpr)
        property int currentHeading: 0

        function syncCurrentHeading() {
            if (!body.showMarkdownOutline || count === 0)
                return
            const headings = body.preview.markdownHeadings
            if (headings.length === 0)
                return
            const topBlock = indexAt(body.padding + 1, contentY + 24)
            if (topBlock < 0)
                return
            let active = 0
            for (let i = 0; i < headings.length; ++i) {
                if (headings[i].block <= topBlock)
                    active = i
                else
                    break
            }
            if (currentHeading !== active) {
                currentHeading = active
                mdOutlineList.positionViewAtIndex(active, ListView.Contain)
            }
        }
        onContentYChanged: syncCurrentHeading()

        // Cross-block selection: anchor/focus block index and character position.
        property int anchorBlock: 0
        property int anchorPos: 0
        property string anchorHeadText: ""
        property string anchorTailText: ""
        property int focusBlock: 0
        property int focusPos: 0
        readonly property bool backwards: focusBlock < anchorBlock || (focusBlock === anchorBlock && focusPos < anchorPos)
        readonly property int fromBlock: backwards ? focusBlock : anchorBlock
        readonly property int fromPos: backwards ? focusPos : anchorPos
        readonly property int toBlock: backwards ? anchorBlock : focusBlock
        readonly property int toPos: backwards ? anchorPos : focusPos

        function clearPick() {
            anchorBlock = 0
            anchorPos = 0
            anchorHeadText = ""
            anchorTailText = ""
            focusBlock = 0
            focusPos = 0
            body.preview.setMarkdownSelection(0, 0, 0, 0)
        }
        // All of it drawn picked (Ctrl+A): the fields alone, the C++ pick
        // already standing. Never pick(): it writes the first and last
        // blocks' slices back, and a last block off the screen would write
        // an empty slice over its words. The focus past every block's end;
        // a delegate takes no more than its length (pickTo).
        function showAllPick() {
            anchorBlock = 0
            anchorPos = 0
            anchorHeadText = ""
            anchorTailText = ""
            focusBlock = Math.max(0, count - 1)
            focusPos = 2147483647
        }
        function setAnchor(aBlock: int, aPos: int) {
            const item = itemAtIndex(aBlock)
            anchorHeadText = item ? item.sliceText(0, aPos) : ""
            anchorTailText = item ? item.sliceText(aPos, item.length) : ""
            pick(aBlock, aPos, aBlock, aPos)
        }
        function pick(aBlock: int, aPos: int, fBlock: int, fPos: int) {
            anchorBlock = aBlock
            anchorPos = aPos
            focusBlock = fBlock
            focusPos = fPos
            if (fromBlock === toBlock && fromPos === toPos) {
                body.preview.setMarkdownSelection(0, 0, 0, 0)
                return
            }
            const firstItem = itemAtIndex(fromBlock)
            const lastItem = itemAtIndex(toBlock)
            if (fromBlock === toBlock) {
                const slice = firstItem ? firstItem.sliceText(fromPos, toPos) : ""
                body.preview.setMarkdownSelection(fromBlock, fromPos, toBlock, toPos, slice)
            } else {
                const firstSlice = firstItem ? firstItem.sliceText(fromPos, firstItem.length)
                    : (fromBlock === anchorBlock ? anchorTailText : "")
                const lastSlice = lastItem ? lastItem.sliceText(0, toPos)
                    : (toBlock === anchorBlock ? anchorHeadText : "")
                body.preview.setMarkdownSelection(fromBlock, fromPos, toBlock, toPos, firstSlice, lastSlice)
            }
        }
        function pointAt(x: real, y: real): var {
            if (count === 0)
                return null
            const clampedY = Math.max(0, Math.min(height - 1, y))
            const row = indexAt(Math.max(1, x), contentY + clampedY)
            if (row < 0) {
                const fallback = y < 0 ? 0 : count - 1
                const item = itemAtIndex(fallback)
                return {block: fallback, pos: y < 0 ? 0 : (item ? item.length : 0)}
            }
            const item = itemAtIndex(row)
            if (!item)
                return null
            return {block: row, pos: y < 0 ? 0 : y >= height ? item.length : item.positionAt(x, y)}
        }
        function linkUnder(x: real, y: real): string {
            if (count === 0)
                return ""
            const row = indexAt(Math.max(1, x), contentY + y)
            if (row < 0)
                return ""
            const item = itemAtIndex(row)
            return item ? item.linkAt(x, y) : ""
        }

        visible: shown
        anchors.left: mdOutlineRail.right
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.topMargin: 8
        anchors.bottomMargin: why.visible ? why.height : 8
        clip: true
        model: shown ? body.preview.markdownBlockCount : 0
        boundsBehavior: Flickable.StopAtBounds
        reuseItems: true
        cacheBuffer: 480
        Accessible.role: Accessible.Pane

        Connections {
            target: body.preview
            function onContentChanged() {
                markdown.contentY = 0
                markdown.currentHeading = 0
                markdown.clearPick()
            }
        }

        delegate: Item {
            id: mdBlock
            required property int index
            readonly property int rev: body.preview.revision
            readonly property int blockKind: (rev, body.preview.markdownBlockKind(index))
            readonly property string blockText: (rev, body.preview.markdownBlockText(index))
            readonly property url imageUrl: (rev, body.preview.markdownBlockImageUrl(index))
            readonly property size imageSize: (rev, body.preview.markdownBlockImageSize(index))
            readonly property real topGap: (rev, body.preview.markdownBlockTopGap(index))
            readonly property real bottomGap: (rev, body.preview.markdownBlockBottomGap(index))
            readonly property real innerWidth: Math.max(40, markdown.width - 2 * body.padding)
            readonly property TextEdit activeEditor: blockKind === 0 ? richText : blockKind === 1 ? codeText : null
            readonly property int length: activeEditor ? activeEditor.length : 0
            readonly property bool inPick: (markdown.fromBlock !== markdown.toBlock || markdown.fromPos !== markdown.toPos)
                && index >= markdown.fromBlock && index <= markdown.toBlock
            readonly property int pickFrom: !inPick ? 0 : index > markdown.fromBlock ? 0 : markdown.fromPos
            readonly property int pickTo: !inPick ? 0 : index < markdown.toBlock ? length : Math.min(length, markdown.toPos)
            property bool richHasImages: false

            Accessible.role: Accessible.Grouping
            width: markdown.width
            height: topGap + bottomGap + (blockKind === 0 ? richText.implicitHeight
                : blockKind === 1 ? codeCard.height
                : blockKind === 2 ? mdImage.height
                : ruleBar.height)

            function positionAt(x: real, y: real): int {
                if (!activeEditor)
                    return 0
                const p = markdown.mapToItem(activeEditor, x, y)
                return activeEditor.positionAt(Math.max(0, Math.min(activeEditor.width, p.x)),
                                               Math.max(0, Math.min(activeEditor.height, p.y)))
            }
            function wordAt(pos: int): var {
                if (!activeEditor)
                    return {from: 0, to: 0}
                activeEditor.cursorPosition = Math.max(0, Math.min(activeEditor.length, pos))
                activeEditor.selectWord()
                return {from: activeEditor.selectionStart, to: activeEditor.selectionEnd}
            }
            function sliceText(from: int, to: int): string {
                if (!activeEditor)
                    return ""
                const a = Math.max(0, Math.min(activeEditor.length, from))
                const b = Math.max(a, Math.min(activeEditor.length, to))
                return b > a ? activeEditor.getText(a, b) : ""
            }
            function linkAt(x: real, y: real): string {
                if (blockKind !== 0)
                    return ""
                const p = markdown.mapToItem(richText, x, y)
                if (p.x < 0 || p.y < 0 || p.x > richText.width || p.y > richText.height)
                    return ""
                return richText.linkAt(p.x, p.y)
            }
            function showPick() {
                if (blockKind === 0)
                    richText.select(pickFrom, pickTo)
                else if (blockKind === 1)
                    codeText.select(pickFrom, pickTo)
            }
            function restyleRich() {
                if (blockKind !== 0 || !visible)
                    return
                // After install()+setContent() (refreshRich): the document
                // styled is the guarded one, never a TextEdit-owned one.
                richHasImages = body.preview.styleMarkdownBlock(richText.textDocument, richText.width, Theme.accent,
                    Theme.tagFill, Qt.alpha(Theme.subtext, 0.35), Theme.background, markdown.ruleWidth)
                showPick()
            }
            // The block's source goes only into the guarded document
            // (MarkdownDocument), which loads no picture from outside the
            // file's folder; never text:/baseUrl: on the TextEdit itself.
            // A reused delegate keeps its guarded document and is given the
            // new block's content + an explicit restyle (guarded setContent
            // does not emit textChanged); nothing is detached on pooling.
            function refreshRich() {
                if (blockKind !== 0)
                    return
                guarded.setContent(body.preview.markdownBase, blockText)
                restyleRich()
            }

            onPickFromChanged: showPick()
            onPickToChanged: showPick()
            onLengthChanged: if (inPick) showPick()
            ListView.onPooled: {
                visible = false
                richHasImages = false
            }
            onBlockTextChanged: Qt.callLater(refreshRich)
            onBlockKindChanged: Qt.callLater(refreshRich)
            ListView.onReused: {
                visible = true
                Qt.callLater(refreshRich)
                showPick()
            }
            Component.onCompleted: {
                Qt.callLater(refreshRich)
                showPick()
            }

            // Kind 0: Rich Markdown chunk (heading, paragraph, list, blockquote, table)
            TextEdit {
                id: richText
                visible: mdBlock.blockKind === 0
                x: body.padding
                y: mdBlock.topGap
                width: mdBlock.innerWidth
                // No text:/baseUrl:/textFormat: see refreshRich above.
                wrapMode: TextEdit.Wrap
                readOnly: true
                activeFocusOnPress: false
                selectByMouse: false
                persistentSelection: true
                color: Theme.text
                selectionColor: Theme.textSelection
                selectedTextColor: Theme.text
                font.pixelSize: Theme.uiBody + 1
                font.contextFontMerging: true

                readonly property string styleKey: Theme.text + "|" + Theme.accent + "|" + Theme.tagFill + "|" + Theme.background + "|" + markdown.ruleWidth
                onStyleKeyChanged: if (mdBlock.blockKind === 0) Qt.callLater(mdBlock.restyleRich)
                MarkdownDocument {
                    id: guarded
                    textDocument: richText.textDocument
                    // Guarded first, before any source is given.
                    Component.onCompleted: guarded.install()
                }
                onWidthChanged: {
                    if (mdBlock.richHasImages)
                        body.preview.resizeMarkdownBlockImages(textDocument, width)
                }
            }

            // Kind 1: Fenced code block in a rounded tinted card (sliced long blocks join seamlessly)
            Rectangle {
                id: codeCard
                readonly property bool joinAbove: mdBlock.blockKind === 1 && mdBlock.index > 0
                    && mdBlock.topGap === 0 && (mdBlock.rev, body.preview.markdownBlockKind(mdBlock.index - 1)) === 1
                readonly property bool joinBelow: mdBlock.blockKind === 1 && mdBlock.bottomGap === 0
                visible: mdBlock.blockKind === 1
                x: body.padding
                y: mdBlock.topGap
                width: mdBlock.innerWidth
                height: codeText.implicitHeight + (joinAbove ? 0 : 8) + (joinBelow ? 0 : 8)
                topLeftRadius: joinAbove ? 0 : 6
                topRightRadius: joinAbove ? 0 : 6
                bottomLeftRadius: joinBelow ? 0 : 6
                bottomRightRadius: joinBelow ? 0 : 6
                color: Theme.tagFill

                TextEdit {
                    id: codeText
                    x: 12
                    y: codeCard.joinAbove ? 0 : 8
                    width: parent.width - 24
                    textFormat: TextEdit.PlainText
                    text: mdBlock.blockKind === 1 ? mdBlock.blockText : ""
                    wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
                    readOnly: true
                    activeFocusOnPress: false
                    selectByMouse: false
                    persistentSelection: true
                    color: Theme.text
                    selectionColor: Theme.textSelection
                    selectedTextColor: Theme.text
                    font.family: "Consolas"
                    font.pixelSize: Theme.uiCaption + 1
                    font.contextFontMerging: true
                }
                LineHighlighter {
                    textDocument: codeText.textDocument
                    spans: mdBlock.blockKind === 1 ? (mdBlock.rev, body.preview.markdownBlockSpans(mdBlock.index)) : []
                    colors: lines.syntaxColors
                    basePixelSize: codeText.font.pixelSize
                }
            }

            // Kind 2: Standalone local image (decoded asynchronously, zero GUI-thread disk I/O)
            Image {
                id: mdImage
                readonly property real natW: mdBlock.imageSize.width > 0 ? mdBlock.imageSize.width : 1
                readonly property real natH: mdBlock.imageSize.height > 0 ? mdBlock.imageSize.height : 1
                // Height capped at 1600 (prepare already scales imageSize
                // down; this keeps the delegate bounded whatever arrives):
                // an extreme-aspect picture narrows instead of towering.
                readonly property real shownW: Math.min(natW, mdBlock.innerWidth, 1600 * natW / natH)
                visible: mdBlock.blockKind === 2
                x: body.padding
                y: mdBlock.topGap
                width: body.onPixel(shownW)
                height: body.onPixel(natH * shownW / natW)
                source: mdBlock.blockKind === 2 ? mdBlock.imageUrl : ""
                asynchronous: true
                cache: true
                mipmap: true
                smooth: true
                fillMode: Image.PreserveAspectFit
                // Decode width capped so the decoded height stays bounded
                // too (1600 * natW / natH keeps decode height <= 1600).
                sourceSize.width: Math.max(1, Math.min(Math.round(natW), 1600, Math.round(1600 * natW / natH)))
            }

            // Kind 3: Crisp 1-device-pixel horizontal rule
            Rectangle {
                id: ruleBar
                visible: mdBlock.blockKind === 3
                x: body.padding
                y: mdBlock.topGap
                width: mdBlock.innerWidth
                height: markdown.ruleWidth
                color: Qt.alpha(Theme.subtext, 0.35)
            }
        }
    }
    // Preserves the previewMarkdownText anchor for probes and cross-block selection/link clicks.
    MouseArea {
        id: mdPicker
        objectName: "previewMarkdownText"
        property real pressX: 0
        property real pressY: 0
        property real lastX: 0
        property real lastY: 0
        property bool dragging: false
        property string hoveredLink: ""
        visible: markdown.shown
        anchors.fill: markdown
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton
        cursorShape: hoveredLink.length > 0 ? Qt.PointingHandCursor : Qt.IBeamCursor

        ListWheelScroll {
            view: markdown
            logicalPixelSteps: true
            animate: SystemTheme.animations
        }

        function extend() {
            const at = markdown.pointAt(lastX, lastY)
            if (at)
                markdown.pick(markdown.anchorBlock, markdown.anchorPos, at.block, at.pos)
        }
        onPressed: (mouse) => {
            if (mouse.source !== Qt.MouseEventNotSynthesized) { // touch flicks the view
                mouse.accepted = false
                return
            }
            body.preview.markTextInteracted()
            pressX = lastX = mouse.x
            pressY = lastY = mouse.y
            dragging = false
            const at = markdown.pointAt(mouse.x, mouse.y)
            if (at)
                markdown.setAnchor(at.block, at.pos)
        }
        onPositionChanged: (mouse) => {
            if (!pressed) {
                hoveredLink = markdown.linkUnder(mouse.x, mouse.y)
                return
            }
            lastX = mouse.x
            lastY = mouse.y
            if (!dragging && (Math.abs(mouse.x - pressX) > 3 || Math.abs(mouse.y - pressY) > 3))
                dragging = true
            if (dragging)
                extend()
        }
        onReleased: (mouse) => {
            if (!dragging) {
                const link = markdown.linkUnder(mouse.x, mouse.y)
                if (link.length > 0)
                    body.preview.openLink(link)
            }
            dragging = false
        }
        onExited: hoveredLink = ""
        onDoubleClicked: (mouse) => {
            const at = markdown.pointAt(mouse.x, mouse.y)
            const item = at ? markdown.itemAtIndex(at.block) : null
            if (item) {
                const word = item.wordAt(at.pos)
                markdown.pick(at.block, word.from, at.block, word.to)
            }
        }
        // Held beyond the top or bottom edge, the selection scrolls on.
        Timer {
            interval: 30
            repeat: true
            running: mdPicker.pressed && mdPicker.dragging && (mdPicker.lastY < 0 || mdPicker.lastY > mdPicker.height)
            onTriggered: {
                const step = Math.min(60, 4 + Math.abs(mdPicker.lastY < 0 ? mdPicker.lastY : mdPicker.lastY - mdPicker.height) / 4)
                markdown.contentY = Math.max(markdown.originY, Math.min(markdown.originY + markdown.contentHeight - markdown.height,
                                                                       markdown.contentY + (mdPicker.lastY < 0 ? -step : step)))
                mdPicker.extend()
            }
        }
    }
    Item {
        objectName: "previewMarkdownHover"
        property var capturedPreview: null
        Component.onCompleted: capturedPreview = body.preview
        Component.onDestruction: if (capturedPreview) capturedPreview.setPointerInText(FilePreview.MarkdownFace, false)
        visible: markdown.shown
        anchors.fill: markdown // right of the outline rail: the rail is not the text
        anchors.rightMargin: 14
        HoverHandler {
            enabled: markdown.shown
            cursorShape: mdPicker.cursorShape // a link's hand, the text's I-beam
            onHoveredChanged: body.preview.setPointerInText(FilePreview.MarkdownFace, hovered)
        }
    }
    ListScrollBar {
        dpr: body.dpr
        visible: markdown.shown && markdown.contentHeight > markdown.height
        flickable: markdown
        anchors.right: parent.right
        anchors.rightMargin: body.resizeMargin
        anchors.top: markdown.top
        anchors.bottom: markdown.bottom
    }

    // What is inside an archive (GitHub #739): what it holds in all, and what
    // else there is to say of it (cut short, a password), over the tree of its
    // folders. A click on a folder opens or closes it; the rows of an open
    // one come in under it.
    Item {
        id: archive
        objectName: "previewArchive"
        readonly property bool shown: body.preview.kind === FilePreview.Archive
        readonly property int rowHeight: Theme.uiBody + 14
        visible: shown
        anchors.fill: parent

        Column {
            id: archiveHead
            x: body.padding
            y: 12
            width: parent.width - 2 * body.padding
            spacing: 2

            Text {
                objectName: "previewArchiveSummary"
                width: parent.width
                text: body.preview.archiveSummary
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
                color: Theme.text
                font.pixelSize: Theme.uiBody
            }
            Text {
                objectName: "previewArchiveNote"
                width: parent.width
                visible: text.length > 0
                text: body.preview.archiveNote
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
                color: Theme.subtext
                font.pixelSize: Theme.uiCaption
            }
        }
        Hook {
            id: archiveRule
            anchors.top: archiveHead.bottom
            anchors.topMargin: 10
            width: parent.width
            height: Theme.edge(body.dpr)
            part: Theme.separator
            dpr: body.dpr
        }

        ListView {
            id: archiveList
            objectName: "previewArchiveRows"
            anchors.top: archiveRule.bottom
            anchors.topMargin: 4
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 6
            clip: true
            model: body.preview.archiveRows
            boundsBehavior: Flickable.StopAtBounds
            reuseItems: true
            // Where the list shown was left, for the return to it from an
            // archive inside it (a member's return never took it away).
            onContentYChanged: body.preview.noteArchiveScroll(contentY)

            Connections {
                target: body.preview
                // A new archive's list starts at its top; a member's return
                // keeps the place the list was left at.
                function onArchiveRevisionChanged() { archiveList.positionViewAtBeginning() }
                // Back from an inner archive's list: the outer list at the
                // place it was left, as far as it can still scroll there.
                function onArchiveScrollSerialChanged() {
                    archiveList.contentY = Math.max(0, Math.min(body.preview.archiveScrollY,
                        archiveList.contentHeight - archiveList.height))
                }
            }

            delegate: Item {
                id: row
                required property int index
                required property string name
                required property int depth
                required property bool folder
                required property bool open
                required property string size
                required property string items
                required property bool locked
                required property bool more
                required property int member
                readonly property bool clickable: row.folder || (row.member >= 0 && !row.locked)
                readonly property real indent: body.padding + Math.min(row.depth, 12) * 16

                width: archiveList.width
                height: archive.rowHeight

                Rectangle { // a folder, and a file that opens: buttons, answering the pointer
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    radius: Theme.smallControlRadius
                    color: Theme.hover
                    visible: row.clickable && pointer.hovered
                }
                Rectangle { // Ctrl+A took the list whole: every row shown wears it
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    radius: Theme.smallControlRadius
                    color: Theme.textSelection
                    visible: body.preview.allSelected
                }
                HoverHandler {
                    id: pointer
                    cursorShape: row.clickable ? Qt.PointingHandCursor : Qt.ArrowCursor
                }
                TapHandler {
                    enabled: row.clickable
                    onTapped: row.folder ? body.preview.toggleArchiveFolder(row.index)
                                          : body.preview.openArchiveMember(row.member)
                }

                Glyph {
                    id: caret
                    x: row.indent
                    anchors.verticalCenter: parent.verticalCenter
                    size: 14
                    iconName: row.open ? "caret-down" : "caret-right"
                    color: Theme.faint
                    visible: row.folder
                }
                Glyph {
                    id: kind
                    x: row.indent + 18
                    anchors.verticalCenter: parent.verticalCenter
                    size: 18
                    iconName: row.folder ? (row.open ? "folder-open" : "folder") : "file"
                    color: Theme.subtext
                    visible: !row.more
                }
                Text {
                    id: sizeText
                    anchors.right: parent.right
                    anchors.rightMargin: body.padding
                    anchors.verticalCenter: parent.verticalCenter
                    text: row.folder && row.items.length > 0 ? (row.size.length > 0 ? row.items + "  ·  " + row.size : row.items) : row.size
                    textFormat: Text.PlainText
                    color: Theme.faint
                    font.pixelSize: Theme.uiCaption
                }
                Glyph {
                    id: lock
                    anchors.right: sizeText.left
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    size: 14
                    iconName: "lock"
                    color: Theme.faint
                    visible: row.locked
                }
                Text {
                    anchors.left: kind.right
                    anchors.leftMargin: 8
                    anchors.right: row.locked ? lock.left : sizeText.left
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    text: row.name
                    textFormat: Text.PlainText
                    elide: Text.ElideMiddle
                    color: row.more ? Theme.faint : Theme.text
                    font.italic: row.more
                    font.pixelSize: Theme.uiBody
                    font.contextFontMerging: true
                }
            }
        }
        // The pointer in the list, and a tap in it, for Ctrl+A: over the
        // list (the blank under a short one counts), not over its head.
        // A tap past the drag threshold is a scroll, not a taking-up;
        // touch is not counted, as the pickers do not count it. A tap
        // after Ctrl+A lets the whole pick go (a folder's own tap still
        // folds it: the handlers stand together). No cursorShape: a
        // clickable row's hand stands.
        Item {
            objectName: "previewArchiveHover"
            property var capturedPreview: null
            Component.onCompleted: capturedPreview = body.preview
            Component.onDestruction: if (capturedPreview) capturedPreview.setPointerInText(FilePreview.ArchiveFace, false)
            visible: archive.shown
            anchors.fill: archiveList
            anchors.rightMargin: 14 // the scroll bar's strip is not the text
            HoverHandler {
                enabled: archive.shown
                onHoveredChanged: body.preview.setPointerInText(FilePreview.ArchiveFace, hovered)
            }
            TapHandler {
                enabled: archive.shown
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onTapped: {
                    body.preview.markTextInteracted()
                    if (body.preview.allSelected)
                        body.preview.setPickedText("")
                }
            }
        }
        ListScrollBar {
            dpr: body.dpr
            visible: archive.shown && archiveList.contentHeight > archiveList.height
            flickable: archiveList
            anchors.right: parent.right
            anchors.rightMargin: body.resizeMargin
            anchors.top: archiveList.top
            anchors.bottom: archiveList.bottom
        }
    }
    // A text file's rows: a .json/.jsonc/.yaml/.yml tree (a container's
    // rows folded by a click on it, the first two levels open) or a
    // subtitle's timeline (its time, then its words). The text face is
    // one click away in the header (SpreadsheetButton).
    Item {
        id: rowsFace
        objectName: "previewRowsFace"
        readonly property bool shown: body.preview.kind === FilePreview.Rows
        visible: shown
        anchors.fill: parent

        ListView {
            id: rowsList
            objectName: "previewRows"
            anchors.fill: parent
            anchors.topMargin: 8
            anchors.bottomMargin: why.visible ? why.height : 8
            clip: true
            model: rowsFace.shown ? body.preview.previewRows : null
            boundsBehavior: Flickable.StopAtBounds
            reuseItems: true
            Accessible.role: Accessible.List
            Accessible.name: body.preview.subtitle ? qsTr("字幕时间轴") : qsTr("树形预览")

            Connections {
                target: body.preview
                function onContentChanged() { rowsList.positionViewAtBeginning() }
            }

            delegate: Item {
                id: row
                required property int index
                required property string key
                required property string text
                required property int level
                required property int children
                required property int container
                required property bool open
                readonly property bool foldable: container !== 0 && children > 0
                readonly property real indent: body.padding + Math.min(level, 24) * 16

                width: rowsList.width
                height: Math.max(28, rowText.implicitHeight + 8)
                Accessible.role: Accessible.ListItem
                Accessible.name: key + " " + text
                Accessible.onPressAction: if (foldable) body.preview.togglePreviewRow(index)

                Rectangle { // a container is a button: it answers the pointer
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    radius: Theme.smallControlRadius
                    color: Theme.hover
                    visible: row.foldable && rowPointer.hovered
                }
                Rectangle { // Ctrl+A took the rows whole: every row shown wears it
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    radius: Theme.smallControlRadius
                    color: Theme.textSelection
                    visible: body.preview.allSelected
                }
                HoverHandler {
                    id: rowPointer
                    cursorShape: row.foldable ? Qt.PointingHandCursor : Qt.ArrowCursor
                }
                TapHandler {
                    enabled: row.foldable
                    onTapped: body.preview.togglePreviewRow(row.index)
                }

                Glyph {
                    id: rowCaret
                    x: row.indent
                    y: 7
                    size: 14
                    iconName: row.open ? "caret-down" : "caret-right"
                    color: Theme.faint
                    visible: row.foldable && !body.preview.subtitle
                }
                Text {
                    id: rowKey
                    x: body.preview.subtitle ? body.padding : row.indent + 18
                    y: 4
                    width: body.preview.subtitle ? 196 : Math.min(320, Math.max(80, implicitWidth))
                    text: row.key
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: body.preview.subtitle ? Theme.faint : Theme.text
                    font.pixelSize: Theme.uiBody
                    font.weight: body.preview.subtitle ? Font.Normal : Theme.fontStrong
                    font.contextFontMerging: true
                }
                Text {
                    id: rowText
                    anchors.left: rowKey.right
                    anchors.leftMargin: 12
                    anchors.right: parent.right
                    anchors.rightMargin: body.padding
                    y: 4
                    text: row.container !== 0
                        ? (row.container === 1 ? "{ " : "[ ") + row.children + (row.container === 1 ? " }" : " ]")
                        : row.text
                    textFormat: Text.PlainText
                    wrapMode: body.preview.subtitle ? Text.Wrap : Text.NoWrap
                    elide: body.preview.subtitle ? Text.ElideNone : Text.ElideRight
                    color: row.container !== 0 ? Theme.faint : Theme.subtext
                    font.pixelSize: Theme.uiBody
                    font.contextFontMerging: true
                }
            }
        }
        // The pointer in the rows, and a tap in them, for Ctrl+A: as the
        // archive list's overlay above (blank under a short tree counts,
        // a drag-scroll does not, a tap after Ctrl+A lets it go, a
        // container's own tap still folds it, no cursorShape of its own).
        Item {
            objectName: "previewRowsHover"
            property var capturedPreview: null
            Component.onCompleted: capturedPreview = body.preview
            Component.onDestruction: if (capturedPreview) capturedPreview.setPointerInText(FilePreview.RowsFace, false)
            visible: rowsFace.shown
            anchors.fill: rowsList
            anchors.rightMargin: 14 // the scroll bar's strip is not the text
            HoverHandler {
                enabled: rowsFace.shown
                onHoveredChanged: body.preview.setPointerInText(FilePreview.RowsFace, hovered)
            }
            TapHandler {
                enabled: rowsFace.shown
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onTapped: {
                    body.preview.markTextInteracted()
                    if (body.preview.allSelected)
                        body.preview.setPickedText("")
                }
            }
        }
        ListScrollBar {
            dpr: body.dpr
            visible: rowsFace.shown && rowsList.contentHeight > rowsList.height
            flickable: rowsList
            anchors.right: parent.right
            anchors.rightMargin: body.resizeMargin
            anchors.top: rowsList.top
            anchors.bottom: rowsList.bottom
        }
    }

    // A document through its preview handler: drawn by the handler in a
    // window of its own placed over this area (PreviewHost).
    Item {
        id: handlerArea
        readonly property bool shown: body.preview.kind === FilePreview.Handler
        anchors.fill: parent
        // A page on the window: the handler's window has corners of its
        // own (small round ones), which would notch the header's edge
        // if it filled the area.
        anchors.margins: 8
        visible: shown
        onShownChanged: if (shown) body.preview.setHandlerArea(handlerArea)
        onWidthChanged: if (shown) body.preview.setHandlerArea(handlerArea)
        onHeightChanged: if (shown) body.preview.setHandlerArea(handlerArea)
    }

    // A PDF's pages.
    PdfPreview {
        id: pdf
        anchors.fill: parent
        preview: body.preview
        dpr: body.dpr
        resizeMargin: body.resizeMargin

    }

    // A video, played by Windows, its controls under it.
    VideoPreview {
        anchors.fill: parent
        preview: body.preview
        dpr: body.dpr
    }

    // A sound file, played by Windows, its controls under its cover.
    AudioPreview {
        anchors.fill: parent
        preview: body.preview
        dpr: body.dpr
    }

    // A thumbnail (or the icon) and what is known about it: a folder, or
    // a file nothing else shows. A document's too, under its handler's
    // window until that has drawn it (Word, Edge's PDF take a moment, and
    // start only once the row stayed): never an empty window meanwhile.
    Column {
        id: facts
        objectName: "previewFacts"
        readonly property bool opening: body.preview.kind === FilePreview.Handler
        readonly property bool shown: body.preview.kind === FilePreview.Facts || opening
        visible: shown
        anchors.centerIn: parent
        anchors.verticalCenterOffset: -why.height / 2
        width: Math.min(parent.width - 2 * body.padding, 520)
        spacing: 16

        Image {
            id: thumbnail
            anchors.horizontalCenter: parent.horizontalCenter
            readonly property real side: Math.min(256, body.height - why.height - factsTable.height - 3 * body.padding)
            width: Math.max(0, Math.min(side, implicitWidth / body.dpr))
            height: implicitWidth > 0 ? width * implicitHeight / implicitWidth : 0
            visible: status === Image.Ready && implicitWidth > 0
            source: facts.shown ? body.preview.imageUrl : ""
            cache: false
            smooth: true
            mipmap: true
        }
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            visible: facts.opening
            text: qsTr("正在打开预览…")
            color: Theme.faint
            font.pixelSize: Theme.uiBody
        }
        Grid {
            id: factsTable
            objectName: "previewFactsTable"
            property real labels: 0 // the widest of them, which a narrow window's values leave room for
            anchors.horizontalCenter: parent.horizontalCenter
            visible: !facts.opening
            columns: 2
            columnSpacing: 16
            rowSpacing: 6

            Repeater {
                model: facts.shown && !facts.opening ? body.preview.facts : []
                delegate: Text {
                    required property var modelData
                    required property int index
                    text: modelData
                    textFormat: Text.PlainText
                    color: index % 2 === 0 ? Theme.subtext : Theme.text
                    font.pixelSize: Theme.uiBody
                    horizontalAlignment: index % 2 === 0 ? Text.AlignRight : Text.AlignLeft
                    width: index % 2 === 0 ? implicitWidth
                         : Math.min(implicitWidth, facts.width - Math.max(120, factsTable.labels + factsTable.columnSpacing))
                    Component.onCompleted: if (index % 2 === 0) factsTable.labels = Math.max(factsTable.labels, implicitWidth)
                    // A long value (a deep folder, the note on a downloaded
                    // file) goes on over a line or two, not cut off.
                    wrapMode: index % 2 === 0 ? Text.NoWrap : Text.WrapAtWordBoundaryOrAnywhere
                    maximumLineCount: 4
                    elide: Text.ElideRight
                }
            }
        }
    }

    // The pointer in the facts, and a tap in them, for Ctrl+A: the
    // table's own place only (the thumbnail above it is not text, and
    // the facts under a handler still opening are not the face). It
    // stands beside the facts column, bound to the table's place in it
    // (anchors cannot reach a nephew, and a Column allows no fill);
    // its handlers are enabled one by one, a disabled parent not
    // stopping hover. Under the words (z below the column) so the
    // whole-pick ground is the table's background, never over its text;
    // the handlers hear through the words, which take no press.
    Item {
        objectName: "previewFactsHover"
        property var capturedPreview: null
        Component.onCompleted: capturedPreview = body.preview
        Component.onDestruction: if (capturedPreview) capturedPreview.setPointerInText(FilePreview.FactsFace, false)
        visible: body.preview.kind === FilePreview.Facts
        z: -1
        x: facts.x + factsTable.x
        y: facts.y + factsTable.y
        width: factsTable.width
        height: factsTable.height
        Rectangle { // Ctrl+A took the facts whole
            anchors.fill: parent
            anchors.margins: -6
            radius: Theme.smallControlRadius
            color: Theme.textSelection
            visible: body.preview.allSelected
        }
        HoverHandler {
            enabled: body.preview.kind === FilePreview.Facts
            onHoveredChanged: body.preview.setPointerInText(FilePreview.FactsFace, hovered)
        }
        TapHandler {
            enabled: body.preview.kind === FilePreview.Facts
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onTapped: {
                body.preview.markTextInteracted()
                if (body.preview.allSelected)
                    body.preview.setPickedText("")
            }
        }
    }

    // A document shown without its formatting: why (FilePreview.plain), and
    // what can be done about it here.
    Item {
        id: why
        objectName: "previewWhyPlain"
        visible: body.preview.plain !== FilePreview.Formatted
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: visible ? Math.max(44, reason.implicitHeight + 16) : 0

        Hook {
            width: parent.width
            height: Theme.edge(body.dpr)
            part: Theme.separator
            dpr: body.dpr
        }
        Text {
            id: reason
            anchors.left: parent.left
            anchors.leftMargin: body.padding
            anchors.right: formatButton.visible ? formatButton.left : parent.right
            anchors.rightMargin: formatButton.visible ? 12 : body.padding
            anchors.verticalCenter: parent.verticalCenter
            text: body.preview.plain === FilePreview.FromInternet ? qsTr("网上下载的文件，解除锁定后才能按原样显示")
                : body.preview.plain === FilePreview.StaysLocked ? qsTr("没能解除锁定：文件是只读的，或者没有权限修改它")
                : body.preview.plain === FilePreview.HandlerFailed
                    ? (body.preview.plainNote.length > 0 ? body.preview.plainNote : qsTr("预览程序没能打开它"))
                : body.preview.plainNote.length > 0 ? body.preview.plainNote
                : qsTr("电脑上没有它的预览程序，不能按原样显示（Word、Excel、PowerPoint 文件要装 Microsoft Office 或较新的 WPS Office）")
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: Theme.subtext
            font.pixelSize: Theme.uiCaption
        }
        FlatButton {
            id: formatButton
            objectName: "previewShowFormatted"
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            // A member has no handler to retry (showFormatted refuses it):
            // a PDF member's text says why its pages could not be drawn
            // here, and its pages are retried by the PDF button instead.
            visible: body.preview.archiveMember < 0
                && (body.preview.plain === FilePreview.FromInternet || body.preview.plain === FilePreview.HandlerFailed)
            dpr: body.dpr
            height: 32
            text: body.preview.plain === FilePreview.FromInternet ? qsTr("解除锁定") : qsTr("重试")
            onClicked: body.preview.showFormatted()
        }
    }

    // Reading it, a moment after it began (seconds after: the file's place
    // may not be answering, GitHub #307); or why there is nothing to show.
    Text {
        anchors.centerIn: parent
        width: parent.width - 2 * body.padding
        horizontalAlignment: Text.AlignHCenter
        visible: text.length > 0
        text: body.preview.kind === FilePreview.Loading
              ? (body.preview.stalled ? qsTr("读取时间比平时长，文件所在的磁盘或网络位置可能没有响应")
                 : body.preview.slow ? qsTr("正在读取…") : "")
            : body.preview.kind === FilePreview.Message ? body.preview.message : ""
        wrapMode: Text.Wrap
        color: Theme.faint
        font.pixelSize: Theme.uiBody
    }
    } // faces

    // A file inside the archive, in the list's place: back to the list, its
    // name, which of them it is, and the one before and after (every file
    // row of the tree, in its order; the ends do not wrap).
    Item {
        id: memberBar
        objectName: "previewArchiveMemberBar"
        visible: body.preview.archiveMember >= 0
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: visible ? 44 : 0

        FlatButton {
            id: memberBack
            objectName: "previewArchiveMemberBack"
            dpr: body.dpr
            anchors.left: parent.left
            anchors.leftMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            flat: true
            height: 32
            glyph: "ph:arrow-left"
            text: qsTr("返回清单")
            Accessible.name: qsTr("返回清单")
            onClicked: body.preview.closeArchiveMember()
        }
        Text {
            anchors.left: memberBack.right
            anchors.leftMargin: 8
            anchors.right: memberCount.left
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            text: body.preview.archiveMemberName
            textFormat: Text.PlainText
            elide: Text.ElideMiddle
            color: Theme.text
            font.pixelSize: Theme.uiBody
            font.contextFontMerging: true
        }
        Text {
            id: memberCount
            objectName: "previewArchiveMemberCount"
            anchors.right: memberPrev.left
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("第 %1 / %2 个").arg(body.preview.archiveMember + 1).arg(body.preview.archiveMemberCount)
            textFormat: Text.PlainText
            color: Theme.subtext
            font.pixelSize: Theme.uiCaption
        }
        FlatButton {
            id: memberPrev
            objectName: "previewArchiveMemberPrev"
            dpr: body.dpr
            anchors.right: memberNext.left
            anchors.rightMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            flat: true
            width: 32
            height: 32
            glyph: "ph:caret-left"
            enabled: body.preview.archiveMember > 0
            Accessible.name: qsTr("上一个文件")
            onClicked: body.preview.stepArchiveMember(-1)
        }
        FlatButton {
            id: memberNext
            objectName: "previewArchiveMemberNext"
            dpr: body.dpr
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            flat: true
            width: 32
            height: 32
            glyph: "ph:caret-right"
            enabled: body.preview.archiveMember + 1 < body.preview.archiveMemberCount
            Accessible.name: qsTr("下一个文件")
            onClicked: body.preview.stepArchiveMember(1)
        }
        Hook {
            anchors.bottom: parent.bottom
            width: parent.width
            height: Theme.edge(body.dpr)
            part: Theme.separator
            dpr: body.dpr
        }
    }

}
