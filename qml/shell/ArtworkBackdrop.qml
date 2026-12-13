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
import QtQuick.Effects
import Swiftify

// the window's background while a song plays: the playing cover, drawn as
// the immersive player draws its own backdrop, so the library and the player
// look like the same room. it is drawn at a quarter of the window and blurred
// there, then stretched, so the blur costs little at any size, and it is
// still: the moving field is the immersive player's alone.
Item {
    id: root

    /// the window is on screen, so it may be drawn
    property bool shown: true

    readonly property url cover: Player.hasSong ? Player.currentSong.artworkUrl : ""
    readonly property bool on: Settings.artworkBackground && root.shown && Player.hasSong

    // the cover blurred on its own is a flat wash of one colour; a little
    // more blur and a touch of saturation is what makes it read as a room
    Image {
        id: coverItem
        width: Math.max(1, Math.ceil(root.width / 4))
        height: Math.max(1, Math.ceil(root.height / 4))
        asynchronous: true
        cache: true
        fillMode: Image.PreserveAspectCrop
        source: root.cover
        visible: false
    }

    MultiEffect {
        anchors.fill: parent
        source: coverItem
        visible: root.on
        blurEnabled: Settings.artworkBackgroundBlur > 0
        blur: Settings.artworkBackgroundBlur / 64
        blurMax: 64
        saturation: 1.3
        brightness: Settings.artworkBackgroundBrightness - 1
    }

    // the theme's ground, laid over the cover so pages of any theme keep
    // their contrast. thin enough that the cover still reads as the colour
    // of the room, and never the only thing between text and cover
    Rectangle {
        anchors.fill: parent
        color: Qt.alpha(Appearance.colors.layer0, 1 - Settings.artworkBackgroundBrightness * 0.55)
        visible: root.on
    }

    // the cover's own colours at the edges, as the immersive player pours
    // them: the top left brighter, the bottom right deeper
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.alpha(PlayerStyle.primary, 0.18) }
            GradientStop { position: 0.5; color: Qt.alpha(PlayerStyle.primary, 0.0) }
            GradientStop { position: 1.0; color: Qt.alpha(PlayerStyle.secondary, 0.16) }
        }
        visible: root.on
    }

    opacity: root.on ? 1 : 0

    Behavior on opacity {
        enabled: !Appearance.performanceMode
        NumberAnimation { duration: Appearance.duration(420); easing.type: Easing.OutCubic }
    }
}
