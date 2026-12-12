pragma Singleton
import QtQuick 2.9
QtObject {
    property bool supported: false
    property bool available: false
    property string latestVersion: ""
    property string state: "idle"
    property int progress: 0
    property string statusText: ""
    function check() {}
    function update() {}
    function quitToFinish() {}
}
