// Pestañas "Cuenta" (todos) y "Usuarios" (solo admin)
function showMsg(id, text, isError) {
    const el = document.getElementById(id);
    if (!el) return;
    el.textContent = text;
    el.className = isError ? 'msg-error' : 'msg-ok';
}

async function postJson(url, data) {
    const response = await fetch(url, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(data)
    });
    const body = await response.json().catch(() => ({}));
    if (!response.ok) throw new Error(body.error || ('Error ' + response.status));
    return body;
}

function escapeHtml(s) {
    return String(s).replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
}

async function loadUsers() {
    try {
        const response = await fetch('/api/users');
        if (!response.ok) return;
        const users = await response.json();
        const tbody = document.getElementById('usersTableBody');
        tbody.innerHTML = '';
        users.forEach(u => {
            const tr = document.createElement('tr');
            tr.innerHTML = `
                <td>${escapeHtml(u.username)}</td>
                <td>${escapeHtml(u.role)}</td>
                <td>
                    <button class="small" data-act="edit" data-user="${escapeHtml(u.username)}" data-role="${escapeHtml(u.role)}">Editar</button>
                    <button class="small danger" data-act="del" data-user="${escapeHtml(u.username)}">Eliminar</button>
                </td>`;
            tbody.appendChild(tr);
        });
    } catch (e) {
        showMsg('usersStatus', e.message, true);
    }
}

document.addEventListener('DOMContentLoaded', () => {
    // Cambiar mi contraseña
    const pwForm = document.getElementById('passwordForm');
    if (pwForm) pwForm.addEventListener('submit', async (e) => {
        e.preventDefault();
        const n1 = document.getElementById('new_password').value;
        const n2 = document.getElementById('new_password2').value;
        if (n1 !== n2) return showMsg('passwordStatus', 'Las contraseñas nuevas no coinciden', true);
        try {
            await postJson('/api/password', {
                old_password: document.getElementById('old_password').value,
                new_password: n1
            });
            pwForm.reset();
            showMsg('passwordStatus', 'Contraseña cambiada', false);
            const warn = document.getElementById('defaultPwWarning');
            if (warn) warn.style.display = 'none';
        } catch (err) {
            showMsg('passwordStatus', err.message, true);
        }
    });

    // Usuarios (admin)
    const userForm = document.getElementById('userForm');
    if (!userForm) return;
    window.mePromise.then(me => { if (me.role === 'admin') loadUsers(); });

    userForm.addEventListener('submit', async (e) => {
        e.preventDefault();
        try {
            await postJson('/api/users', {
                username: document.getElementById('user_name').value.trim(),
                role: document.getElementById('user_role').value,
                password: document.getElementById('user_password').value
            });
            userForm.reset();
            showMsg('usersStatus', 'Usuario guardado', false);
            loadUsers();
        } catch (err) {
            showMsg('usersStatus', err.message, true);
        }
    });

    document.getElementById('usersTableBody').addEventListener('click', async (e) => {
        const btn = e.target.closest('button');
        if (!btn) return;
        const name = btn.dataset.user;
        if (btn.dataset.act === 'edit') {
            document.getElementById('user_name').value = name;
            document.getElementById('user_role').value = btn.dataset.role;
            document.getElementById('user_password').value = '';
            document.getElementById('user_password').placeholder = '(vacío = no cambiarla)';
        } else if (btn.dataset.act === 'del') {
            if (!confirm(`¿Eliminar el usuario "${name}"?`)) return;
            try {
                await postJson('/api/users/delete', { username: name });
                showMsg('usersStatus', 'Usuario eliminado', false);
                if (window.currentUser && window.currentUser.username === name) {
                    window.location.href = '/login.html';
                    return;
                }
                loadUsers();
            } catch (err) {
                showMsg('usersStatus', err.message, true);
            }
        }
    });
});
