// Gateway-only UI additions (kept out of the CLCode01 web/ copy on
// purpose). Small floating panel, top-right corner, with two independent
// pieces:
//
// 1. A badge showing the CLCode01 UART wiring-check result. Polls
//    /api/gw/link-status every 2s until it reports ok:true, then stops —
//    mirrors the firmware's own link_health.c behavior (a bring-up/wiring
//    check, not a live runtime monitor).
// 2. A button to toggle the gateway's OLED display on/off, mirroring the
//    physical button on the board. Reflects state once on load and after
//    each click — not continuously polled, since nothing else changes it
//    except this button and the physical one.
(function () {
    var panel = document.createElement('div');
    panel.id = 'gw-panel';
    panel.style.cssText =
        'position:fixed;top:6px;right:6px;z-index:9999;' +
        'display:flex;gap:6px;align-items:center;' +
        'font:12px monospace;';

    var badge = document.createElement('div');
    badge.id = 'gw-link-badge';
    badge.style.cssText =
        'padding:3px 10px;border-radius:4px;color:#fff;background:#888;' +
        'box-shadow:0 1px 3px rgba(0,0,0,.4);';
    badge.textContent = 'CLCode01: ...';

    var oledBtn = document.createElement('button');
    oledBtn.id = 'gw-oled-toggle';
    oledBtn.type = 'button';
    oledBtn.textContent = 'OLED: ...';
    oledBtn.style.cssText =
        'padding:3px 10px;border-radius:4px;border:none;cursor:pointer;' +
        'color:#fff;background:#888;box-shadow:0 1px 3px rgba(0,0,0,.4);';

    panel.appendChild(badge);
    panel.appendChild(oledBtn);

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

    function setOledState(on) {
        oledBtn.style.background = on ? '#2ecc71' : '#888';
        oledBtn.textContent = 'OLED: ' + (on ? 'BE' : 'KI');
    }

    function loadOledState() {
        fetch('/api/gw/oled')
            .then(function (r) { return r.json(); })
            .then(function (d) { setOledState(!!d.on); })
            .catch(function () { oledBtn.textContent = 'OLED: ?'; });
    }

    oledBtn.addEventListener('click', function () {
        oledBtn.disabled = true;
        fetch('/api/gw/oled', { method: 'POST' })
            .then(function (r) { return r.json(); })
            .then(function (d) { setOledState(!!d.on); })
            .catch(function () { oledBtn.textContent = 'OLED: ?'; })
            .finally(function () { oledBtn.disabled = false; });
    });

    if (document.body) {
        document.body.appendChild(panel);
    } else {
        document.addEventListener('DOMContentLoaded', function () {
            document.body.appendChild(panel);
        });
    }

    pollLink();
    linkTimer = setInterval(pollLink, 2000);
    loadOledState();
})();
