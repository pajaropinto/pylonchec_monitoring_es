document.getElementById('loginForm').addEventListener('submit', async (e) => {
    e.preventDefault();
    const status = document.getElementById('loginStatus');
    status.textContent = '';
    try {
        const response = await fetch('/api/login', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({
                username: document.getElementById('username').value.trim(),
                password: document.getElementById('password').value
            })
        });
        const data = await response.json();
        if (!response.ok) throw new Error(data.error || ('Error ' + response.status));
        window.location.href = '/';
    } catch (err) {
        status.textContent = '❌ ' + err.message;
        document.getElementById('password').value = '';
    }
});
