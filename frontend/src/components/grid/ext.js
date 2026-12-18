/* 扩展框 / 表单视图 / 二进制与语法高亮辅助（与参考原型 uv-ext-feature 对齐） */

export function escH(s) {
  s = (s === null || s === undefined) ? '' : String(s)
  return s.replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]))
}

/* ---------- binary helpers ---------- */
export function isBinType(ty) {
  return /BLOB|BINARY|BYTEA|VARBINARY|LONGBLOB|MEDIUMBLOB|TINYBLOB|RAW|IMAGE|GEOMETRY/i.test(String(ty || ''))
}

/** 列是否按二进制单元格展示（排除 varchar/char/text 等文本类型） */
export function isBinaryColumn(col) {
  if (!col) return false
  if (col.blob) return true
  const t = String(col.type || col.type_name || '')
  if (/^varchar|^char|^nvarchar|^nchar|^text|^longtext|^mediumtext|^tinytext|^string/i.test(t)) return false
  return isBinType(t)
}

export function byteLen(s) {
  if (s === null || s === undefined) return 0
  if (s instanceof Uint8Array) return s.length
  if (ArrayBuffer.isView(s)) return s.byteLength
  const str = typeof s === 'string' ? s : String(s)
  if (/^0x[0-9a-f]+$/i.test(str)) return Math.floor((str.length - 2) / 2)
  return str.length
}

export function fmtBytes(n) {
  n = Number(n) || 0
  if (n < 1024) return n + ' B'
  if (n < 1024 * 1024) return (n / 1024).toFixed(n < 10240 ? 1 : 0) + ' KB'
  return (n / 1024 / 1024).toFixed(1) + ' MB'
}

export function bytesOf(v) {
  if (v === null || v === undefined) return new Uint8Array(0)
  if (v instanceof Uint8Array) return v
  if (ArrayBuffer.isView(v)) return new Uint8Array(v.buffer, v.byteOffset, v.byteLength)
  const s = typeof v === 'string' ? v : String(v)
  if (/^0x[0-9a-f]+$/i.test(s)) {
    let h = s.slice(2)
    if (h.length % 2) h = '0' + h
    const a = new Uint8Array(h.length / 2)
    for (let i = 0; i < a.length; i++) a[i] = parseInt(h.substr(i * 2, 2), 16)
    return a
  }
  const a = new Uint8Array(s.length)
  for (let k = 0; k < s.length; k++) a[k] = s.charCodeAt(k) & 255
  return a
}

export function base64ToBytes(b64) {
  try {
    const bin = atob(String(b64 || ''))
    const u8 = new Uint8Array(bin.length)
    for (let i = 0; i < bin.length; i++) u8[i] = bin.charCodeAt(i)
    return u8
  } catch (e) {
    return new Uint8Array(0)
  }
}

export function bytesToBase64(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes || [])
  const chunk = 0x8000
  let out = ''
  for (let i = 0; i < u8.length; i += chunk) {
    out += String.fromCharCode.apply(null, u8.subarray(i, Math.min(u8.length, i + chunk)))
  }
  try { return btoa(out) } catch (e) { return '' }
}

export function bytesToBinStr(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes || [])
  let out = ''
  const chunk = 0x2000
  for (let i = 0; i < u8.length; i += chunk) {
    out += String.fromCharCode.apply(null, u8.subarray(i, Math.min(u8.length, i + chunk)))
  }
  return out
}

export function hexDump(bytes) {
  const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes || [])
  const lines = []
  for (let off = 0; off < u8.length; off += 16) {
    const chunk = u8.subarray(off, Math.min(u8.length, off + 16))
    const hex = []
    let ascii = ''
    for (let i = 0; i < 16; i++) {
      if (i < chunk.length) {
        const b = chunk[i]
        hex.push((b < 16 ? '0' : '') + b.toString(16).toUpperCase())
        ascii += (b >= 32 && b < 127) ? String.fromCharCode(b) : '.'
      } else hex.push('  ')
    }
    const hx = hex.slice(0, 8).join(' ') + '  ' + hex.slice(8).join(' ')
    lines.push(('00000000' + off.toString(16).toUpperCase()).slice(-8) + '  ' + hx + '  |' + ascii + '|')
  }
  return lines.join('\n')
}

/** 严格解析 HEX dump：拒绝非法字符与奇数长度（不保存垃圾数据） */
export function parseHexDump(text) {
  const out = []
  const lines = String(text || '').split(/\r?\n/)
  for (let li = 0; li < lines.length; li++) {
    const line = lines[li]
    if (!line.trim()) continue
    const bar = line.indexOf('|')
    let main = bar >= 0 ? line.slice(0, bar) : line
    main = main.replace(/^\s*[0-9a-fA-F]{4,16}\s{2}/, '')
    const trimmed = main.trim()
    if (!trimmed) continue
    if (/[^0-9a-fA-F\s]/.test(trimmed)) {
      throw new Error('第 ' + (li + 1) + ' 行包含非法十六进制字符（只允许 0-9 / A-F）')
    }
    const toks = trimmed.split(/\s+/).filter(Boolean)
    let hex = ''
    for (const tok of toks) {
      if (tok.length % 2 === 1) throw new Error('第 ' + (li + 1) + ' 行十六进制长度为奇数')
      hex += tok
    }
    if (hex.length % 2 === 1) throw new Error('第 ' + (li + 1) + ' 行十六进制长度为奇数')
    for (let k = 0; k < hex.length; k += 2) out.push(parseInt(hex.substr(k, 2), 16))
  }
  return Uint8Array.from(out)
}

export function bytesEqual(a, b) {
  const x = a instanceof Uint8Array ? a : new Uint8Array(a || [])
  const y = b instanceof Uint8Array ? b : new Uint8Array(b || [])
  if (x.length !== y.length) return false
  for (let i = 0; i < x.length; i++) if (x[i] !== y[i]) return false
  return true
}

/* ---------- syntax highlight ---------- */
export function hlJSON(text) {
  const re = /("(?:\\u[0-9a-fA-F]{4}|\\[^u]|[^\\"])*"(\s*:)?)|(-?\b\d+(?:\.\d+)?(?:[eE][+-]?\d+)?\b)|\b(true|false|null)\b|([{}\[\],:])/g
  let out = '', last = 0, m
  while ((m = re.exec(text))) {
    out += escH(text.slice(last, m.index))
    if (m[1]) {
      if (m[2]) out += '<span class="uv-hl-key">' + escH(m[1]) + '</span>'
      else out += '<span class="uv-hl-str">' + escH(m[1]) + '</span>'
    } else if (m[3]) out += '<span class="uv-hl-num">' + escH(m[3]) + '</span>'
    else if (m[4]) out += '<span class="uv-hl-const">' + escH(m[4]) + '</span>'
    else out += '<span class="uv-hl-punc">' + escH(m[5]) + '</span>'
    last = m.index + m[0].length
  }
  out += escH(text.slice(last))
  return out
}

const SQL_KW = /^(SELECT|FROM|WHERE|ORDER|BY|GROUP|HAVING|LIMIT|OFFSET|INSERT|INTO|VALUES|UPDATE|SET|DELETE|JOIN|LEFT|RIGHT|INNER|OUTER|FULL|CROSS|ON|AND|OR|NOT|NULL|IS|AS|IN|EXISTS|LIKE|BETWEEN|CASE|WHEN|THEN|ELSE|END|UNION|ALL|DISTINCT|CREATE|TABLE|VIEW|INDEX|PRIMARY|KEY|FOREIGN|REFERENCES|ALTER|ADD|DROP|COLUMN|DEFAULT|CONSTRAINT|TRUNCATE|REPLACE|WITH|EXPLAIN|BEGIN|COMMIT|ROLLBACK|GRANT|REVOKE|SHOW|DESC|DESCRIBE|USE|DATABASE|SCHEMA|PROCEDURE|FUNCTION|TRIGGER|EVENT|RETURNS|RETURN|DECLARE|IF|CALL|ASC|DESC|INT|INTEGER|BIGINT|VARCHAR|CHAR|TEXT|DATETIME|TIMESTAMP|DECIMAL|NUMERIC|BOOLEAN|BLOB)$/i

export function hlSQL(text) {
  const re = /(--[^\n]*|\/\*[\s\S]*?\*\/)|('(?:[^']|'')*'|"(?:[^"]|"")*")|\b(\d+(?:\.\d+)?)\b|\b([A-Za-z_][A-Za-z0-9_]*)\b/g
  let out = '', last = 0, m
  while ((m = re.exec(text))) {
    out += escH(text.slice(last, m.index))
    if (m[1]) out += '<span class="uv-hl-com">' + escH(m[1]) + '</span>'
    else if (m[2]) out += '<span class="uv-hl-str">' + escH(m[2]) + '</span>'
    else if (m[3]) out += '<span class="uv-hl-num">' + escH(m[3]) + '</span>'
    else if (m[4]) {
      const w = m[4], rest = text.slice(m.index + w.length)
      if (SQL_KW.test(w)) out += '<span class="uv-hl-kw">' + escH(w) + '</span>'
      else if (/^\s*\(/.test(rest)) out += '<span class="uv-hl-fn">' + escH(w) + '</span>'
      else out += escH(w)
    }
    last = m.index + m[0].length
  }
  out += escH(text.slice(last))
  return out
}

export function hlHEX(text) {
  return String(text || '').split('\n').map(line => {
    const bar = line.lastIndexOf('|')
    const left = bar >= 0 ? line.slice(0, bar + 1) : line
    const right = bar >= 0 ? line.slice(bar + 1) : ''
    let s = escH(left)
    s = s.replace(/^([0-9A-Fa-f]{4,16})/, '<span class="uv-hl-off">$1</span>')
    s = s.replace(/\b([0-9A-Fa-f]{2})\b/g, '<span class="uv-hl-hex">$1</span>')
    if (right) s += '<span class="uv-hl-ascii">' + escH(right) + '</span>'
    return s
  }).join('\n')
}

export function hlXML(text) {
  let s = escH(text)
  s = s.replace(/(&lt;!--[\s\S]*?--&gt;)/g, '<span class="uv-hl-com">$1</span>')
  s = s.replace(/(&lt;\/?)([A-Za-z_][\w:.-]*)/g, '$1<span class="uv-hl-tag">$2</span>')
  s = s.replace(/([A-Za-z_][\w:.-]*)(=)(&quot;[^&]*?&quot;)/g, '<span class="uv-hl-attr">$1</span>$2<span class="uv-hl-str">$3</span>')
  return s
}

export function highlight(text, mode) {
  const s = String(text === null || text === undefined ? '' : text)
  if (mode === 'JSON') return hlJSON(s)
  if (mode === 'SQL') return hlSQL(s)
  if (mode === 'HEX') return hlHEX(s)
  if (mode === 'XML') return hlXML(s)
  return escH(s)
}

export function looksJSON(s) {
  s = String(s == null ? '' : s).trim()
  if (!s || !/^[\[{]/.test(s)) return false
  try { JSON.parse(s); return true } catch (e) { return false }
}

export function detectValue(val, col, isBinary) {
  const type = String((col && (col.type || col.type_name)) || '').toUpperCase()
  if (isBinary || isBinaryColumn(col)) {
    const bytes = bytesOf(val)
    return { mode: 'HEX', text: hexDump(bytes), isBinary: true, bytes }
  }
  let raw = (val === null || val === undefined || val === '\\N')
    ? 'NULL'
    : (typeof val === 'object' ? JSON.stringify(val, null, 2) : String(val))
  const s = raw.trim()
  if (/JSON/i.test(type)) {
    if (looksJSON(raw)) { try { raw = JSON.stringify(JSON.parse(raw), null, 2) } catch (e) {} }
    return { mode: 'JSON', text: raw }
  }
  if (looksJSON(raw)) { try { return { mode: 'JSON', text: JSON.stringify(JSON.parse(raw), null, 2) } } catch (e) {} }
  if (/^\s*(SELECT|INSERT|UPDATE|DELETE|CREATE|ALTER|DROP|WITH|SHOW|DESC|DESCRIBE|EXPLAIN|PRAGMA|GRANT|REVOKE|TRUNCATE|CALL)\b/i.test(raw)) return { mode: 'SQL', text: raw }
  if (/^<[A-Za-z!?\/]/.test(s) && />/.test(s)) return { mode: 'XML', text: raw }
  return { mode: 'TEXT', text: raw }
}

export function valueText(val) {
  return (val === null || val === undefined || val === '\\N')
    ? 'NULL'
    : (typeof val === 'object' ? JSON.stringify(val) : String(val))
}

export function isSQLText(v) {
  return /^\s*(SELECT|INSERT|UPDATE|DELETE|CREATE|ALTER|DROP|WITH|SHOW|EXPLAIN)\b/i.test(String(v || ''))
}

export function lineNums(n) {
  const a = []
  for (let i = 1; i <= n; i++) a.push(i)
  return a.join('\n')
}

/* ---------- clipboard ---------- */
export function copyText(text) {
  return new Promise(resolve => {
    const fallback = () => {
      try {
        const ta = document.createElement('textarea')
        ta.value = text == null ? '' : String(text)
        ta.style.position = 'fixed'
        ta.style.left = '-9999px'
        document.body.appendChild(ta)
        ta.select()
        let ok = false
        try { ok = document.execCommand('copy') } catch (e) { ok = false }
        ta.remove()
        resolve(ok)
      } catch (e) { resolve(false) }
    }
    try {
      if (navigator.clipboard && navigator.clipboard.writeText) {
        navigator.clipboard.writeText(text == null ? '' : String(text)).then(() => resolve(true), fallback)
        return
      }
    } catch (e) {}
    fallback()
  })
}
