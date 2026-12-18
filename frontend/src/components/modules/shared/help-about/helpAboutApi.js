/**
 * 通用「帮助与关于 help-about」模块的外部只读数据接口（GitHub）。
 *
 * 仅访问公开 GitHub API，不造假数据：
 *   GET https://api.github.com/repos/Antruly/uvcat
 *   GET https://api.github.com/repos/Antruly/uvcat/releases/latest
 *   GET https://api.github.com/repos/Antruly/uvcat/tags?per_page=1
 */
export const REPO = 'https://github.com/Antruly/uvcat'
export const DOCS_URL = REPO + '/blob/master/README.md'
export const DOCS_DIR = REPO + '/tree/master/docs'
export const RELEASES_URL = REPO + '/releases'
export const ISSUES_URL = REPO + '/issues'
export const API_REPO = 'https://api.github.com/repos/Antruly/uvcat'
export const API_REL = API_REPO + '/releases/latest'
export const API_TAGS = API_REPO + '/tags?per_page=1'

/** 带超时的 GitHub JSON 请求（与参考页 ghFetch 一致） */
export function ghFetch(url, ms) {
  return new Promise((resolve, reject) => {
    const ctl = (typeof AbortController !== 'undefined') ? new AbortController() : null
    let done = false
    const tm = setTimeout(() => {
      if (done) return
      done = true
      try { if (ctl) ctl.abort() } catch (e) {}
      reject(new Error('timeout'))
    }, ms || 6500)
    fetch(url, {
      headers: { Accept: 'application/vnd.github+json' },
      signal: ctl ? ctl.signal : undefined,
      cache: 'no-store'
    }).then(r => {
      if (!r.ok) throw new Error('HTTP ' + r.status)
      return r.json()
    }).then(j => {
      if (done) return
      done = true
      clearTimeout(tm)
      resolve(j)
    }).catch(e => {
      if (done) return
      done = true
      clearTimeout(tm)
      reject(e)
    })
  })
}

export function fetchGitHubRepo(ms) {
  return ghFetch(API_REPO, ms || 6000)
}

export function fetchLatestRelease(ms) {
  return ghFetch(API_REL, ms || 7000)
}

export function fetchLatestTags(ms) {
  return ghFetch(API_TAGS, ms || 6000)
}
