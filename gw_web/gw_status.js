// Gateway-only UI additions (kept out of the CLCode01 web/ copy on
// purpose). Small floating panel, top-right corner, with three independent
// pieces:
//
// 1. An editable identity label (/api/gw/identity, NVS-backed) so a tab
//    can be told apart when several gateways' web UIs are open at once —
//    also set as the browser tab/window title, not just shown in-page.
// 2. A badge showing the CLCode01 UART wiring-check result. Polls
//    /api/gw/link-status every 2s until it reports ok:true, then stops —
//    mirrors the firmware's own link_health.c behavior (a bring-up/wiring
//    check, not a live runtime monitor).
// 3. A button to toggle the gateway's OLED display on/off, mirroring the
//    physical button on the board. Reflects state once on load and after
//    each click — not continuously polled, since nothing else changes it
//    except this button and the physical one.
(function () {
    var ORIGINAL_TITLE = document.title;

    var panel = document.createElement('div');
    panel.id = 'gw-panel';
    panel.style.cssText =
        'position:fixed;top:6px;right:6px;z-index:9999;' +
        'display:flex;flex-direction:column;align-items:flex-end;gap:4px;' +
        'font:12px monospace;';

    var identityRow = document.createElement('div');
    identityRow.style.cssText = 'display:flex;gap:4px;align-items:center;';

    var identityInput = document.createElement('input');
    identityInput.id = 'gw-identity-input';
    identityInput.type = 'text';
    identityInput.maxLength = 32;
    identityInput.placeholder = 'Gateway neve...';
    identityInput.style.cssText =
        'width:110px;padding:3px 6px;border-radius:4px;border:1px solid #888;' +
        'font:12px monospace;background:#fff;color:#333;';

    var identitySaveBtn = document.createElement('button');
    identitySaveBtn.id = 'gw-identity-save';
    identitySaveBtn.type = 'button';
    identitySaveBtn.textContent = 'Mentés';
    identitySaveBtn.style.cssText =
        'padding:3px 8px;border-radius:4px;border:none;cursor:pointer;' +
        'color:#fff;background:#555;box-shadow:0 1px 3px rgba(0,0,0,.4);';

    identityRow.appendChild(identityInput);
    identityRow.appendChild(identitySaveBtn);

    var statusRow = document.createElement('div');
    statusRow.style.cssText = 'display:flex;gap:6px;align-items:center;';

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

    statusRow.appendChild(badge);
    statusRow.appendChild(oledBtn);

    panel.appendChild(identityRow);
    panel.appendChild(statusRow);

    function applyTitle(name) {
        document.title = name ? (name + ' — ' + ORIGINAL_TITLE) : ORIGINAL_TITLE;
    }

    function loadIdentity() {
        fetch('/api/gw/identity')
            .then(function (r) { return r.json(); })
            .then(function (d) {
                identityInput.value = d.name || '';
                applyTitle(d.name);
            })
            .catch(function () {});
    }

    identitySaveBtn.addEventListener('click', function () {
        identitySaveBtn.disabled = true;
        fetch('/api/gw/identity', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ name: identityInput.value })
        })
            .then(function (r) { return r.json(); })
            .then(function (d) {
                identityInput.value = d.name || '';
                applyTitle(d.name);
            })
            .catch(function () {})
            .finally(function () { identitySaveBtn.disabled = false; });
    });
    identityInput.addEventListener('keydown', function (e) {
        if (e.key === 'Enter') identitySaveBtn.click();
    });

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

    loadIdentity();
    pollLink();
    linkTimer = setInterval(pollLink, 2000);
    loadOledState();
})();
