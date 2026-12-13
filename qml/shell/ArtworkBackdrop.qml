/*
 * Swiftify, a spotify player for desktop
 * Copyright (C) 2026  shred0s
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

pragma ComponentBehavior: Bound
import QtQuick
import Swiftify

// the window's background: the playing cover's palette poured into the same
// slow fluid the immersive player draws behind its cover, so the library and
// the player are one room. the field is drawn small, blurred there and
// stretched, so the blur costs next to nothing at any window size. still,
// unless the live background is on.
Item {
    id: root

    /// the window is on screen, so it may be drawn
    property bool shown: true

    readonly property bool on: Settings.artworkBackground && root.shown && Player.hasSong
    readonly property bool flows: Settings.livingBackdrop && !Appearance.reduceMotion

    // the blur radius is the standard deviation, in points; the field is drawn
    // at the scale that makes it about two texels, where a 13-tap blur covers it
    readonly property real sigma: Settings.artworkBackgroundBlur
    readonly property real renderScale: sigma > 2 ? Math.max(1 / 8, 2 / sigma) : 1
    readonly property size textureSize: Qt.size(Math.max(1, Math.ceil(width * renderScale)),
                                                Math.max(1, Math.ceil(height * renderScale)))

    function shade(index: int): color {
        const palette = PlayerStyle.palette
        return palette.length > 0 ? palette[index % palette.length] : Appearance.colors.primary
    }

    BackdropClock {
        id: clock
        running: root.flows && root.on && root.visible
        playing: Player.playing
        reactivity: Settings.backdropReactivity
    }

    Rectangle {
        anchors.fill: parent
        color: "#020203"
        visible: root.on
    }

    ShaderEffect {
        id: field
        anchors.fill: parent
        visible: root.on

        property size itemSize: Qt.size(width, height)
        // the still field is the moment the mac app picked for it
        property real time: root.flows ? clock.time : 37
        property vector4d energy: root.flows ? clock.energy : Qt.vector4d(0, 0, 0, 0)
        property real lead: root.flows ? clock.lead : 0
        property color c0: root.shade(0)
        property color c1: root.shade(1)
        property color c2: root.shade(2)
        property color c3: root.shade(3)
        property color c4: root.shade(4)

        fragmentShader: "qrc:/shaders/liquid_backdrop.frag.qsb"
    }

    ShaderEffectSource {
        id: fieldTexture
        anchors.fill: parent
        sourceItem: field
        hideSource: true
        visible: false
        smooth: true
        textureSize: root.textureSize
    }

    ShaderEffect {
        id: across
        anchors.fill: parent
        visible: root.on

        property variant source: fieldTexture
        property vector2d texelStep: Qt.vector2d(1 / root.textureSize.width, 0)
        property real sigma: root.sigma * root.renderScale

        fragmentShader: "qrc:/shaders/backdrop_blur.frag.qsb"
    }

    ShaderEffectSource {
        id: acrossTexture
        anchors.fill: parent
        sourceItem: across
        hideSource: true
        visible: false
        smooth: true
        textureSize: root.textureSize
    }

    ShaderEffect {
        id: down
        anchors.fill: parent
        visible: root.on

        property variant source: acrossTexture
        property vector2d texelStep: Qt.vector2d(0, 1 / root.textureSize.height)
        property real sigma: root.sigma * root.renderScale

        fragmentShader: "qrc:/shaders/backdrop_blur.frag.qsb"
    }

    ShaderEffectSource {
        id: blurred
        anchors.fill: parent
        sourceItem: down
        hideSource: true
        visible: false
        smooth: true
        textureSize: root.textureSize
    }

    ShaderEffect {
        anchors.fill: parent
        visible: root.on

        property variant source: blurred

        fragmentShader: "qrc:/shaders/backdrop_composite.frag.qsb"
    }

    // the brightness slider, as the black wash the immersive player's
    // composite draws anyway: darker room, the pages over it still read
    Rectangle {
        anchors.fill: parent
        color: Qt.alpha("#000000", (1 - Settings.artworkBackgroundBrightness) * 0.6)
        visible: root.on
    }

    opacity: root.on ? 1 : 0

    Behavior on opacity {
        enabled: !Appearance.performanceMode
        NumberAnimation { duration: Appearance.duration(420); easing.type: Easing.OutCubic }
    }
}
