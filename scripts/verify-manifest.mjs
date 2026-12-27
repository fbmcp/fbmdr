#!/usr/bin/env node
import { createHash, createPrivateKey, createPublicKey, verify } from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';

const PKCS8_ED25519_PREFIX = Buffer.from('302e020100300506032b657004220420', 'hex');

function parseArgs(argv) {
  const args = {};
  for (let i = 2; i < argv.length; i++) {
    const k = argv[i];
    if (k.startsWith('--') && i + 1 < argv.length) {
      args[k.slice(2)] = argv[++i];
    }
  }
  return args;
}

function parsePrivateKey(raw) {
  const trimmed = raw.trim();
  if (trimmed.includes('BEGIN PRIVATE KEY')) {
    return createPrivateKey({ key: trimmed, format: 'pem', type: 'pkcs8' });
  }
  if (/^[0-9a-fA-F]{64}$/.test(trimmed)) {
    return createPrivateKey({
      key: Buffer.concat([PKCS8_ED25519_PREFIX, Buffer.from(trimmed, 'hex')]),
      format: 'der',
      type: 'pkcs8',
    });
  }
  const b64u = Buffer.from(trimmed, 'base64url');
  if (b64u.length === 32) {
    return createPrivateKey({
      key: Buffer.concat([PKCS8_ED25519_PREFIX, b64u]),
      format: 'der',
      type: 'pkcs8',
    });
  }
  const b64 = Buffer.from(trimmed, 'base64');
  if (b64.length === 32) {
    return createPrivateKey({
      key: Buffer.concat([PKCS8_ED25519_PREFIX, b64]),
      format: 'der',
      type: 'pkcs8',
    });
  }
  return createPrivateKey({ key: b64, format: 'der', type: 'pkcs8' });
}

function getTrustedPublicKey() {
  const envKey = process.env.INTEGRITY_SIGNING_KEY?.trim();
  if (!envKey) {
    throw new Error('INTEGRITY_SIGNING_KEY environment variable is required.');
  }
  return createPublicKey(parsePrivateKey(envKey));
}

const args = parseArgs(process.argv);
const dir = path.resolve(args.dir || '');
const product = args.product || 'fbmdr';
const manifestPath = path.join(dir, 'integrity.json');
if (!fs.existsSync(manifestPath)) {
  throw new Error(`Missing ${manifestPath}`);
}

const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
const parts = String(manifest.token || '').split('.');
if (parts.length !== 3 || parts[0] !== 'FBMINT1') {
  throw new Error('Invalid FBMINT1 token format.');
}
const payload = JSON.parse(Buffer.from(parts[1], 'base64url').toString('utf8'));
if (payload.v !== 1 || payload.product !== product) {
  throw new Error(`Unexpected manifest product: ${payload.product} (expected ${product})`);
}

const pubKey = getTrustedPublicKey();
const ok = verify(
  null,
  Buffer.from(`${parts[0]}.${parts[1]}`, 'utf8'),
  pubKey,
  Buffer.from(parts[2], 'base64url'),
);
if (!ok) {
  throw new Error('Ed25519 manifest signature check failed.');
}

const entries = Object.entries(payload.files || {});
if (entries.length === 0) {
  throw new Error('Manifest file list is empty.');
}
for (const [rel, meta] of entries) {
  const full = path.join(dir, rel);
  if (!fs.existsSync(full)) {
    throw new Error(`Manifest references missing file: ${rel}`);
  }
  const bytes = fs.readFileSync(full);
  const digest = createHash('sha512').update(bytes).digest('base64url');
  if (digest !== meta.sha512 || bytes.length !== meta.size) {
    throw new Error(`Hash/size mismatch for ${rel}`);
  }
}

const tampered = Buffer.from(parts[2], 'base64url');
tampered[0] ^= 0xff;
if (verify(null, Buffer.from(`${parts[0]}.${parts[1]}`, 'utf8'), pubKey, tampered)) {
  throw new Error('Negative signature tamper check unexpectedly succeeded.');
}

console.log(
  `Verified ${product} integrity manifest (${entries.length} files, kid=${payload.kid}).`,
);
