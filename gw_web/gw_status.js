// Gateway-only UI additions (kept out of the CLCode01 web/ copy on
// purpose). A small floating panel, top-right corner, with:
//
// 1. The gateway's name (/api/gw/identity), also set as the browser tab
//    title, so several gateways' web UIs can be told apart.
// 2. A round "T" marker: green when the gateway has network time, orange
//    when it hasn't (the gateway doesn't touch CLCode01's clock until it
//    has). The tooltip has the local time and the state of the boot-time
//    CLCode01 start-up check. Polled slowly via /api/gw/time-status.
// 3. A badge with the CLCode01 UART wiring-check result. Polls
//    /api/gw/link-status every 2s until it reports ok:true, then stops —
//    mirrors the firmware's link_health.c (a bring-up check, not a monitor).
// 4. A button to the settings page (/gw_settings.html), where everything
//    editable lives (name, OLED, NTP servers, timezone, auto-start).
(function () {
    var ORIGINAL_TITLE = document.title;

    var CLCODE_TEXT = {
        disabled: 'kikapcsolva',
        waiting_time: 'várakozás a hálózati időre',
        waiting_link: 'várakozás a CLCode01 kapcsolatra',
        working: 'folyamatban',
        started: 'elindítva (óra beállítva, Zigbee mód)',
        already_running: 'nem volt szükség rá (a CLCode01 végig futott)',
        failed: 'SIKERTELEN – nézd meg kézzel a CLCode01-et'
    };

    var panel = document.createElement('div');
    panel.id = 'gw-panel';
    panel.style.cssText =
        'position:fixed;top:6px;right:6px;z-index:9999;' +
        'display:flex;gap:6px;align-items:center;flex-wrap:wrap;justify-content:flex-end;' +
        'font:12px monospace;';

    var nameLabel = document.createElement('span');
    nameLabel.id = 'gw-name';
    nameLabel.style.cssText =
        'padding:3px 8px;border-radius:4px;color:#fff;background:#2c3e50;' +
        'box-shadow:0 1px 3px rgba(0,0,0,.4);display:none;';

    var timeMarker = document.createElement('span');
    timeMarker.id = 'gw-time-marker';
    timeMarker.textContent = 'T';
    timeMarker.style.cssText =
        'display:inline-flex;align-items:center;justify-content:center;' +
        'width:22px;height:22px;border-radius:50%;color:#fff;background:#888;' +
        'font:bold 12px sans-serif;box-shadow:0 1px 3px rgba(0,0,0,.4);cursor:help;';
    timeMarker.title = 'Idő: ...';

    var badge = document.createElement('div');
    badge.id = 'gw-link-badge';
    badge.style.cssText =
        'padding:3px 10px;border-radius:4px;color:#fff;background:#888;' +
        'box-shadow:0 1px 3px rgba(0,0,0,.4);';
    badge.textContent = 'CLCode01: ...';

    var settingsLink = document.createElement('a');
    settingsLink.id = 'gw-settings-link';
    settingsLink.href = '/gw_settings.html';
    settingsLink.textContent = '⚙ Beállítások';
    settingsLink.style.cssText =
        'padding:3px 10px;border-radius:4px;color:#fff;background:#555;text-decoration:none;' +
        'box-shadow:0 1px 3px rgba(0,0,0,.4);';

    panel.appendChild(nameLabel);
    panel.appendChild(timeMarker);
    panel.appendChild(badge);
    panel.appendChild(settingsLink);

    function loadIdentity() {
        fetch('/api/gw/identity')
            .then(function (r) { return r.json(); })
            .then(function (d) {
                if (d.name) {
                    nameLabel.textContent = d.name;
                    nameLabel.style.display = '';
                    document.title = d.name + ' — ' + ORIGINAL_TITLE;
                }
            })
            .catch(function () {});
    }

    function setLinkState(ok) {
        badge.style.background = ok ? '#2ecc71' : '#e74c3c';
        badge.textContent = 'CLCode01: ' + (ok ? 'OK' : 'nincs kapcsolat');
    }

    var linkTimer = null;

    function pollLink() {
        fetch('/api/gw/link-status')
            .then(function (r) { return r.json(); })
            .then(function (d) {
                setLinkState(!!d.ok);
                if (d.ok && linkTimer) {
                    clearInterval(linkTimer);
                    linkTimer = null;
                }
            })
            .catch(function () {
                setLinkState(false);
            });
    }

    function pollTime() {
        fetch('/api/gw/time-status')
            .then(function (r) { return r.json(); })
            .then(function (d) {
                timeMarker.style.background = d.synced ? '#2ecc71' : '#e67e22';
                var lines = [];
                lines.push(d.synced
                    ? 'Idő szinkronizálva. Helyi idő: ' + d.local_time
                    : 'Az idő NINCS szinkronizálva (internet / időszerver?)');
                lines.push('CLCode01 automatikus indítás: ' + (CLCODE_TEXT[d.clcode] || d.clcode));
                timeMarker.title = lines.join('\n');
            })
            .catch(function () {
                timeMarker.style.background = '#888';
                timeMarker.title = 'Az idő állapota nem kérdezhető le';
            });
    }

    if (document.body) {
        document.body.appendChild(panel);
    } else {
        document.addEventListener('DOMContentLoaded', function () {
            document.body.appendChild(panel);
        });
    }

    loadIdentity();
    pollLink();
    linkTimer = setInterval(pollLink, 2000);
    pollTime();
    setInterval(pollTime, 10000);
})();
