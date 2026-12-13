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

// the playing cover as the window's background, blurred. the cover is drawn
// once into a small texture, so the blur costs little at any window size,
// and a translucent layer in the theme's ground colour keeps the pages
// readable over it. it fades out to the plain ground when no song plays, or
// when it is turned off.
Item {
    id: root

    /// the cover is in the window and may be drawn
    property bool shown: true

    readonly property url cover: Player.hasSong ? Player.currentSong.artworkUrl : ""
    readonly property bool on: Settings.artworkBackground && root.shown && Player.hasSong

    // the cover is drawn once at a quarter of the window and blurred there,
    // then stretched: past this much blur the extra pixels resolve nothing
    Image {
        id: coverItem
        width: Math.max(1, Math.ceil(root.width / 4))
        height: Math.max(1, Math.ceil(root.height / 4))
        asynchronous: true
        cache: true
        // the cover is drawn cropped to fill, never letterboxed
        fillMode: Image.PreserveAspectCrop
        source: root.cover
        visible: false
    }

    MultiEffect {
        anchors.fill: parent
        source: coverItem
        // built only while it shows: a still cover costs nothing
        visible: root.on
        blurEnabled: Settings.artworkBackgroundBlur > 0
        blur: Settings.artworkBackgroundBlur / 64
        blurMax: 64
        saturation: 1.15
        brightness: Settings.artworkBackgroundBrightness - 1
    }

    // a layer in the theme's ground colour over the cover, so the pages
    // stay readable whatever the cover is
    Rectangle {
        anchors.fill: parent
        color: Qt.alpha(Theme.dark ? "#0b0b0d" : "#f6f4f9",
                        Theme.dark ? 0.55 : 0.62)
        visible: root.on
    }

    // the cover's own colours: a glow at the edges, strongest in the top
    // left, and a cool one in the bottom right, where the theme's accent
    // says nothing about the song
    ArtworkColors {
        id: coverColors
        source: root.cover
    }

    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.alpha(coverColors.primary, 0.30) }
            GradientStop { position: 0.45; color: Qt.alpha(coverColors.primary, 0.0) }
            GradientStop { position: 1.0; color: Qt.alpha(coverColors.secondary, 0.26) }
        }
        visible: root.on && coverColors.ready
    }

    // only drawn while the feature is on and a song plays; the fade is what
    // moves, so turning it off does not snap the window back to plain
    opacity: root.on ? 1 : 0
    visible: opacity > 0

    Behavior on opacity {
        enabled: !Appearance.performanceMode
        NumberAnimation { duration: Appearance.duration(320); easing.type: Easing.OutCubic }
    }
}
