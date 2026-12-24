/**
 * 通用「帮助与关于 help-about」模块的纯函数与状态文案构造。
 * 版本号从页面 `.brand-ver` 读取；GitHub 返回内容全部经转义后再渲染链接。
 */
import { RELEASES_URL } from './helpAboutApi'

export function escH(v) {
  return String(v == null ? '' : v).replace(/[&<>"']/g, c => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
  }[c]))
}

export const UPDATE_INITIAL_TEXT = '点击「检查更新」访问 GitHub Releases API 检查是否有新版本。'
export const UPDATE_LOADING_TEXT = '正在向 GitHub 检查更新…'

/** 当前版本：读取页面顶部版本号（.brand-ver），与参考页 curVersion 一致 */
export function readVersion() {
  try {
    const el = document.querySelector('.brand-ver')
    const t = el ? String(el.textContent || '').trim() : ''
    if (t) return t
  } catch (e) {}
  try {
    if (typeof window !== 'undefined' && window.__uvVersion) return String(window.__uvVersion)
  } catch (e) {}
  return 'v0.3.7'
}

export function parseVer(v) {
  v = String(v || '').trim().replace(/^v/i, '')
  const m = v.match(/\d+(?:\.\d+)*/)
  if (!m) return null
  const arr = m[0].split('.').map(x => parseInt(x, 10) || 0)
  while (arr.length < 3) arr.push(0)
  return arr
}

export function cmpVer(a, b) {
  const pa = parseVer(a)
  const pb = parseVer(b)
  if (!pa || !pb) return 0
  for (let i = 0; i < Math.max(pa.length, pb.length); i++) {
    const x = pa[i] || 0
    const y = pb[i] || 0
    if (x > y) return 1
    if (x < y) return -1
  }
  return 0
}

export function formatRepoStats(repo) {
  const r = repo || {}
  return 'GitHub 统计：★ ' + (r.stargazers_count || 0) + ' Stars · Forks ' +
    (r.forks_count || 0) + ' · 最近更新 ' + String(r.pushed_at || '').slice(0, 10)
}

export const STATS_OFFLINE_TEXT = 'GitHub 统计：当前离线/无法访问，可在 GitHub 仓库查看 Star 数'

function accentLink(href, label) {
  return '<a href="' + escH(href) + '" target="_blank" rel="noopener" style="color:var(--accent)">' + label + '</a>'
}

/** GitHub Releases API 成功时的状态文案；tag 为空抛错让调用方退回 tags */
export function buildReleaseStatus(rel, cur) {
  const tag = String((rel && (rel.tag_name || rel.name)) || '').trim()
  if (!tag) throw new Error('empty release')
  const url = (rel && rel.html_url) || RELEASES_URL
  const pub = String((rel && rel.published_at) || '').slice(0, 10)
  const cmp = cmpVer(tag, cur)
  if (cmp > 0) {
    return {
      cls: 'warn',
      html: '发现新版本 <b>' + escH(tag) + '</b>（当前 ' + escH(cur) + '）' +
        (pub ? ' · 发布于 ' + pub : '') + ' · ' + accentLink(url, '查看 Release / 下载更新')
    }
  }
  return {
    cls: 'ok',
    html: '已是最新版本（当前 <b>' + escH(cur) + '</b>，GitHub 最新 Release：' + escH(tag) +
      (pub ? ' · ' + pub : '') + '） · ' + accentLink(url, 'Release 页面')
  }
}

/** releases/latest 失败（含 404）时退回 /tags?per_page=1 的状态文案 */
export function buildTagStatus(tags, cur) {
  const tag = (Array.isArray(tags) && tags[0] && tags[0].name) ? String(tags[0].name) : ''
  if (!tag) {
    return {
      cls: 'warn',
      html: 'GitHub 暂未发布 Release/Tag · ' + accentLink(RELEASES_URL, '前往 Releases 页面')
    }
  }
  const cmp = cmpVer(tag, cur)
  if (cmp > 0) {
    return {
      cls: 'warn',
      html: 'GitHub 最新标签 <b>' + escH(tag) + '</b> 可能比当前 ' + escH(cur) + ' 新 · ' +
        accentLink(RELEASES_URL, '前往 GitHub Releases 查看')
    }
  }
  return {
    cls: 'ok',
    html: '已是最新（当前 ' + escH(cur) + '，GitHub 最新标签：' + escH(tag) + '） · ' +
      accentLink(RELEASES_URL, '前往 GitHub Releases 查看')
  }
}

export function buildUpdateErrorStatus(cur, errDetail) {
  const detail = String(errDetail == null ? '' : errDetail).trim().slice(0, 240)
  const tail = detail
    ? ' · 错误详情：<span style="font-family:var(--font-mono)">' + escH(detail) + '</span>'
    : ''
  return {
    cls: 'err',
    html: '无法连接 GitHub 检查更新（当前网络未访问到 api.github.com）· 当前版本 <b>' +
      escH(cur) + '</b> · ' + accentLink(RELEASES_URL, '手动打开 GitHub Releases') + tail
  }
}
