// Sesión: si el servidor responde 401 se vuelve a la pantalla de acceso.
(function () {
    const originalFetch = window.fetch.bind(window);
    window.fetch = async function (...args) {
        const response = await originalFetch(...args);
        if (response.status === 401) {
            window.location.href = '/login.html';
        }
        return response;
    };
})();

// Usuario actual (se resuelve cuando /api/me responde)
window.mePromise = fetch('/api/me').then(r => r.json()).then(me => {
    window.currentUser = me;
    document.addEventListener('DOMContentLoaded', () => applyRole(me));
    if (document.readyState !== 'loading') applyRole(me);
    return me;
});

function applyRole(me) {
    const ver = document.getElementById('appVersion');
    if (ver && me.version) ver.textContent = 'v' + me.version;
    const who = document.getElementById('currentUserName');
    if (who) {
        who.textContent = me.username + ' ';
        const r = document.createElement('span');
        r.className = 'role';
        r.textContent = '(' + me.role + ')';
        who.appendChild(r);
    }
    document.querySelectorAll('.admin-only').forEach(el => {
        el.style.display = me.role === 'admin' ? '' : 'none';
    });
    const warn = document.getElementById('defaultPwWarning');
    if (warn) warn.style.display = me.default_password ? 'block' : 'none';
}

async function logout() {
    try { await fetch('/api/logout', { method: 'POST' }); } catch (e) { }
    window.location.href = '/login.html';
}
