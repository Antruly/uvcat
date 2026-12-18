/**
 * 通用「MongoDB 命令窗口 mongosh」模块的纯函数（与参考页 md* 工具一致，无 mock）。
 *
 * 负责：
 *   - 连接串 / 提示符等展示文本（真实 host/port/user，不写死版本号与数据）
 *   - mongosh 基本 shell 对象写法 → Extended JSON（未加引号的键、单引号、
 *     ObjectId('…') / ISODate('…') / NumberLong(…) / NumberInt(…)）
 *   - 括号提取、参数切分、canonical Extended JSON 解包（$numberInt/$numberLong/
 *     $numberDouble/$oid/$date）与字节格式化
 */

export function txt(v) {
  return v == null ? '' : String(v)
}

export function hostOf(conn) {
  return (conn && conn.host) || '127.0.0.1'
}

export function portOf(conn) {
  const p = conn && conn.port
  return (p !== '' && p != null && Number(p) > 0) ? p : 27017
}

export function userOf(conn) {
  return (conn && conn.user) || ''
}

export function clientLineFor(conn, db) {
  const user = userOf(conn)
  return 'mongosh "mongodb://' + (user ? user + '@' : '') + hostOf(conn) + ':' + portOf(conn) + '/' + txt(db) + '" --quiet'
}

export function fmtSize(n) {
  n = Number(n || 0)
  if (!isFinite(n)) n = 0
  if (n < 1024) return n + ' B'
  if (n < 1024 * 1024) return (n / 1024).toFixed(1) + ' KB'
  if (n < 1024 * 1024 * 1024) return (n / 1024 / 1024).toFixed(1) + ' MB'
  return (n / 1024 / 1024 / 1024).toFixed(1) + ' GB'
}

/** 从 openIdx 处的 '(' 提取配对的括号内部文本（跳过字符串中的括号） */
export function mdExtractParen(s, openIdx) {
  let depth = 0
  let inS = null
  let esc = false
  for (let i = openIdx; i < s.length; i++) {
    const c = s[i]
    if (inS) {
      if (esc) { esc = false; continue }
      if (c === '\\') { esc = true; continue }
      if (c === inS) inS = null
      continue
    }
    if (c === '"' || c === "'") { inS = c; continue }
    if (c === '(') { depth++; continue }
    if (c === ')') {
      depth--
      if (depth === 0) return { inner: s.slice(openIdx + 1, i), end: i + 1 }
    }
  }
  throw new Error('括号未闭合')
}

/** 按顶层逗号切分参数（忽略字符串与 ()[]{} 内部的逗号） */
export function mdSplitArgs(s) {
  const out = []
  let depth = 0
  let inS = null
  let esc = false
  let cur = ''
  for (let i = 0; i < s.length; i++) {
    const c = s[i]
    if (inS) {
      cur += c
      if (esc) { esc = false; continue }
      if (c === '\\') { esc = true; continue }
      if (c === inS) inS = null
      continue
    }
    if (c === '"' || c === "'") { inS = c; cur += c; continue }
    if (c === '(' || c === '{' || c === '[') { depth++; cur += c; continue }
    if (c === ')' || c === '}' || c === ']') { depth--; cur += c; continue }
    if (c === ',' && depth === 0) { out.push(cur.trim()); cur = ''; continue }
    cur += c
  }
  if (cur.trim()) out.push(cur.trim())
  return out
}

/** 把 mongosh 常见对象写法转为可 JSON.parse 的 Extended JSON 文本 */
export function mdShellObjToJson(src) {
  let outStr = ''
  let i = 0
  let prevSig = ''
  function isIdStart(c) { return /[A-Za-z_$]/.test(c) }
  function isId(c) { return /[A-Za-z0-9_$]/.test(c) }
  while (i < src.length) {
    const c = src[i]
    if (/\s/.test(c)) { outStr += c; i++; continue }
    if (c === '"') {
      let j = i + 1
      let s = '"'
      while (j < src.length) {
        if (src[j] === '\\') { s += src[j] + (src[j + 1] || ''); j += 2; continue }
        if (src[j] === '"') { s += '"'; j++; break }
        s += src[j]; j++
      }
      outStr += s; prevSig = '"'; i = j; continue
    }
    if (c === "'") {
      let j2 = i + 1
      let buf = ''
      while (j2 < src.length) {
        if (src[j2] === '\\') {
          const nx = src[j2 + 1]
          if (nx === "'") buf += "'"
          else if (nx === 'n') buf += '\n'
          else if (nx === 't') buf += '\t'
          else buf += '\\' + (nx || '')
          j2 += 2; continue
        }
        if (src[j2] === "'") { j2++; break }
        buf += src[j2]; j2++
      }
      outStr += JSON.stringify(buf); prevSig = '"'; i = j2; continue
    }
    if (isIdStart(c)) {
      let k = i
      while (k < src.length && isId(src[k])) k++
      const word = src.slice(i, k)
      if (word === 'ObjectId' || word === 'ISODate' || word === 'NumberLong' || word === 'NumberInt') {
        const mm = src.slice(k).match(/^\s*\(\s*(['"])(.*?)\1\s*\)/)
        if (mm) {
          if (word === 'ObjectId') outStr += '{"$oid":' + JSON.stringify(mm[2]) + '}'
          else if (word === 'ISODate') outStr += '{"$date":' + JSON.stringify(mm[2]) + '}'
          else outStr += JSON.stringify(mm[2])
          prevSig = '}'; i = k + mm[0].length; continue
        }
      }
      let t2 = k
      while (t2 < src.length && /\s/.test(src[t2])) t2++
      if (src[t2] === ':' && (prevSig === '{' || prevSig === ',' || prevSig === '')) {
        outStr += JSON.stringify(word); prevSig = '"'; i = k; continue
      }
      outStr += word; prevSig = word[word.length - 1]; i = k; continue
    }
    outStr += c; prevSig = c; i++
  }
  return outStr.replace(/,\s*([}\]])/g, '$1')
}

/** 解析命令参数：优先 JSON，其次 mongosh shell 对象写法 */
export function mdParseArg(t, fb) {
  const s = (t || '').trim()
  if (!s) return fb == null ? {} : fb
  try { return JSON.parse(s) } catch (e) {}
  try {
    return JSON.parse(mdShellObjToJson(s))
  } catch (e2) {
    throw new Error('参数不是合法 JSON / Mongo shell 对象：' + s.slice(0, 120))
  }
}

/** canonical Extended JSON → 普通 JSON（与参考页 mdRelax 一致） */
export function mdRelax(x) {
  if (Array.isArray(x)) return x.map(mdRelax)
  if (x && typeof x === 'object') {
    const ks = Object.keys(x)
    if (ks.length === 1) {
      const k = ks[0]
      const v = x[k]
      if (k === '$numberInt' || k === '$numberLong') {
        const n = Number(v)
        return isNaN(n) ? v : n
      }
      if (k === '$numberDouble') {
        const d = Number(v)
        return isNaN(d) ? v : d
      }
      if (k === '$oid' || k === '$date') return v
    }
    const o = {}
    ks.forEach(key => { o[key] = mdRelax(x[key]) })
    return o
  }
  return x
}

/** 解析 find 链式调用 .limit(n).skip(n).sort({...})（顺序任意） */
export function parseFindChain(rest, startBody) {
  const body = Object.assign({}, startBody || {})
  let r = txt(rest)
  while (r.length) {
    const lm = r.match(/^\.(limit|skip)\(\s*(\d+)\s*\)/)
    if (lm) {
      if (lm[1] === 'limit') body.limit = Math.max(1, Math.min(1000, parseInt(lm[2], 10) || 20))
      else body.skip = parseInt(lm[2], 10) || 0
      r = r.slice(lm[0].length)
      continue
    }
    const sm = r.match(/^\.sort\(/)
    if (sm) {
      const ex = mdExtractParen(r, sm[0].length - 1)
      body.sort = mdParseArg(ex.inner, {})
      r = r.slice(ex.end)
      continue
    }
    throw new Error('不支持的链式调用：' + r.slice(0, 60))
  }
  return body
}
