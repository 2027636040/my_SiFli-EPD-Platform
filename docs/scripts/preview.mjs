import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { docsRoot, location } from './catalog.mjs';

const distDir = path.join(docsRoot, '.vitepress', 'dist');
const site = location(process.env.DOCS_SITE_URL);
const base = site.base; // e.g. '/projects/epd-platform/'

const args = process.argv.slice(2);
const readFlag = (name, fallback) => {
  const idx = args.indexOf(name);
  return idx !== -1 && args[idx + 1] ? args[idx + 1] : fallback;
};

const host = readFlag('--host', '127.0.0.1');
const port = Number(readFlag('--port', '4030'));

const MIME_TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.txt': 'text/plain; charset=utf-8',
  '.md': 'text/plain; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.xml': 'application/xml; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.mjs': 'application/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.svg': 'image/svg+xml; charset=utf-8',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.webp': 'image/webp',
  '.ico': 'image/x-icon',
  '.woff': 'font/woff',
  '.woff2': 'font/woff2',
  '.ttf': 'font/ttf'
};

if (!fs.existsSync(distDir)) {
  console.error(`Missing build output: ${distDir}. Run "npm run build" first.`);
  process.exit(1);
}

const notFoundPath = path.join(distDir, '404.html');
const resolvedDist = path.resolve(distDir);

function resolveStaticFile(urlPathname) {
  if (!urlPathname.startsWith(base)) return null;
  let rel;
  try {
    rel = decodeURIComponent(urlPathname.slice(base.length));
  } catch {
    return null;
  }
  const candidates = [];
  if (!rel || rel.endsWith('/')) {
    candidates.push(path.join(rel, 'index.html'));
  } else {
    candidates.push(rel, path.join(rel, 'index.html'), `${rel}.html`);
  }
  for (const candidate of candidates) {
    const full = path.resolve(resolvedDist, candidate);
    if (!full.startsWith(resolvedDist + path.sep) && full !== resolvedDist) continue;
    if (fs.existsSync(full) && fs.statSync(full).isFile()) return full;
  }
  return null;
}

const server = http.createServer((req, res) => {
  const method = req.method || 'GET';
  if (method !== 'GET' && method !== 'HEAD') {
    res.writeHead(405, { 'Content-Type': 'text/plain; charset=utf-8' });
    res.end('Method Not Allowed');
    return;
  }

  const parsed = new URL(req.url || '/', `http://${host}:${port}`);
  if (parsed.pathname === '/' || parsed.pathname === base.slice(0, -1)) {
    res.writeHead(302, { Location: base });
    res.end();
    return;
  }

  const file = resolveStaticFile(parsed.pathname);
  if (!file) {
    res.writeHead(404, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-cache' });
    if (method === 'GET' && fs.existsSync(notFoundPath)) {
      fs.createReadStream(notFoundPath).pipe(res);
    } else {
      res.end('Not Found');
    }
    return;
  }

  const ext = path.extname(file).toLowerCase();
  const contentType = MIME_TYPES[ext] || 'application/octet-stream';
  const isHashedAsset = /\/assets\/[^/]+\.[A-Za-z0-9_-]{8,}\.(?:js|css|woff2?|ttf)$/i.test(parsed.pathname);
  const stat = fs.statSync(file);
  res.writeHead(200, {
    'Content-Type': contentType,
    'Content-Length': stat.size,
    'Cache-Control': isHashedAsset ? 'public, max-age=31536000, immutable' : 'no-cache'
  });
  if (method === 'HEAD') {
    res.end();
    return;
  }
  fs.createReadStream(file).pipe(res);
});

server.on('error', (err) => {
  console.error(`Preview server error: ${err.message}`);
  process.exit(1);
});

server.listen(port, host, () => {
  console.log(`Built site served at http://localhost:${port}${base}`);
});
