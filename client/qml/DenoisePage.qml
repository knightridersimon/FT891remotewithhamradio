// DNR: HamNoise's noise reduction, run by the station on the audio it receives
// from the radio.
//
// These are the keys of the HamNoise page, with the same meaning. DENOISE puts
// the core in the path or takes it out; MODEL chooses between the two networks
// it carries, the one for voice and the one for CW; GAIN sets the level after
// the denoiser; BUFFER is the audio the station keeps in hand in front of it.
// The buffer is where the delay comes from — the web page held 90 ms of it by
// default, most of what this removes.
//
// STRENGTH is the one key the page did not have: the network's filtering takes
// some of the low end with the noise, and this is how much of the denoised
// signal the mix keeps. At 100 % the core alone, which is what the station did
// before the slider existed; DEFAULT puts all three back to that.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import FT891Remote

Flickable {
    id: page
    clip: true
    contentHeight: col.implicitHeight + 16
    ScrollBar.vertical: ScrollBar { }

    readonly property bool live: Radio.connected
    readonly property bool core: Radio.denoiseAvailable
    // The model, the gain and the buffer stay adjustable while the denoise is
    // out of the path, so that they can be set before putting it back in.
    readonly property bool usable: live && core

    // The value the operator moved to, not the one the handle holds when the
    // push runs: the binding that follows the station can put the handle back
    // first, and then the move would never leave this program.
    function pushGain()     { if (live) Radio.setDenoiseGain(gainSlider.wanted) }
    function pushBuffer()   { if (live) Radio.setDenoiseBuffer(Math.round(bufferSlider.wanted)) }
    function pushStrength() { if (live) Radio.setDenoiseStrength(strengthSlider.wanted) }

    ColumnLayout {
        id: col
        width: page.width - 16
        x: 8
        y: 8
        spacing: 8

        Label {
            Layout.fillWidth: true
            text: qsTr("The denoiser runs in the station, on the audio received from the radio: no browser, no virtual cable, no second sound card in the path.")
            color: Ui.dim
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Label {
            Layout.fillWidth: true
            visible: page.live && !page.core
            text: qsTr("The station could not load its denoise module, so it sends the audio untouched. Its log says why; the core is denoise.wasm, run inside the server.")
            color: Ui.warn
            wrapMode: Text.WordWrap
        }

        // ------------------------------------------------------------- keys
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            PanelKey {
                Layout.fillWidth: true
                implicitWidth: 80
                label: qsTr("DENOISE")
                sub: Radio.denoiseOn ? "ON" : "OFF"
                lit: Radio.denoiseOn
                enabled: page.live && page.core
                onClicked: Radio.setDenoiseOn(!Radio.denoiseOn)
            }
            PanelKey {
                Layout.fillWidth: true
                implicitWidth: 80
                label: qsTr("MODEL")
                sub: Radio.denoiseModel === 0 ? qsTr("CW") : qsTr("VOICE")
                enabled: page.usable
                onClicked: Radio.setDenoiseModel(Radio.denoiseModel === 0 ? 1 : 0)
            }
            PanelKey {
                Layout.fillWidth: true
                implicitWidth: 80
                label: qsTr("CORE")
                sub: page.core ? "OK" : qsTr("MISSING")
                lit: page.core
                lampColor: page.core ? Ui.ok : Ui.warn
                onClicked: { }
            }
            PanelKey {
                Layout.fillWidth: true
                implicitWidth: 80
                label: qsTr("DEFAULT")
                sub: "1.00× 30ms 100%"
                enabled: page.usable
                onClicked: Radio.resetDenoiseSettings()
            }
        }

        // ---------------------------------------------------------- levels
        RowLayout {
            Layout.fillWidth: true
            Label { text: qsTr("GAIN"); color: Ui.dim; Layout.preferredWidth: 64 }
            Slider {
                id: gainSlider
                property real wanted: value
                Layout.fillWidth: true
                from: 0; to: 2; stepSize: 0.05
                enabled: page.usable
                onMoved: { wanted = value; gainTimer.restart() }
                onPressedChanged: if (!pressed) page.pushGain()
                Binding {
                    target: gainSlider; property: "value"
                    value: Radio.denoiseGain
                    when: !gainSlider.pressed && !gainTimer.running
                    restoreMode: Binding.RestoreNone
                }
            }
            Label {
                text: gainSlider.value.toFixed(2) + "×"
                color: gainSlider.pressed ? Ui.accent : Ui.dim
                font.family: Ui.mono
                horizontalAlignment: Text.AlignRight
                Layout.preferredWidth: 52
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Label { text: qsTr("BUFFER"); color: Ui.dim; Layout.preferredWidth: 64 }
            Slider {
                id: bufferSlider
                property real wanted: value
                Layout.fillWidth: true
                from: 15; to: 240; stepSize: 15
                enabled: page.usable
                onMoved: { wanted = value; bufferTimer.restart() }
                onPressedChanged: if (!pressed) page.pushBuffer()
                Binding {
                    target: bufferSlider; property: "value"
                    value: Radio.denoiseBufferMs
                    when: !bufferSlider.pressed && !bufferTimer.running
                    restoreMode: Binding.RestoreNone
                }
            }
            Label {
                text: Math.round(bufferSlider.value) + " ms"
                color: bufferSlider.pressed ? Ui.accent : Ui.dim
                font.family: Ui.mono
                horizontalAlignment: Text.AlignRight
                Layout.preferredWidth: 52
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Label { text: qsTr("STRENGTH"); color: Ui.dim; Layout.preferredWidth: 64 }
            Slider {
                id: strengthSlider
                property real wanted: value
                Layout.fillWidth: true
                from: 0; to: 1; stepSize: 0.05
                enabled: page.usable
                onMoved: { wanted = value; strengthTimer.restart() }
                onPressedChanged: if (!pressed) page.pushStrength()
                Binding {
                    target: strengthSlider; property: "value"
                    value: Radio.denoiseStrength
                    when: !strengthSlider.pressed && !strengthTimer.running
                    restoreMode: Binding.RestoreNone
                }
            }
            Label {
                text: Math.round(strengthSlider.value * 100) + "%"
                color: strengthSlider.pressed ? Ui.accent : Ui.dim
                font.family: Ui.mono
                horizontalAlignment: Text.AlignRight
                Layout.preferredWidth: 52
            }
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("STRENGTH is how much of the denoised signal goes out: below 100 % the station mixes the audio as received back in, so part of the bass the filtering takes comes back with an equal share of the noise. 100 % is the denoise alone.")
            color: Ui.dim
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }

        Label {
            Layout.fillWidth: true
            visible: page.core && Radio.denoiseOn
            text: qsTr("In the path now: %1 ms of buffer and %2 ms of look-ahead, %3 ms added to the receive audio.")
                  .arg(Radio.denoiseBufferMs).arg(Radio.denoiseLookAheadMs)
                  .arg(Radio.denoiseBufferMs + Radio.denoiseLookAheadMs)
            color: Ui.dim
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("A slider on the move sends the whole setting: the station keeps only where the knob stopped. Too small a buffer breaks the audio up; the station's sound-card buffer and the network jitter come on top of it.")
            color: Ui.dim
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
    }

    Timer { id: gainTimer;     interval: 120; onTriggered: page.pushGain() }
    Timer { id: bufferTimer;   interval: 120; onTriggered: page.pushBuffer() }
    Timer { id: strengthTimer; interval: 120; onTriggered: page.pushStrength() }
}
