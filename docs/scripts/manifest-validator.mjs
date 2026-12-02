import fs from 'node:fs';
import path from 'node:path';
import { repositoryRoot } from './catalog.mjs';

const SCHEMA_PATH = path.join(repositoryRoot, 'tools/app.schema.json');

export function loadManifestSchema() {
  return JSON.parse(fs.readFileSync(SCHEMA_PATH, 'utf8'));
}

function utf8Bytes(str) {
  return Buffer.byteLength(str, 'utf8');
}

function isPlainObject(v) {
  return typeof v === 'object' && v !== null && !Array.isArray(v);
}

/**
 * Validate an app.json manifest object (full or partial snippet) against tools/app.schema.json
 * plus UTF-8 byte-length invariants from tools/package_app.py & tools/i18n.py.
 * Returns an array of human-readable error strings (empty when valid).
 */
export function validateManifest(obj, { partial = false, schema = loadManifestSchema() } = {}) {
  const errors = [];
  if (!isPlainObject(obj)) {
    return ['Manifest must be a JSON object'];
  }

  const props = schema.properties || {};
  const reservedIds = new Set(props.id?.not?.enum || ['all', 'none', 'Main', 'settings', 'files', 'portal']);
  const idRe = new RegExp(props.id?.pattern || '^[a-z0-9_]{1,7}$');
  const localeRe = new RegExp(props.default_locale?.pattern || '^[a-z]{2,3}_[a-z]{2}$');
  const widgetIdRe = new RegExp(props.widgets?.items?.properties?.id?.pattern || '^[A-Za-z0-9_-]{1,23}$');
  const extRe = new RegExp(props.file_extensions?.items?.pattern || '^[a-z0-9]+$');

  if (!partial) {
    for (const reqKey of schema.required || ['abi', 'id', 'version', 'data_version', 'name']) {
      if (!(reqKey in obj)) {
        errors.push(`Missing required field "${reqKey}"`);
      }
    }
    const depReq = schema.dependentRequired || {};
    for (const [key, deps] of Object.entries(depReq)) {
      if (key in obj) {
        for (const dep of deps) {
          if (!(dep in obj)) {
            errors.push(`Field "${key}" requires "${dep}" to be present`);
          }
        }
      }
    }
  }

  if ('abi' in obj) {
    if (!Number.isInteger(obj.abi) || obj.abi !== props.abi?.const) {
      errors.push(`"abi" must be integer ${props.abi?.const ?? 2} (got ${JSON.stringify(obj.abi)})`);
    }
  }

  if ('id' in obj) {
    if (typeof obj.id !== 'string' || !idRe.test(obj.id)) {
      errors.push(`"id" must match ${idRe} (got ${JSON.stringify(obj.id)})`);
    } else if (reservedIds.has(obj.id)) {
      errors.push(`"id" must not use reserved identifier "${obj.id}"`);
    }
  }

  for (const verField of ['version', 'data_version']) {
    if (verField in obj) {
      if (!Number.isInteger(obj[verField]) || obj[verField] < 1 || obj[verField] > 0xffffffff) {
        errors.push(`"${verField}" must be a positive uint32 integer (got ${JSON.stringify(obj[verField])})`);
      }
    }
  }

  if ('name' in obj) {
    if (typeof obj.name !== 'string' || !obj.name.trim() || obj.name.includes('\0') || utf8Bytes(obj.name) < 1 || utf8Bytes(obj.name) > 47) {
      errors.push(`"name" must be a non-empty string occupying 1-47 UTF-8 bytes`);
    }
  }

  if ('default_locale' in obj) {
    if (typeof obj.default_locale !== 'string' || !localeRe.test(obj.default_locale)) {
      errors.push(`"default_locale" must match ${localeRe} (got ${JSON.stringify(obj.default_locale)})`);
    }
  }

  if ('localized_names' in obj) {
    if (!isPlainObject(obj.localized_names) || Object.keys(obj.localized_names).length < 1) {
      errors.push(`"localized_names" must be a non-empty object`);
    } else {
      for (const [loc, val] of Object.entries(obj.localized_names)) {
        if (!localeRe.test(loc)) {
          errors.push(`"localized_names" key "${loc}" must match ${localeRe}`);
        }
        if (typeof val !== 'string' || !val.trim() || val.includes('\0') || utf8Bytes(val) < 1 || utf8Bytes(val) > 47) {
          errors.push(`"localized_names.${loc}" must occupy 1-47 UTF-8 bytes`);
        }
      }
      if ('default_locale' in obj && typeof obj.default_locale === 'string' && !(obj.default_locale in obj.localized_names)) {
        errors.push(`"localized_names" must include "default_locale" ("${obj.default_locale}")`);
      }
    }
  }

  if ('kind' in obj) {
    const allowedKinds = props.kind?.enum || ['module', 'resources'];
    if (!allowedKinds.includes(obj.kind)) {
      errors.push(`"kind" must be one of ${JSON.stringify(allowedKinds)}`);
    }
  }

  for (const boolKey of ['settings', 'background', 'lockscreen', 'sleep_cover']) {
    if (boolKey in obj && typeof obj[boolKey] !== 'boolean') {
      errors.push(`"${boolKey}" must be boolean`);
    }
  }

  if ('widgets' in obj) {
    if (!Array.isArray(obj.widgets) || obj.widgets.length > (props.widgets?.maxItems ?? 2)) {
      errors.push(`"widgets" must be an array of at most ${props.widgets?.maxItems ?? 2} items`);
    } else {
      const allowedTemplates = props.widgets?.items?.properties?.template?.enum || ['metric', 'progress', 'list', 'media', 'actions', 'canvas'];
      const allowedSizes = props.widgets?.items?.properties?.sizes?.items?.enum || ['2x1', '2x2', '4x1', '4x2'];
      for (const [idx, w] of obj.widgets.entries()) {
        if (!isPlainObject(w) || typeof w.id !== 'string' || !widgetIdRe.test(w.id)) {
          errors.push(`"widgets[${idx}].id" is required and must match ${widgetIdRe}`);
          continue;
        }
        if ('title' in w && (typeof w.title !== 'string' || utf8Bytes(w.title) < 1 || utf8Bytes(w.title) > 31)) {
          errors.push(`"widgets[${idx}].title" must occupy 1-31 UTF-8 bytes`);
        }
        if ('template' in w && !allowedTemplates.includes(w.template)) {
          errors.push(`"widgets[${idx}].template" must be one of ${JSON.stringify(allowedTemplates)}`);
        }
        if ('sizes' in w) {
          if (!Array.isArray(w.sizes) || new Set(w.sizes).size !== w.sizes.length || w.sizes.some((s) => !allowedSizes.includes(s))) {
            errors.push(`"widgets[${idx}].sizes" must contain unique values from ${JSON.stringify(allowedSizes)}`);
          }
        }
      }
    }
  }

  if ('file_extensions' in obj) {
    if (!Array.isArray(obj.file_extensions) ||
        new Set(obj.file_extensions).size !== obj.file_extensions.length ||
        obj.file_extensions.some((ext) => typeof ext !== 'string' || !extRe.test(ext))) {
      errors.push(`"file_extensions" must be an array of unique lowercase alphanumeric strings without dots`);
    }
  }

  if ('file_volume' in obj) {
    const allowedVols = props.file_volume?.enum || ['flash', 'sdcard'];
    if (!allowedVols.includes(obj.file_volume)) {
      errors.push(`"file_volume" must be one of ${JSON.stringify(allowedVols)}`);
    }
  }

  if (obj.kind === 'resources') {
    if (obj.settings === true) errors.push(`Resource packages ("kind": "resources") cannot set "settings": true`);
    if (obj.lockscreen === true) errors.push(`Resource packages ("kind": "resources") cannot set "lockscreen": true`);
    if (obj.background === true) errors.push(`Resource packages ("kind": "resources") cannot set "background": true`);
    if ('file_volume' in obj) errors.push(`Resource packages ("kind": "resources") cannot declare "file_volume"`);
    if (Array.isArray(obj.file_extensions) && obj.file_extensions.length > 0) {
      errors.push(`Resource packages ("kind": "resources") cannot declare non-empty "file_extensions"`);
    }
  }

  return errors;
}

export function classifyAndValidateDocJsonBlock(parsed, schema = loadManifestSchema()) {
  if (!isPlainObject(parsed)) return [];
  // Exclude /api/info, /api/apps, /api/package, and board template layout JSON payloads
  if ('boot_session' in parsed || 'volumes' in parsed || 'apps' in parsed ||
      'upload' in parsed || 'error' in parsed || 'username' in parsed ||
      'cards' in parsed || 'columns' in parsed || 'rows' in parsed) {
    return [];
  }
  // i18n translation table (locales + strings)
  if ('locales' in parsed && 'strings' in parsed) {
    const errs = [];
    const localeRe = /^[a-z]{2,3}_[a-z]{2}$/;
    if (!Array.isArray(parsed.locales) || parsed.locales.length === 0 ||
        new Set(parsed.locales).size !== parsed.locales.length ||
        parsed.locales.some((l) => typeof l !== 'string' || !localeRe.test(l))) {
      errs.push('i18n JSON "locales" must be a non-empty unique array of canonical language_region codes');
    } else if (!isPlainObject(parsed.strings)) {
      errs.push('i18n JSON "strings" must be an object');
    } else {
      for (const [k, row] of Object.entries(parsed.strings)) {
        if (!isPlainObject(row)) {
          errs.push(`i18n string "${k}" must map locales to strings`);
          continue;
        }
        for (const loc of parsed.locales) {
          if (typeof row[loc] !== 'string') {
            errs.push(`i18n string "${k}" missing translation for "${loc}"`);
          }
        }
      }
    }
    return errs;
  }
  // Complete app.json manifest (contains abi or id + version + data_version)
  if ('abi' in parsed || ('id' in parsed && 'version' in parsed && 'data_version' in parsed)) {
    return validateManifest(parsed, { partial: false, schema });
  }
  // Partial app.json manifest fragment (only contains known app.json properties)
  const schemaKeys = new Set([
    ...Object.keys(schema.properties || {}),
    'package_format', 'build_id', 'files_sha256', 'load_bytes', 'libraries'
  ]);
  const keys = Object.keys(parsed);
  if (keys.length > 0 && keys.every((k) => schemaKeys.has(k))) {
    return validateManifest(parsed, { partial: true, schema });
  }
  return [];
}
