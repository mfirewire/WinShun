pragma ComponentBehavior: Bound

import QtQuick
import WinShun

// A sound file in the preview (FilePreview.Audio): played by Windows
// (VideoView, audioOnly), its cover or icon over a bar like a video's: play
// or pause, where it is (a click or a drag goes there), its length, the
// sound. One Windows cannot play (no decoder for it here, or a damaged
// file): the preview falls back to what is known of it (FilePreview.
// audioFailed), the handler's face still a click away.
Item {
    id: root

    required property FilePreview preview
    required property real dpr
    readonly property bool shown: preview.kind === FilePreview.Audio

    function clock(seconds) {
        const s = Math.max(0, Math.floor(seconds))
        const two = (n) => (n < 10 ? "0" : "") + n
        return s >= 3600 ? Math.floor(s / 3600) + ":" + two(Math.floor(s / 60) % 60) + ":" + two(s % 60)
                         : Math.floor(s / 60) + ":" + two(s % 60)
    }

    visible: shown

    Item {
        anchors.fill: parent
        anchors.bottomMargin: bar.height

        Image {
            anchors.centerIn: parent
            width: Math.min(256, parent.width - 32, parent.height - 32)
            height: width
            visible: status === Image.Ready
            source: root.shown ? root.preview.imageUrl : ""
            fillMode: Image.PreserveAspectFit
            cache: false
            smooth: true
            mipmap: true
        }
        Glyph {
            anchors.centerIn: parent
            size: 72
            iconName: "music-notes"
            color: Theme.faint
            visible: root.preview.imageUrl.length === 0
        }
        VideoView {
            id: audio
            objectName: "previewAudio"
            anchors.fill: parent
            audioOnly: true
            source: root.shown ? root.preview.path : ""
            onStatusChanged: if (status === VideoView.Failed && root.shown)
                                 root.preview.audioFailed()
        }
    }

    Item {
        id: bar
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 4
        anchors.rightMargin: 12
        height: 40

        FlatButton {
            id: playButton
            objectName: "previewAudioPlay"
            dpr: root.dpr
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            width: 32
            height: 32
            flat: true
            keyboardActivation: false
            glyph: audio.playing ? "ph-fill:pause" : audio.ended ? "ph:arrow-counter-clockwise" : "ph-fill:play"
            Accessible.name: audio.playing ? qsTr("暂停") : qsTr("播放")
            onClicked: audio.togglePlay()
        }
        Text {
            id: now
            anchors.left: playButton.right
            anchors.leftMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            text: root.clock(seek.dragging ? seek.ratio * audio.duration : audio.position)
            color: Theme.text
            font.pixelSize: Theme.uiCaption
            font.features: { "tnum": 1 }
        }
        Track {
            id: seek
            objectName: "previewAudioSeek"
            dpr: root.dpr
            anchors.left: now.right
            anchors.leftMargin: 10
            anchors.right: length.left
            anchors.rightMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            value: audio.duration > 0 ? audio.position / audio.duration : 0
            Accessible.name: qsTr("播放进度")
            onMoved: (ratio) => audio.seek(ratio * audio.duration)
        }
        Text {
            id: length
            anchors.right: speaker.left
            anchors.rightMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            text: audio.duration > 0 ? root.clock(audio.duration) : "--:--"
            color: Theme.subtext
            font.pixelSize: Theme.uiCaption
            font.features: { "tnum": 1 }
        }
        FlatButton {
            id: speaker
            objectName: "previewAudioMute"
            dpr: root.dpr
            anchors.right: loudness.left
            anchors.rightMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            width: 32
            height: 32
            flat: true
            keyboardActivation: false
            glyph: audio.muted || audio.volume === 0 ? "ph:speaker-x" : audio.volume < 0.5 ? "ph:speaker-low" : "ph:speaker-high"
            Accessible.name: audio.muted ? qsTr("取消静音") : qsTr("静音")
            onClicked: audio.muted = !audio.muted
        }
        Track {
            id: loudness
            objectName: "previewAudioVolume"
            dpr: root.dpr
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            width: 72
            value: audio.muted ? 0 : audio.volume
            Accessible.name: qsTr("音量")
            onMoved: (ratio) => {
                audio.volume = ratio
                audio.muted = ratio === 0
            }
            WheelHandler {
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onWheel: (event) => {
                    const v = Math.max(0, Math.min(1, (audio.muted ? 0 : audio.volume) + event.angleDelta.y / 120 * 0.05))
                    audio.volume = v
                    audio.muted = v === 0
                }
            }
        }
    }

    // A thin track filled with the accent up to a round thumb, as a video's.
    component Track: Item {
        id: track
        required property real dpr
        property real value: 0 // 0 to 1
        readonly property bool dragging: area.pressed
        readonly property real ratio: dragging ? area.ratio : value
        signal moved(real ratio)

        implicitHeight: 24
        Accessible.role: Accessible.Slider

        function onPixel(v) { return Math.round(v * dpr) / dpr }

        Rectangle {
            id: rail
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width
            height: track.onPixel(4)
            radius: height / 2
            color: Theme.track
        }
        Rectangle {
            anchors.verticalCenter: parent.verticalCenter
            width: track.onPixel(Math.max(rail.height, track.width * Math.max(0, Math.min(1, track.ratio))))
            height: rail.height
            radius: rail.radius
            color: Theme.accentFill
        }
        Rectangle {
            visible: area.containsMouse || area.pressed
            x: track.onPixel(track.width * Math.max(0, Math.min(1, track.ratio)) - width / 2)
            anchors.verticalCenter: parent.verticalCenter
            width: 12
            height: 12
            radius: 6
            color: Theme.accentFill
            border.width: 2
            border.color: Theme.card
        }
        MouseArea {
            id: area
            property real ratio: 0
            function follow(x) {
                ratio = Math.max(0, Math.min(1, x / track.width))
                track.moved(ratio)
            }
            anchors.fill: parent
            anchors.topMargin: -6
            anchors.bottomMargin: -6
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onPressed: (mouse) => follow(mouse.x)
            onPositionChanged: (mouse) => { if (pressed) follow(mouse.x) }
        }
    }
}
