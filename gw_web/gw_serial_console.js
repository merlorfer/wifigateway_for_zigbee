// Gateway-only UI addition (kept out of the CLCode01 web/ copy on purpose).
// A dedicated serial console, separate from the original "Élő log" panel
// (which was built around an occasional BLE glance: it issues a fresh
// get_logs_live command to CLCode01 every poll, capped at the last ~100
// lines of CLCode01's own buffer — fine for BLE, lossy if watched
// continuously at a fast poll rate).
//
// This panel instead auto-polls the gateway's own passively-captured copy
// of CLCode01's raw log output (/api/gw/serial-log — uart_manager.c's ring
// buffer, filled continuously regardless of HTTP activity, no UART traffic
// per poll). A separate "Frissítés" button triggers a genuine live
// get_logs_live round-trip (the existing /api/logs/live) to confirm
// CLCode01 is actually responding right now. The "Csak Zigbee" checkbox
// is the existing log_zigbee_only global setting (/api/config), just
// surfaced here too so it doesn't require leaving this panel.
(function () {
    'use strict';

    var POLL_MS = 1000;

    var style = document.createElement('style');
    style.textContent =
        '#gwsc-panel { position: fixed; left: 16px; bottom: 16px; z-index: 99998;' +
        '  font-family: -apple-system, Segoe UI, Roboto, sans-serif; font-size: 13px; }' +
        '#gwsc-toggle { background: #2c3e50; color: #fff; border: none; border-radius: 20px;' +
        '  padding: 8px 14px; cursor: pointer; box-shadow: 0 2px 8px rgba(0,0,0,0.3); }' +
        '#gwsc-body { display: none; margin-top: 8px; background: #1e1e1e; border: 1px solid #444;' +
        '  border-radius: 8px; padding: 10px; width: min(560px, 80vw); box-shadow: 0 4px 16px rgba(0,0,0,0.25); }' +
        '#gwsc-body.open { display: block; }' +
        '#gwsc-controls { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; margin-bottom: 8px; }' +
        '#gwsc-controls label { color: #ddd; font-size: 12px; display: flex; align-items: center; gap: 4px; white-space: nowrap; }' +
        '#gwsc-refresh { padding: 4px 10px; border-radius: 4px; border: 1px solid #555; background: #333; color: #fff; cursor: pointer; }' +
        '#gwsc-status { font-size: 11px; color: #999; flex: 1; min-width: 120px; }' +
        '#gwsc-box { background: #111; border: 1px solid #333; border-radius: 4px; padding: 6px 8px;' +
        '  height: 260px; overflow-y: auto; font-family: ui-monospace, Consolas, monospace; font-size: 11px; }' +
        '.gwsc-E { color: #f48771; } .gwsc-W { color: #dcdcaa; } .gwsc-I { color: #d4d4d4; } .gwsc-D { color: #9cdcfe; }';
    document.head.appendChild(style);

    var panel = document.createElement('div');
    panel.id = 'gwsc-panel';
    panel.innerHTML =
        '<button id="gwsc-toggle">&#128220; Soros konzol</button>' +
        '<div id="gwsc-body">' +
        '  <div id="gwsc-controls">' +
        '    <button id="gwsc-refresh">Frissítés</button>' +
        '    <label><input type="checkbox" id="gwsc-zigbee"> Csak Zigbee</label>' +
        '    <label><input type="checkbox" id="gwsc-autoscroll" checked> Automatikus görgetés</label>' +
        '    <span id="gwsc-status"></span>' +
        '  </div>' +
        '  <div id="gwsc-box"></div>' +
        '</div>';

    function escapeHtml(s) {
        return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
    }

    function renderLines(box, lines) {
        if (!lines) return;
        box.innerHTML = lines.map(function (line) {
            var level = line[0] || 'I';
            var cls = ['E', 'W', 'I', 'D'].indexOf(level) !== -1 ? 'gwsc-' + level : 'gwsc-I';
            return '<div class="' + cls + '">' + escapeHtml(line) + '</div>';
        }).join('');
    }

    var pollTimer = null;

    function mount() {
        document.body.appendChild(panel);

        var toggleBtn = document.getElementById('gwsc-toggle');
        var body = document.getElementById('gwsc-body');
        var box = document.getElementById('gwsc-box');
        var refreshBtn = document.getElementById('gwsc-refresh');
        var zigbeeChk = document.getElementById('gwsc-zigbee');
        var autoscrollChk = document.getElementById('gwsc-autoscroll');
        var statusEl = document.getElementById('gwsc-status');

        function poll() {
            fetch('/api/gw/serial-log')
                .then(function (r) { return r.json(); })
                .then(function (d) {
                    renderLines(box, d.lines);
                    if (autoscrollChk.checked) box.scrollTop = box.scrollHeight;
                })
                .catch(function () { /* silent — next tick retries */ });
        }

        function startPolling() {
            if (pollTimer) return;
            poll();
            pollTimer = setInterval(poll, POLL_MS);
        }

        function stopPolling() {
            if (!pollTimer) return;
            clearInterval(pollTimer);
            pollTimer = null;
        }

        toggleBtn.addEventListener('click', function () {
            var open = body.classList.toggle('open');
            if (open) startPolling(); else stopPolling();
        });

        refreshBtn.addEventListener('click', function () {
            refreshBtn.disabled = true;
            statusEl.textContent = 'Frissítés folyamatban…';
            fetch('/api/logs/live')
                .then(function (r) { return r.json(); })
                .then(function (d) {
                    var n = (d.lines || []).length;
                    var now = new Date().toLocaleTimeString();
                    statusEl.textContent = 'Utolsó élő visszaigazolás: ' + now + ' — CLCode01 válaszolt (' + n + ' sor)';
                })
                .catch(function () {
                    statusEl.textContent = 'Utolsó élő visszaigazolás: sikertelen (időtúllépés)';
                })
                .finally(function () { refreshBtn.disabled = false; });
        });

        function loadZigbeeOnlyState() {
            fetch('/api/config')
                .then(function (r) { return r.json(); })
                .then(function (d) {
                    if (d.log_zigbee_only !== undefined) zigbeeChk.checked = !!d.log_zigbee_only;
                })
                .catch(function () {});
        }

        zigbeeChk.addEventListener('change', function () {
            fetch('/api/config', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ log_zigbee_only: zigbeeChk.checked })
            }).catch(function () {});
        });

        loadZigbeeOnlyState();
    }

    if (document.body) {
        mount();
    } else {
        document.addEventListener('DOMContentLoaded', mount);
    }
})();
