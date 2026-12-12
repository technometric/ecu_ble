'use strict';
const fs = require('node:fs');
const path = require('node:path');

// Shared .env: android/../.env, also used by firmware/release-fw.js.
const env = path.resolve(__dirname, '..', '.env');
function loadSharedEnv() {
    if (!fs.existsSync(env)) throw Error('Shared .env not found: ' + env);
    for (const line of fs.readFileSync(env, 'utf8').replace(/^\uFEFF/, '').split(/\r?\n/)) {
        const m = line.match(/^\s*([A-Z_][A-Z_0-9]*)\s*=\s*(.*?)\s*$/);
        if (!m || process.env[m[1]] !== undefined) continue;
        let value = m[2];
        if ((value.startsWith('"') && value.endsWith('"')) ||
            (value.startsWith("'") && value.endsWith("'"))) value = value.slice(1, -1);
        process.env[m[1]] = value;
    }
    for (const key of ['ADMIN_URL', 'ADMIN_PASSWORD']) {
        if (!process.env[key]) throw Error(key + ' not configured in: ' + env);
    }
}
async function main() {
    const [kind, file, version, code, ...notes] = process.argv.slice(2);
    if (!['apk', 'firmware'].includes(kind) || !file || !version || !code) {
        throw Error('Usage: node upload.js apk|firmware FILE VERSION CODE [notes]');
    }
    loadSharedEnv();
    const base = process.env.ADMIN_URL.replace(/\/+$/, '');
    const u = new URL(base);
    if (u.protocol !== 'https:' && !(u.protocol === 'http:' && ['localhost', '127.0.0.1'].includes(u.hostname))) {
        throw Error('HTTPS required outside localhost');
    }
    if (u.username || u.password || u.search || u.hash) throw Error('Invalid ADMIN_URL');
    const data = fs.readFileSync(file);
    if (!data.length) throw Error('Upload file is empty');
    console.log('Shared config: ' + env);
    console.log('Uploading ' + kind + ' v' + version + ' (' + code + ')');
    const login = await fetch(base + '/api/login', {
        method: 'POST', redirect: 'error',
        headers: {'Content-Type': 'application/json'},
        body: JSON.stringify({username: process.env.ADMIN_USERNAME || 'admin', password: process.env.ADMIN_PASSWORD})
    });
    if (!login.ok) throw Error('Login failed: HTTP ' + login.status);
    const cookie = login.headers.get('set-cookie')?.split(';')[0];
    if (!cookie) throw Error('Login returned no session cookie');
    try {
        const q = new URLSearchParams({version, code, notes: notes.join(' ')});
        const r = await fetch(base + '/api/upload/' + kind + '?' + q, {
            method: 'POST', redirect: 'error', headers: {Cookie: cookie}, body: data
        });
        const j = await r.json().catch(() => null);
        if (!r.ok) throw Error('Upload failed: HTTP ' + r.status + (typeof j?.error === 'string' ? ' — ' + j.error : ''));
        if (!j) throw Error('Invalid upload response; check Release Center before retrying');
        console.log(JSON.stringify(j, null, 2));
        console.log('Draft uploaded; publish from admin after testing.');
    } finally {
        await fetch(base + '/api/logout', {method: 'POST', redirect: 'error', headers: {Cookie: cookie}}).catch(() => {});
    }
}
main().catch(e => { console.error('ERROR: ' + e.message); process.exitCode = 1; });
