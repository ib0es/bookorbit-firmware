import { encodeNVS, NVSNamespaces, NVSValue } from '@m1kad0/esp-nvs-utils';
import { DeviceInitialConfig, Language } from '../types';
import { FlasherError } from './firmwareImage';

/** Preferences namespace used by the firmware (src/hal/storage.cpp). */
export const NVS_NAMESPACE = 'bookorbit';

const utf8Len = (s: string) => new TextEncoder().encode(s).length;

// The firmware's rules for extra HTTP headers (src/core/extra_headers.cpp): the same
// text is refused here as on the device, so nothing is flashed that it would drop.
export const HTTP_HEADERS_LIMITS = { maxHeaders: 8, maxName: 64, maxValue: 512, maxTotal: 2048 } as const;
const HEADER_TOKEN = /^[!#$%&'*+.^_`|~0-9A-Za-z-]+$/;
// eslint-disable-next-line no-control-regex
const HEADER_VALUE_BAD = /[\x00-\x08\x0a-\x1f\x7f]/;
const RESERVED_HEADERS = new Set([
  'authorization',
  'host',
  'content-length',
  'content-type',
  'connection',
  'transfer-encoding',
  'accept-encoding',
  'cookie',
  'user-agent',
]);

/** Validates and normalizes extra HTTP headers ("Name: value" per line, # comments). */
export function normalizeHttpHeaders(text: string): string {
  const lines: string[] = [];
  let count = 0;
  text.split(/\r?\n/).forEach((raw, i) => {
    const line = raw.trim();
    if (!line || line.startsWith('#')) return;
    const at = { line: i + 1 };
    const colon = line.indexOf(':');
    if (colon < 0) throw new FlasherError('err_http_headers_line', at);
    const name = line.slice(0, colon).trim();
    const value = line.slice(colon + 1).trim();
    if (!name || name.length > HTTP_HEADERS_LIMITS.maxName || !HEADER_TOKEN.test(name))
      throw new FlasherError('err_http_headers_name', at);
    if (utf8Len(value) > HTTP_HEADERS_LIMITS.maxValue || HEADER_VALUE_BAD.test(value))
      throw new FlasherError('err_http_headers_value', at);
    if (RESERVED_HEADERS.has(name.toLowerCase())) throw new FlasherError('err_http_headers_reserved', { name });
    if (++count > HTTP_HEADERS_LIMITS.maxHeaders)
      throw new FlasherError('err_http_headers_many', { max: HTTP_HEADERS_LIMITS.maxHeaders });
    lines.push(`${name}: ${value}`);
  });
  const out = lines.join('\n');
  if (utf8Len(out) > HTTP_HEADERS_LIMITS.maxTotal) throw new FlasherError('err_http_headers_long');
  return out;
}

export interface BuildConfigOptions {
  wipeSd?: boolean;
  lang?: Language;
  font?: string;
}

/**
 * Validates the optional setup form and turns it into NVS string entries.
 * Passwords and SSID are kept verbatim: leading/trailing spaces are legal there.
 */
export function buildConfigEntries(cfg: DeviceInitialConfig, options: BuildConfigOptions = {}): NVSValue[] {
  const serverUrl = cfg.serverUrl?.trim() ?? '';
  const username = cfg.username?.trim() ?? '';
  const password = cfg.password ?? '';
  const wifiSsid = cfg.wifiSsid ?? '';
  const wifiPass = cfg.wifiPass ?? '';

  if (wifiPass && !wifiSsid.trim()) throw new FlasherError('err_wifi_ssid_missing');
  if (wifiSsid && utf8Len(wifiSsid) > 32) throw new FlasherError('err_wifi_ssid_len');
  const isHex64 = wifiPass.length === 64 && /^[0-9a-fA-F]{64}$/.test(wifiPass);
  if (wifiPass && (wifiPass.length < 8 || wifiPass.length > 63) && !isHex64)
    throw new FlasherError('err_wifi_pass_len');
  if (serverUrl && !/^https?:\/\/[^\s/]+/i.test(serverUrl)) throw new FlasherError('err_server_url');
  const httpHeaders = normalizeHttpHeaders(cfg.httpHeaders ?? '');
  if (httpHeaders && !serverUrl) throw new FlasherError('err_http_headers_no_server');

  const entries: NVSValue[] = [];
  const add = (name: string, value: string) => {
    if (value) entries.push({ name, encoding: 'string', value });
  };
  add('server_url', serverUrl);
  add('username', username);
  add('password', password);
  add('wifi_ssid', wifiSsid);
  add('wifi_pass', wifiPass);
  add('http_headers', httpHeaders);
  if (options.wipeSd) {
    add('wipe_sd', '1');
    add('wipe_lang', options.lang ?? 'en');
  }
  if (options.font) {
    add('reader_font', options.font);
  }
  return entries;
}

/**
 * Builds a full NVS partition image: `existing` namespaces with `entries`
 * merged into the bookorbit namespace, padded with 0xFF to `partitionSize`
 * so no stale pages survive.
 */
export function buildNvsPartition(existing: NVSNamespaces, entries: NVSValue[], partitionSize: number): Uint8Array {
  const namespaces: NVSNamespaces = { ...existing };
  const kept = (namespaces[NVS_NAMESPACE] ?? []).filter((e) => !entries.some((n) => n.name === e.name));
  namespaces[NVS_NAMESPACE] = [...kept, ...entries];

  const encoded = encodeNVS(namespaces);
  if (encoded.length > partitionSize) {
    throw new FlasherError('err_nvs_too_big');
  }
  const out = new Uint8Array(partitionSize).fill(0xff);
  out.set(encoded);
  return out;
}
