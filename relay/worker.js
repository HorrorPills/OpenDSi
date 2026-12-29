// OpenDSi problem reports: the relay (a Cloudflare Worker with a D1 database). GPL-3.0, as OpenDSi.
// A console sends a report only if its user said yes. This file is public so that everybody can see what is kept.
// Kept: the fields in FIELDS and how often the same problem came in. Not kept: the IP address, any other header, any other field.
// POST /r      one report: lines "name=value", 1,500 bytes at most
// GET  /list   all problems, newest first; only with the owner's key
const FIELDS = {
  ver:   /^[0-9]{1,2}\.[0-9]{1,2}\.[0-9]{1,3}$/,        // OpenDSi version
  kind:  /^(crash|freeze|start|slow)$/,                 // what happened
  sys:   /^(gba|nds|menu)$/,
  code:  /^[A-Z0-9]{4}(-[0-9]{1,3})?$/,                 // game code and revision from the header of the game
  title: /^[A-Z0-9 .!&'_-]{1,12}$/,                     // 12 letters from the header, not the file name
  pc:    /^[0-9a-f]{8}$/,                               // where the program stopped
  lr:    /^[0-9a-f]{8}$/,
  gpc:   /^[0-9a-f]{8}$/,                               // where the game was
  why:   /^[a-z0-9_ ]{1,48}$/,                          // kind of the error
  regs:  /^([0-9a-f]{8} ?){1,16}$/,
  stack: /^([0-9a-f]{8} ?){1,16}$/,
  info:  /^[0-9a-f]{8}$/,                               // DS: which functions of the game OpenDSi found
  fps:   /^[0-9]{1,2}(\.[0-9])?$/,
  secs:  /^[0-9]{1,6}$/,                                // how long the game ran
  text:  /^([0-9a-f]{8} ?){1,16}$/,                     // menu crash: 8 words of OpenDSi's own program (never of a game)
  card:  /^[0-9]{1,10}( [0-9]{1,10}){3}$/,               // DS: pictures, card requests (last, in work), SD card errors
};
const MUST = ['ver', 'kind', 'sys'];
const MAX_BYTES = 1500, PER_MINUTE = 6, NEW_PER_DAY = 500, ALL_PER_DAY = 20000;

export function parse(text) {
  const r = {};
  for (const line of text.split('\n')) {
    const i = line.indexOf('=');
    if (i < 1) continue;
    const k = line.slice(0, i), v = line.slice(i + 1).trim();
    if (Object.hasOwn(FIELDS, k) && FIELDS[k].test(v)) r[k] = v;
  }
  return MUST.every(k => r[k]) ? r : null;
}
// The same problem: version, kind, system, game and place are the same.
export const group = r => [r.ver, r.kind, r.sys, r.code || '-', r.pc || '-', r.why || '-'].join('|');

let minute = 0, seen = new Map();                       // in memory for one minute only: stops one sender from flooding
export function tooMany(ip, now) {
  const m = Math.floor(now / 60000);
  if (m !== minute) { minute = m; seen = new Map(); }
  const n = (seen.get(ip) || 0) + 1;
  seen.set(ip, n);
  return n > PER_MINUTE;
}
const say = (s, status = 200) => new Response(s + '\n', { status, headers: { 'content-type': 'text/plain; charset=utf-8', 'cache-control': 'no-store' } });

export async function save(db, r, now) {
  const day = new Date(now).toISOString().slice(0, 10), key = group(r);
  const c = await db.prepare('INSERT INTO days(day, n, fresh) VALUES(?1, 1, 0) ON CONFLICT(day) DO UPDATE SET n = n + 1 RETURNING n, fresh').bind(day).first();
  if (c.n > ALL_PER_DAY) return 'full';
  const u = await db.prepare('UPDATE problems SET n = n + 1, last = ?2 WHERE key = ?1').bind(key, day).run();
  if (u.meta.changes) return 'ok';
  if (c.fresh >= NEW_PER_DAY) return 'full';
  await db.batch([
    db.prepare('INSERT INTO problems(key, n, first, last, ver, kind, sys, code, title, body) VALUES(?1, 1, ?2, ?2, ?3, ?4, ?5, ?6, ?7, ?8) ON CONFLICT(key) DO UPDATE SET n = n + 1')
      .bind(key, day, r.ver, r.kind, r.sys, r.code || '', r.title || '', JSON.stringify(r)),
    db.prepare('UPDATE days SET fresh = fresh + 1 WHERE day = ?1').bind(day),
  ]);
  return 'new';
}
export default {
  async fetch(req, env) {
    const url = new URL(req.url);
    if (req.method === 'POST' && url.pathname === '/r') {
      if (tooMany(req.headers.get('cf-connecting-ip') || '', Date.now())) return say('wait', 429);
      if (Number(req.headers.get('content-length') || MAX_BYTES + 1) > MAX_BYTES) return say('too long', 413);
      const text = await req.text();
      const r = text.length <= MAX_BYTES ? parse(text) : null;
      if (!r) return say('not a report', 400);
      const s = await save(env.DB, r, Date.now());
      return say(s, s === 'full' ? 429 : 200);
    }
    if (req.method === 'GET' && url.pathname === '/list') {
      if (!env.READ_KEY || req.headers.get('authorization') !== 'Bearer ' + env.READ_KEY) return say('no', 403);
      const q = await env.DB.prepare('SELECT * FROM problems ORDER BY last DESC, n DESC LIMIT 1000').all();
      return new Response(JSON.stringify(q.results), { headers: { 'content-type': 'application/json', 'cache-control': 'no-store' } });
    }
    return say('OpenDSi problem reports');
  },
};
