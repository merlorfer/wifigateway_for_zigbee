/**
 * gw_config_tools.js - Config export/import panel, ported from
 * CLCode01/tools/usb_proxy/proxy-tools.js (the standalone Python USB-proxy
 * tool's "Config tools" panel). Same feature, same underlying CLCode01
 * commands (get_rules / export_config / upload_begin/chunk/commit — see
 * CLCode01/main/ble_handlers.c), just reachable over WiFi through this
 * gateway's own /api/gw/rules.txt and /api/gw/config.json endpoints
 * instead of requiring a PC tethered by USB running proxy.py.
 *
 * Kept separate from gw_status.js on purpose — independent gateway-only
 * UI addition, not part of the CLCode01 web/ copy.
 */
(function () {
    'use strict';

    var style = document.createElement('style');
    style.textContent =
        '#gw-tools-panel { position: fixed; right: 16px; bottom: 16px; z-index: 99999;' +
        '  font-family: -apple-system, Segoe UI, Roboto, sans-serif; font-size: 13px; }' +
        '#gw-tools-toggle { background: #2c3e50; color: #fff; border: none; border-radius: 20px;' +
        '  padding: 8px 14px; cursor: pointer; box-shadow: 0 2px 8px rgba(0,0,0,0.3); }' +
        '#gw-tools-body { display: none; margin-top: 8px; background: #fff; border: 1px solid #ccc;' +
        '  border-radius: 8px; padding: 12px; width: 240px; box-shadow: 0 4px 16px rgba(0,0,0,0.25); }' +
        '#gw-tools-body.open { display: block; }' +
        '#gw-tools-body h4 { margin: 0 0 8px 0; color: #2c3e50; }' +
        '#gw-tools-body button { display: block; width: 100%; margin-bottom: 6px; padding: 6px 8px;' +
        '  border: 1px solid #ccc; border-radius: 4px; background: #f5f5f5; cursor: pointer; text-align: left; }' +
        '#gw-tools-body button:hover { background: #e8e8e8; }' +
        '#gw-tools-status { margin-top: 6px; font-size: 12px; color: #555; white-space: pre-wrap; word-break: break-word; }' +
        '#gw-tools-status.error { color: #c0392b; }';
    document.head.appendChild(style);

    var panel = document.createElement('div');
    panel.id = 'gw-tools-panel';
    panel.innerHTML =
        '<button id="gw-tools-toggle">&#9881; Konfig eszközök</button>' +
        '<div id="gw-tools-body">' +
        '  <h4>Konfig export / import</h4>' +
        '  <button id="gwt-export-rules">Szabályok export → rules.txt</button>' +
        '  <button id="gwt-import-rules">Szabályok import fájlból...</button>' +
        '  <button id="gwt-export-config">Konfig export → config.json</button>' +
        '  <button id="gwt-import-config">Konfig import fájlból...</button>' +
        '  <input type="file" id="gwt-file-input" style="display:none">' +
        '  <div id="gw-tools-status"></div>' +
        '</div>';

    function mount() {
        document.body.appendChild(panel);

        var toggleBtn = document.getElementById('gw-tools-toggle');
        var body = document.getElementById('gw-tools-body');
        var statusEl = document.getElementById('gw-tools-status');
        var fileInput = document.getElementById('gwt-file-input');

        toggleBtn.addEventListener('click', function () { body.classList.toggle('open'); });

        function setStatus(msg, isError) {
            statusEl.textContent = msg;
            statusEl.classList.toggle('error', !!isError);
        }

        function downloadBlob(filename, mime, text) {
            var blob = new Blob([text], { type: mime });
            var url = URL.createObjectURL(blob);
            var a = document.createElement('a');
            a.href = url;
            a.download = filename;
            document.body.appendChild(a);
            a.click();
            a.remove();
            URL.revokeObjectURL(url);
        }

        function exportFile(endpoint, filename, mime) {
            setStatus('Exportálás...');
            fetch(endpoint)
                .then(function (res) {
                    if (!res.ok) throw new Error('HTTP ' + res.status);
                    return res.text();
                })
                .then(function (text) {
                    downloadBlob(filename, mime, text);
                    setStatus(filename + ' mentve');
                })
                .catch(function (e) { setStatus('Export sikertelen: ' + e.message, true); });
        }

        function pickFileThen(onText) {
            fileInput.value = '';
            fileInput.onchange = function () {
                var file = fileInput.files[0];
                if (!file) return;
                var reader = new FileReader();
                reader.onload = function () { onText(reader.result); };
                reader.onerror = function () { setStatus('A fájl nem olvasható', true); };
                reader.readAsText(file);
            };
            fileInput.click();
        }

        function importFile(endpoint, contentType, text, label) {
            setStatus(label + ' importálása (nagyobb fájlnál ez pár másodpercig tarthat)...');
            fetch(endpoint, { method: 'POST', headers: { 'Content-Type': contentType }, body: text })
                .then(function (res) { return res.json(); })
                .then(function (data) {
                    if (data.success) {
                        var extra = '';
                        if (data.devices_imported !== undefined) extra += ' Eszközök: ' + data.devices_imported;
                        if (data.rule_count !== undefined) extra += ' Szabályok: ' + data.rule_count;
                        setStatus(label + ' importálva.' + extra);
                    } else {
                        setStatus('Import sikertelen: ' + (data.message || 'ismeretlen hiba'), true);
                    }
                })
                .catch(function (e) { setStatus('Import sikertelen: ' + e.message, true); });
        }

        document.getElementById('gwt-export-rules').addEventListener('click', function () {
            exportFile('/api/gw/rules.txt', 'rules.txt', 'text/plain');
        });
        document.getElementById('gwt-export-config').addEventListener('click', function () {
            exportFile('/api/gw/config.json', 'config.json', 'application/json');
        });
        document.getElementById('gwt-import-rules').addEventListener('click', function () {
            pickFileThen(function (text) { importFile('/api/gw/rules.txt', 'text/plain', text, 'Szabályok'); });
        });
        document.getElementById('gwt-import-config').addEventListener('click', function () {
            pickFileThen(function (text) { importFile('/api/gw/config.json', 'application/json', text, 'Konfig'); });
        });
    }

    if (document.body) {
        mount();
    } else {
        document.addEventListener('DOMContentLoaded', mount);
    }
})();
