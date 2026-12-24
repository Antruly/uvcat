/**
 * 轻量中英文国际化：
 * - 默认读取浏览器语言（navigator.languages / navigator.language，等价于 Accept-Language 的来源）；
 *   命中 zh* → 中文，其余 → English；用户切换后写入 localStorage 永久生效。
 * - 组件可直接使用 t('中文', 'English')；同时提供 DOM 文本翻译层，
 *   覆盖现有大量硬编码中文文案，切换语言时即时刷新并保留原始中文。
 */
import { ref, watch } from 'vue'

const STORAGE_KEY = 'uvcat.lang'

function normalize(l) {
  const s = String(l || '').toLowerCase()
  if (s.startsWith('zh')) return 'zh'
  if (s.startsWith('en')) return 'en'
  return ''
}

function detectLang() {
  try {
    const qp = new URLSearchParams(window.location.search).get('lang')
    const q = normalize(qp)
    if (q) return q
  } catch (e) {}
  try {
    const saved = normalize(localStorage.getItem(STORAGE_KEY))
    if (saved) return saved
  } catch (e) {}
  try {
    const langs = (navigator.languages && navigator.languages.length) ? navigator.languages : [navigator.language || '']
    for (let i = 0; i < langs.length; i++) {
      const n = normalize(langs[i])
      if (n === 'zh') return 'zh'
      if (n === 'en') return 'en'
    }
  } catch (e) {}
  // 非中英文浏览器默认英文
  return 'en'
}

export const lang = ref(detectLang())

function syncDocument() {
  if (typeof document === 'undefined') return
  const isEn = lang.value === 'en'
  document.documentElement.lang = isEn ? 'en' : 'zh-CN'
  document.documentElement.dataset.lang = lang.value
  document.title = isEn ? 'uvcat — Database Workbench' : 'uvcat — 数据库工作台'
}

export function setLang(l) {
  const v = l === 'en' ? 'en' : 'zh'
  if (lang.value === v) { syncDocument(); return }
  lang.value = v
  try { localStorage.setItem(STORAGE_KEY, v) } catch (e) {}
  syncDocument()
}

export function toggleLang() { setLang(lang.value === 'zh' ? 'en' : 'zh') }
export function getLang() { return lang.value }
export function isEn() { return lang.value === 'en' }

/* ======================= 核心词典 ======================= */
const EN = {
  '导入': 'Import',
  '导出': 'Export',
  '还原': 'Restore',
  '备份与还原': 'Backup & Restore',
  '导入任务记录': 'Import history',
  '导出任务记录': 'Export history',
  '还原任务记录': 'Restore history',
  '导入记录': 'Import history',
  '导出记录': 'Export history',
  '还原记录': 'Restore history',
  '持久任务': 'Persistent jobs',
  '刷新不丢': 'Survives refresh',
  '服务端后台任务 + 进度/暂停/停止': 'Server-side background jobs: progress / pause / stop',
  '按状态筛选': 'Filter by state',
  '连接 / 库筛选': 'Filter connection / schema',
  '该任务不支持暂停': 'This job cannot be paused',
  '暂停任务': 'Pause job',
  '未知': 'Unknown',
  '进行中': 'In progress',
  '已处理 ': 'Processed ',
  '表 ': 'Tables ',
  '行 ': 'Rows ',
  '文件': 'File',
  '时间': 'Time',
  '开始': 'Start',
  '结束': 'End',
  '完成': ' completed',
  '失败：': ' failed: ',
  '提交还原任务': 'Submit restore job',
  '提交导入任务': 'Submit import job',
  '提交导出任务': 'Submit export job',
  // 持久化任务（还原 / 导入 / 导出）
  '还原任务': 'Restore jobs',
  '导入任务': 'Import jobs',
  '导出任务': 'Export jobs',
  '还原记录': 'Restore history',
  '导入记录': 'Import history',
  '导出记录': 'Export history',
  '个进行中': ' running',
  '无进行中任务': 'No active jobs',
  '全部状态': 'All states',
  '运行中': 'Running',
  '已暂停': 'Paused',
  '已完成': 'Completed',
  '失败': 'Failed',
  '已停止': 'Stopped',
  '暂停': 'Pause',
  '继续': 'Resume',
  '停止': 'Stop',
  '下载': 'Download',
  '详情': 'Details',
  '收起': 'Hide',
  '刷新': 'Refresh',
  '刷新中…': 'Refreshing…',
  '加载更多': 'Load more',
  '清除筛选': 'Clear filters',
  '连接 / 库筛选': 'Filter connection / schema',
  '任务 ID': 'Job ID',
  '操作人': 'Operator',
  '已暂停任务': 'Job paused',
  '已继续任务': 'Job resumed',
  '已停止任务': 'Job stopped',
  '开始还原': 'Start restore',
  '开始导入': 'Start import',
  '开始导出': 'Start export',
  '提交还原任务': 'Submit restore job',
  '提交导入任务': 'Submit import job',
  '提交导出任务': 'Submit export job',
  '已提交后台任务': 'Submitted background job',
  '任务已创建': 'Job created',
  // 任务记录 / 关联文件删除
  '删除任务记录': 'Delete job record',
  '删除任务': 'Delete job',
  '已删除任务': 'Job deleted',
  '删除任务记录和结果文件': 'Delete job record and result file',
  '确认删除该任务记录？': 'Delete this job record?',
  '导出结果文件会一并删除；上传的源文件或服务器备份文件不会随任务删除，请在「已上传文件」或「最近备份」中单独删除。': 'The exported result file will also be deleted; uploaded source files and server backups are not removed with the job — delete them separately under Uploaded files or Recent backups.',
  '仅删除任务记录，不会删除服务器上的文件。': 'Only the job record is removed; files on the server are kept.',
  '运行中或已暂停的任务不能删除，请先停止任务。': 'Running or paused jobs cannot be deleted. Stop the job first.',
  '删除任务记录并删除其生成的产物文件（压缩包/备份文件）；不会删除原始源文件。': 'Delete the job record and its generated artifact files (zip/backup); the original source file is kept.',
  '该任务产物正被运行中的还原任务使用，暂不能删除。': 'This artifact is in use by a running restore job and cannot be deleted yet.',
  // 登录页
  '登录 uvcat': 'Sign in to uvcat',
  '用户名': 'Username',
  '请输入用户名': 'Enter username',
  '密码': 'Password',
  '请输入密码': 'Enter password',
  '登录': 'Sign in',
  '登录中…': 'Signing in…',
  '登录失败': 'Sign in failed',
  '用户名或密码错误': 'Invalid username or password',
  '用户名和密码不能为空': 'Username and password are required',
  '记住用户名': 'Remember username',
  '登录会话': 'Sign-in session',
  '使用 uvcat 账号登录；若忘记密码，请联系管理员在「用户角色」中重置。': 'Sign in with your uvcat account. Ask an administrator to reset your password if you forget it.',
  '登录后即可访问数据库工作台': 'Sign in to access the database workbench',
  '连接服务端失败，请检查服务是否运行': 'Unable to reach the server. Check that the service is running.',
  '重新检测': 'Retry',
  '正在检查登录状态…': 'Checking sign-in status…',
  '语言': 'Language',
  '切换语言': 'Switch language',
  '切换深浅色': 'Toggle light / dark theme',
  '亮色': 'Light',
  '暗色': 'Dark',

  // 顶栏
  '未连接': 'No connection',
  '点击选择连接': 'Click to choose a connection',
  '切换连接': 'Switch connection',
  '搜索表、列、SQL…': 'Search tables, columns, SQL…',
  '搜索表、注释、历史、片段、备份…': 'Search tables, comments, history, snippets, backups…',
  '全局搜索': 'Global search',
  '没有找到匹配内容': 'No matching results',
  '搜索中…': 'Searching…',
  '对象树': 'Objects',
  '查询历史': 'Query history',
  '代码片段': 'Code snippets',
  '备份文件': 'Backup files',
  '注释匹配': 'Comment match',
  '最多': 'Up to',
  '条': 'items',
  '匹配': 'matches',
  '数据库': 'Database',
  '连接': 'Connection',
  '内置': 'Built-in',
  '备份': 'Backup',
  '已填入历史 SQL': 'History SQL loaded',
  '已填入片段：': 'Snippet loaded: ',
  '已打开代码片段面板': 'Opened code snippets',
  '已打开备份文件所在面板：': 'Opened backup panel for: ',
  // 上传文件（先上传到服务器，再选择还原）
  '上传备份/SQL 文件': 'Upload backup / SQL file',
  '上传中…': 'Uploading…',
  '正在上传 ': 'Uploading ',
  '已上传文件': 'Uploaded files',
  '上传后在此选择还原': 'Choose a file here to restore',
  '上传后选择文件还原': 'choose a file to restore',
  '个文件': ' files',
  '已上传': 'Uploaded',
  '还原中': 'Restoring',
  '上传时间': 'Uploaded at',
  '请先上传备份文件到服务器，再选择还原': 'Upload a backup file to the server first, then choose it to restore',
  '上传只保存，不会自动开始还原': 'Uploading only saves the file and does not start a restore',
  '还原已上传文件': 'Restore uploaded file',
  '删除已上传文件': 'Delete uploaded file',
  '服务器端已上传文件': 'server-side uploaded file',
  '服务器将直接读取已上传文件执行持久化还原任务（后台执行，可暂停/停止，刷新不丢）。': 'The server reads the uploaded file directly and runs a persistent restore job in the background (pausable/stoppable, survives refresh).',
  '覆盖已存在对象': 'Overwrite existing objects',
  '仅校验不写入（dry-run）': 'Validate only (dry-run)',
  '提交中…': 'Submitting…',
  '删除中…': 'Deleting…',
  '已上传到服务器：': 'Uploaded to server: ',
  '已删除上传文件：': 'Deleted uploaded file: ',
  '按文件名筛选…': 'Filter by filename…',
  '没有匹配该筛选条件的备份文件': 'No backup file matches this filter',
  '按文件名筛选备份': 'Filter backups by filename',
  '连接不可用': 'Connection unavailable',
  '请先打开一个数据库连接': 'Open a database connection first',
  '搜索分类': 'Search category',
  '全部': 'All',
  '搜索': 'Search',
  '工作台': 'Workspace',
  '主工作台': 'Main workspace',
  '服务端托管': 'Server-hosted',
  '新建查询': 'New query',
  '连接标签': 'Connections',
  '对象': 'Objects',
  '功能': 'Features',
  '历史': 'History',
  '预览': 'Preview',
  '帮助与关于': 'Help & About',
  '我的账号': 'My account',
  '我的账号（个人信息 / 我的访问 Key）': 'My account (profile / access keys)',
  '新建连接…': 'New connection…',
  '导出连接配置': 'Export connections',
  '导入连接配置…': 'Import connections…',
  '工作台 · 最多 5 个 · 服务端托管 · 每个工作台 = 独立工作进程': 'Workspaces · up to 5 · server-hosted · each workspace = an isolated worker process',
  '工作台 · 最多 {{ WS_MAX }} 个 · 服务端托管 · 每个工作台 = 独立工作进程': 'Workspaces · up to {{ WS_MAX }} · server-hosted · each workspace = an isolated worker process',
  '新建工作台…': 'New workspace…',
  '已达上限（5/5）': 'Limit reached (5/5)',
  '新建工作台': 'New workspace',
  '名称': 'Name',
  '分组': 'Group',
  '初始连接实例': 'Initial connection',
  '默认': 'Default',
  '开发': 'Development',
  '测试': 'Testing',
  '生产': 'Production',
  '创建并切换': 'Create & switch',
  '取消': 'Cancel',
  '关闭': 'Close',
  '保存': 'Save',
  '确认': 'Confirm',
  '确定': 'OK',
  '全部': 'All',
  '刷新': 'Refresh',
  '刷新中…': 'Refreshing…',
  '加载中…': 'Loading…',
  '读取中…': 'Loading…',
  '请求中…': 'Requesting…',
  '保存中…': 'Saving…',
  '提交中…': 'Submitting…',
  '执行中…': 'Running…',
  '查询中…': 'Querying…',
  '创建中…': 'Creating…',
  '删除中…': 'Deleting…',
  '生成中…': 'Generating…',
  '应用中…': 'Applying…',
  '预览中…': 'Previewing…',
  '刷新中…': 'Refreshing…',
  '退出中…': 'Signing out…',
  '加载失败': 'Load failed',
  '读取失败': 'Read failed',
  '请求失败': 'Request failed',
  '操作失败': 'Operation failed',
  '执行失败': 'Execution failed',
  '执行成功': 'Execution succeeded',
  '保存失败': 'Save failed',
  '删除失败': 'Delete failed',
  '更新失败': 'Update failed',
  '创建失败': 'Create failed',
  '复制失败': 'Copy failed',
  '复制成功': 'Copied',
  '已复制': 'Copied',
  '已复制到剪贴板': 'Copied to clipboard',
  '未知错误': 'Unknown error',
  '连接不存在': 'Connection does not exist',
  '未选择连接': 'No connection selected',
  '请选择连接': 'Please choose a connection',
  '请先打开一个数据库连接': 'Open a database connection first',
  '没有可用的数据库连接': 'No database connection available',
  '连接尚未打开': 'Connection is not open',
  '全部已连接': 'All connected',
  '已连接': 'Connected',
  '已断开': 'Disconnected',
  '成功': 'Success',
  '失败': 'Failed',
  '是': 'Yes',
  '否': 'No',
  '启用': 'Enabled',
  '禁用': 'Disabled',
  '停用': 'Disabled',
  '只读': 'Read-only',
  '可编辑': 'Editable',
  '内置': 'Built-in',
  '通用': 'General',
  '高级': 'Advanced',
  '可选': 'Optional',
  '名称': 'Name',
  '类型': 'Type',
  '状态': 'Status',
  '操作': 'Actions',
  '结果': 'Result',
  '时间': 'Time',
  '耗时': 'Elapsed',
  '来源': 'Source',
  '说明': 'Description',
  '详情': 'Details',
  '定义': 'Definition',
  '值': 'Value',
  '大小': 'Size',
  '字节': 'bytes',
  '行': 'Rows',
  '列': 'Columns',
  '表': 'Tables',
  '视图': 'Views',
  '收起视图到右侧': 'Collapse views to the right',
  '收起视图': 'Collapse views',
  '收起对象栏': 'Collapse objects dock',
  '收起视图栏': 'Collapse views dock',
  '展开面板按钮组': 'Expand panel buttons',
  '收起面板按钮组': 'Collapse panel buttons',
  '展开面板按钮组（连接标签 / 对象 / 功能 / 历史 / 预览）': 'Expand panel buttons (Connection tabs / Objects / Modules / History / Preview)',
  '收起面板按钮组（连接标签 / 对象 / 功能 / 历史 / 预览）': 'Collapse panel buttons (Connection tabs / Objects / Modules / History / Preview)',
  '服务端已重启': 'Server restarted',
  '检测到服务端已重启，上次未保存的窗口和对象树连接已全部停止关闭。是否重新连接并恢复？': 'The server has restarted. Previously open windows and object tree connections were stopped and closed. Reconnect and restore them?',
  '点是：重新连接并恢复所有工作台标签页与对象树连接；点否：全部关闭，不再恢复。': 'Yes: reconnect and restore all workspace tabs and object tree connections. No: close everything and do not restore.',
  '否，全部关闭': 'No, close all',
  '是，重新连接恢复': 'Yes, reconnect and restore',
  '已重新连接并恢复上次未保存的窗口与对象树连接': 'Reconnected and restored previous windows and object tree connections',
  '已关闭上次的窗口与连接，未恢复': 'Closed previous windows and connections without restoring',
  '展开对象栏（向右展开）': 'Expand objects dock (to the right)',
  '展开视图': 'Expand views',
  '展开视图（向左展开）': 'Expand views (to the left)',
  '触发器': 'Triggers',
  '事件': 'Events',
  '存储过程': 'Procedures',
  '例程': 'Routines',
  '集合': 'Collections',
  '键': 'Keys',
  '数据库': 'Databases',
  '系统数据库': 'System Databases',
  '数据库对象': 'Database objects',
  '字段': 'Columns',
  '索引': 'Indexes',
  '注释': 'Comment',
  '列名': 'Column',
  '列数': 'Columns',
  '主键': 'Primary key',
  '引擎': 'Engine',
  '对象类型': 'Object type',
  '所属连接': 'Connection',
  '对象数': 'Objects',
  '字符集': 'Charset',
  '连接名': 'Connection name',
  '主机': 'Host',
  '端口': 'Port',
  '用户名': 'Username',
  '密码': 'Password',
  '已保存': 'Saved',
  '未保存': 'Not saved',
  '基本信息': 'Basic info',
  '查询历史': 'Query history',
  '查询': 'Query',
  '解释': 'Explain',
  '查找替换': 'Find & Replace',
  '片段库': 'Snippets',
  '保存为片段': 'Save as snippet',
  '等待运行': 'Ready to run',
  '事务：自动提交': 'Transaction: auto-commit',
  '自动提交': 'Auto-commit',
  '片 段': 'Snippets',
  '对象预览': 'Object preview',
  '代码片段': 'Snippets',
  '功能菜单': 'Feature menu',
  '数据库功能': 'Database features',
  '系统功能': 'System features',
  '系统': 'System',

  // 功能模块
  '结构对比': 'Schema Compare',
  '数据同步': 'Data Sync',
  '数据传输': 'Data Transfer',
  '数据同步传输': 'Data Sync & Transfer',
  '备份与还原': 'Backup & Restore',
  '导入向导': 'Import Wizard',
  '导出': 'Export',
  '任务调度': 'Scheduler',
  '服务器监控': 'Server Monitor',
  '安全与审计': 'Security & Audit',
  '数据字典': 'Data Dictionary',
  '查询构建器': 'Query Builder',
  '数据脱敏': 'Data Masking',
  '数据生成': 'Data Generator',
  '数据剖析': 'Data Profiling',
  '数据模型': 'Data Models',
  '数据库用户': 'Database Users',
  '用户角色': 'Users & Roles',
  '表空间': 'Tablespaces',
  '终端命令窗口': 'Terminal',
  'SQL 命令窗口': 'SQL Console',
  'Redis 命令窗口': 'Redis Console',
  'MongoDB 命令窗口': 'MongoDB Console',
  '导出 SQL 文件': 'Export SQL File',
  'Redis 工作台': 'Redis Workbench',
  'MongoDB 工作台': 'MongoDB Workbench',
  '数据库功能 · ': 'Database features · ',
  '系统功能（': 'System features (',
  '先选择一个数据库连接': 'Choose a database connection first',

  // 连接弹窗
  '新建连接': 'New connection',
  '编辑连接': 'Edit connection',
  '连接名称': 'Connection name',
  '数据库类型': 'Database type',
  '密码（可选）': 'Password (optional)',
  '测试连接': 'Test connection',
  '保存连接': 'Save connection',
  '关闭连接标签': 'Close connection tab',
  '复制连接': 'Duplicate connection',
  '删除连接': 'Delete connection',
  '编辑连接…': 'Edit connection…',
  '已切换连接：': 'Switched connection: ',
  '当前连接：': 'Current connection: ',
  '需要认证令牌（Authorization: Bearer ***': 'Authentication required (Authorization: Bearer ***',

  // 对象树 / 右键菜单
  '新建表…': 'New table…',
  '新建视图…': 'New view…',
  '新建存储过程…': 'New procedure…',
  '新建触发器…': 'New trigger…',
  '新建事件…': 'New event…',
  '新建数据库…': 'New database…',
  '新建 Schema…': 'New schema…',
  '新建序列…': 'New sequence…',
  '新建集合…': 'New collection…',
  '打开': 'Open',
  '打开表（前 1000 行）': 'Open table (first 1000 rows)',
  '打开视图': 'Open view',
  '编辑表（解锁编辑）': 'Edit table (unlock editing)',
  '编辑集合（解锁编辑）': 'Edit collection (unlock editing)',
  '在查询页打开': 'Open in query editor',
  '设计表…': 'Design table…',
  '设计视图…': 'Design view…',
  '设计（ALTER）…': 'Design (ALTER)…',
  '查看 DDL': 'View DDL',
  '查看定义 DDL': 'View definition DDL',
  '查看定义': 'View definition',
  '查看 ER 关系图': 'View ER diagram',
  '导出 CSV…': 'Export CSV…',
  '导出 SQL 文件…': 'Export SQL file…',
  '导入数据到表…': 'Import data into table…',
  '备份表…': 'Backup table…',
  '重命名…': 'Rename…',
  '清空表 TRUNCATE': 'Truncate table',
  '删除表 DROP': 'Drop table',
  '删除集合 DROP': 'Drop collection',
  '删除视图 DROP': 'Drop view',
  '删除 DROP': 'Drop',
  '删除数据库…': 'Drop database…',
  '复制表（结构 + 数据）': 'Duplicate table (structure + data)',
  '复制表名': 'Copy table name',
  '复制集合名': 'Copy collection name',
  '在此库新建查询': 'New query in this database',
  '打开 SQL 命令窗口（': 'Open SQL console (',
  '打开 SQL 命令窗口': 'Open SQL console',
  '打开键浏览器': 'Open key browser',
  '清空当前库 FLUSHDB': 'Flush current database (FLUSHDB)',
  '备份此库…': 'Backup database…',
  '备份/还原 此库…': 'Backup / restore database…',
  '从备份还原…': 'Restore from backup…',
  '导出 SQL（结构+数据）…': 'Export SQL (structure + data)…',
  '导入向导…': 'Import wizard…',
  '数据字典…': 'Data dictionary…',
  '结构对比…': 'Schema compare…',
  '备份数据库…': 'Backup database…',
  '备份/还原 数据库…': 'Backup / restore databases…',
  '打开集合工作台': 'Open collection workbench',
  '打开 MongoDB 命令窗口': 'Open MongoDB console',
  '打开 SQL 命令窗口：': 'Open SQL console: ',
  '关闭系统标签内的全部页面': 'Close all pages in the system tab',
  '关闭连接标签内的全部页面': 'Close all pages in this connection',
  '已关闭全部系统标签': 'Closed all system tabs',
  '已打开并定位：': 'Opened and located: ',
  '没有匹配的对象': 'No matching objects',
  '没有匹配的对象（仅搜索当前工作台已打开的连接）': 'No matching objects (searches connections opened in the current workspace only)',
  '加载更多': 'Load more',
  '显示更多…': 'Show more…',
  '系统全部标签': 'All system tabs',
  '数据库标签': 'Database tabs',

  // 通用确认/弹窗
  '确认删除？': 'Confirm delete?',
  '确认执行？': 'Confirm execution?',
  '确认执行': 'Confirm',
  '确认删除': 'Confirm delete',
  '确认修改': 'Confirm changes',
  '我已确认要对以上对象执行「': 'I confirm I want to run "',
  '」，并了解其影响': '" on the above target and understand the impact',
  '该操作属于敏感数据库操作，执行后可能无法撤销，请确认后继续。': 'This is a sensitive database operation and may not be reversible. Please confirm before continuing.',
  '新建表': 'New table',
  '设计表': 'Design table',
  '编辑文档': 'Edit document',
  '预览 SQL': 'Preview SQL',
  '复制 SQL': 'Copy SQL',
  '复制': 'Copy',
  '复制日志': 'Copy logs',
  '导出 CSV': 'Export CSV',
  '导出 JSON': 'Export JSON',

  // 查询/表/设计
  '执行': 'Run',
  '运行': 'Run',
  '停止': 'Stop',
  '清除': 'Clear',
  '格式化': 'Format',
  '执行计划': 'Explain',
  '保存片段': 'Save snippet',
  '片段': 'Snippets',
  '编辑已锁定：请先解锁编辑': 'Editing is locked: unlock editing first',
  '提交更改': 'Commit changes',
  '回滚': 'Rollback',
  '新增行': 'Add row',
  '删除所选': 'Delete selected',
  '全选': 'Select all',
  '取消全选': 'Unselect all',
  '筛选': 'Filter',
  '添加条件': 'Add condition',
  '应用筛选': 'Apply filter',
  '重置': 'Reset',
  '重置筛选': 'Reset filter',
  '表单视图': 'Form view',
  '表格视图': 'Table view',
  '页面视图': 'Page view',
  '扩展框': 'Extended box',
  '公式栏': 'Formula bar',
  '添加字段': 'Add column',
  '字段名': 'Column name',
  '字段类型': 'Column type',
  '长度': 'Length',
  '小数位': 'Decimals',
  '可空': 'Nullable',
  '非空': 'Not null',
  '默认值': 'Default',
  '自增': 'Auto increment',
  '主键列': 'Primary key',
  '建表 SQL 预览': 'CREATE TABLE SQL preview',
  'SQL 预览': 'SQL preview',
  '应用更改': 'Apply changes',
  '创建表': 'Create table',
  '复制 SQL': 'Copy SQL',
  '取消': 'Cancel',
  '保存修改': 'Save changes',
  '创建时间': 'Created at',
  '更新时间': 'Updated at',
  '索引方法': 'Index method',
  '外键': 'Foreign key',
  '约束': 'Constraint',
  '表选项': 'Table options',
  '表名': 'Table name',
  '输入表名': 'Enter table name',
  '例如 new_table': 'e.g. new_table',
  '创建表（': 'Create table (',
  '复制 SQL 失败': 'Copy SQL failed',
  'SQL 为空': 'SQL is empty',
  '请先输入 SQL': 'Enter SQL first',
  '执行成功：': 'Executed: ',
  '影响行数': 'Affected rows',
  '返回行数': 'Rows',
  '总行数': 'Total rows',
  '分页': 'Pagination',
  '上一页': 'Previous',
  '点击展开 ·': 'Click to expand ·',
  '下一页': 'Next',
  '第': 'Page',
  '页': '',

  // 账号 / API Keys / 权限
  '账号信息': 'Account info',
  '当前登录': 'Signed in as',
  '角色': 'Role',
  '认证状态': 'Auth status',
  '已认证': 'Authenticated',
  '未认证': 'Not authenticated',
  '开启认证': 'Auth enabled',
  '原始权限': 'Raw permissions',
  '当前生效': 'Effective permissions',
  '真实后端身份': 'Backend identity',
  '我的权限': 'My permissions',
  '修改口令': 'Change password',
  '当前口令': 'Current password',
  '新口令': 'New password',
  '确认新口令': 'Confirm new password',
  '更新口令': 'Update password',
  '退出登录': 'Sign out',
  '已退出登录，本地会话状态已清除': 'Signed out. Local session cleared.',
  '退出登录失败': 'Sign out failed',
  '我的访问 Key': 'My access keys',
  '新建访问 Key': 'New access key',
  '访问 Key': 'Access key',
  '只读（data:real）': 'Read-only (data:real)',
  '读写（data:real + data:edit）': 'Read/write (data:real + data:edit)',
  '读写 + DDL（data:real + data:edit + ddl:create/alter/drop）': 'Read/write + DDL (data:real + data:edit + ddl:create/alter/drop)',
  '维护（data:real + ddl:maintenance）': 'Maintenance (data:real + ddl:maintenance)',
  '30 天': '30 days',
  '90 天': '90 days',
  '永不过期': 'Never expires',
  '已过期': 'Expired',
  '未设置': 'Not set',
  '已设置': 'Set',
  '用户管理': 'User management',
  '角色权限管理': 'Role management',
  '本地 RBAC': 'Local RBAC',
  '启用登录认证': 'Enable sign-in authentication',
  '开启后访问工作台需要账号密码登录': 'When enabled, signing in with username and password is required',
  '启用认证前请先创建至少一个启用的 admin 用户': 'Create at least one enabled admin user before enabling authentication',
  '认证已启用，请使用已创建的账号重新登录': 'Authentication enabled. Sign in again with your account.',
  '认证已关闭，当前为本地免认证模式': 'Authentication disabled; using local no-auth mode',
  '或': 'or',
  '本地 local 登录（超级管理员）': 'Local admin sign-in',
  '正在本地登录…': 'Signing in locally…',
  '仅本机回环地址可用；以 local / admin 身份直接进入工作台。': 'Available from loopback only; signs in as local / admin.',
  '本地 local 直接登录已关闭，请使用账号密码登录。': 'Local direct sign-in is disabled. Use your username and password.',
  '本地 local 直接登录已关闭，请使用账号密码登录': 'Local direct sign-in is disabled. Use your username and password.',
  '已通过本地 local 直接登录': 'Signed in as local admin',
  '本地直接登录失败': 'Local sign-in failed',
  '允许本地 local 直接登录': 'Allow local direct sign-in',
  '保存本地 local 登录设置失败': 'Failed to save local direct sign-in setting',
  '已开启本地 local 直接登录': 'Local direct sign-in enabled',
  '已关闭本地 local 直接登录，请使用账号密码登录': 'Local direct sign-in disabled. Use your username and password.',
  '认证开关已启用（登录页始终生效）': 'Authentication switch enabled (sign-in page always applies)',
  '认证开关已关闭（兼容开关；登录页仍始终需要登录）': 'Authentication switch disabled (compatibility switch; sign-in page still always applies)',
  '登录页始终生效（未登录不能进入工作台）。关闭「允许本地 local 直接登录」后，本机也只能使用账号密码登录；关闭前必须保留至少一个启用且具有管理权限（如 admin / security:manage）的用户，否则后端会拒绝并保持原配置。': 'The sign-in page always applies (the workbench cannot be entered without signing in). Once "Allow local direct sign-in" is disabled, local requests must also use username and password. Before disabling it, keep at least one enabled user with management privileges (e.g. admin / security:manage), otherwise the backend rejects the change and keeps the previous configuration.',
  '还没有用户；在下方新建用户（当前服务未启用登录，启用后即可登录）。': 'No users yet. Create one below (sign-in is currently disabled; users can sign in after enabling it).',
  '还没有用户；在下方新建用户。': 'No users yet. Create one below.',
  '新建用户': 'New user',
  '新建角色': 'New role',
  '修改我的口令': 'Change my password',
  '登出（/api/auth/logout）': 'Sign out (/api/auth/logout)',
  '用户角色模块': 'Users & Roles module',
  '权限不足': 'Permission denied',
  '无权限': 'No permission',

  // 操作符 / 数据
  '包含': 'Contains',
  '不包含': 'Does not contain',
  '从开始包含': 'Starts with',
  '从结束包含': 'Ends with',
  '从开始不包含': 'Does not start with',
  '从结束不包含': 'Does not end with',
  '等于': 'Equals',
  '不等于': 'Not equal',
  '小于': 'Less than',
  '大于': 'Greater than',
  '小于等于': 'Less than or equal',
  '大于等于': 'Greater than or equal',
  '在列表': 'In list',
  '不在列表': 'Not in list',
  '介于': 'Between',
  '不介于': 'Not between',
  '是 NULL': 'Is NULL',
  '不是 NULL': 'Is not NULL',
  '是空': 'Is empty',
  '不是空': 'Is not empty',
  '包含（LIKE）': 'Contains (LIKE)',
  '不包含（NOT LIKE）': 'Does not contain (NOT LIKE)',

  // 其他常见
  '暂无数据': 'No data',
  '暂无记录': 'No records',
  '没有数据': 'No data',
  '未找到': 'Not found',
  '不存在': 'Not found',
  '已停止': 'Stopped',
  '已过期': 'Expired',
  '已重置': 'Reset',
  '已删除': 'Deleted',
  '已导出': 'Exported',
  '处理中…': 'Processing…',
  '导出失败：': 'Export failed: ',
  '导入失败：': 'Import failed: ',
  '删除失败：': 'Delete failed: ',
  '保存失败：': 'Save failed: ',
  '创建失败：': 'Create failed: ',
  '提交失败：': 'Submit failed: ',
  '加载失败：': 'Load failed: ',
  '读取失败：': 'Read failed: ',
  '请求失败：': 'Request failed: ',
  '操作失败：': 'Operation failed: ',
  '应用失败：': 'Apply failed: ',
  '查询失败': 'Query failed',
  '预览失败': 'Preview failed',
  '应用失败': 'Apply failed',
  '读取表列表失败': 'Failed to read tables',
  '读取数据库列表失败': 'Failed to read databases',
  '读取库列表失败': 'Failed to read databases',
  '读取字段列表失败': 'Failed to read columns',
  '读取索引失败': 'Failed to read indexes',
  '读取表定义失败': 'Failed to read table definition',
  '读取对象定义失败': 'Failed to read object definition',
  '执行 SQL 失败': 'SQL execution failed',
  '服务端返回非 JSON（HTTP ': 'Server returned non-JSON (HTTP ',
  '条': 'items',
  '个': 'items',
  '共': 'Total',
  '已选': 'Selected',
  '字节）': ' bytes)',
  '字符）': ' chars)',
  '（无）': '(none)',
  '（无表）': '(no tables)',
  '（无数据库）': '(no database)',
  '（无连接）': '(no connection)',
  '（无库/模式）': '(no database/schema)',
  '（加载失败）': '(load failed)',
  '（应用更改后生效）': '(takes effect after applying)',
  '（空）': '(empty)',
  '（已截断）': '(truncated)',
  '（只读）': '(read-only)',
  '（必填）': '(required)',
  '（可选）': '(optional)',
  '按 SQL Server 方言': 'SQL Server dialect',
  '按 MySQL 方言': 'MySQL dialect',
  '按 PostgreSQL 方言': 'PostgreSQL dialect',
  '按 Oracle 方言': 'Oracle dialect',
  '按 SQLite 方言': 'SQLite dialect',
  '按引擎方言': 'by engine dialect',
  '用户': 'Users',
  '角色与权限': 'Roles & Permissions',
  '账号列表': 'Accounts',
  '改口令': 'Change password',
  '初始口令': 'Initial password',
  '创建用户': 'Create user',
  '未启用': 'Disabled',
  '分配角色后即可登录': 'Assign a role to enable sign-in',
  '分配 Role 后即可登录': 'Assign a role to enable sign-in',
  '个用户': 'users',
  '角色': 'Role',
  '权限': 'Permissions',
  '删除用户': 'Delete user',
  '编辑用户': 'Edit user',
  '重置口令': 'Reset password',
  '新口令（留空不改）': 'New password (leave blank to keep)',
  '不修改': 'Unchanged',
  '内置角色': 'Built-in role',
  '自定义权限': 'Custom permissions',
  '继承角色权限': 'Inherit role permissions',
  '超级管理员': 'Super administrator',
  '真实数据': 'Real data',
  '脱敏只读': 'Masked read-only',
  '保存角色': 'Save role',
  '删除角色': 'Delete role',
  '权限项': 'Permissions',
  '写入服务端 RBAC 存储（security store），不再仅保存在浏览器 localStorage；创建后该用户可凭用户名 + 口令登录（需在服务端启用登录认证）。': 'Stored in the server-side RBAC store instead of browser localStorage. Once created, the user can sign in with the username and password (after sign-in authentication is enabled on the server).',
  '当前登录：': 'Signed in as: ',
  '刷新': 'Refresh',
  '新密码': 'New password',
  '确认密码': 'Confirm password',
  '请输入密码（至少 6 位）': 'Enter a password (at least 6 characters)',
  '请输入新口令': 'Enter a new password',
  '口令已更新': 'Password updated',
  '已创建用户：': 'User created: ',
  '已删除用户：': 'User deleted: ',
  '已保存角色：': 'Role saved: ',
  '已删除角色：': 'Role deleted: ',
  '只读': 'Read-only',
  '读写': 'Read/write',
  '无权限访问该功能': 'You do not have permission to access this feature',
  'BI 图表': 'BI Charts',
  '预览': 'Preview',
  '在对象树里点击表、视图、存储过程、触发器、事件或数据库，或打开表 / 视图标签页后，这里实时显示它的详情：注释、行数、创建/更新时间、列结构、索引、定义 SQL 等。': 'Click a table, view, procedure, trigger, event or database in the object tree, or open a table / view tab, to see its details here: comment, row count, created/updated time, columns, indexes, definition SQL and more.',
  // 资源清理（存储清理中心）
  '资源清理': 'Storage cleaner',
  '资源清理（数据目录文件管理 / 清理）': 'Storage cleaner (data directory files & cleanup)',
  '数据目录全部文件（备份 / 上传 / 导出 / 任务记录 / 日志 / 缓存 / 配置数据），支持查询、筛选、删除与按类别或保留天数清理。': 'Browse, filter, delete and clean up all files in the data directory (backups, uploads, exports, job records, logs, cache and config data).',
  '数据目录': 'Data directory',
  '磁盘容量': 'Disk capacity',
  '已用': 'Used',
  '可用': 'Free',
  '文件总数': 'Total files',
  '总占用': 'Total size',
  '全部类别': 'All categories',
  '备份': 'Backup',
  '上传': 'Upload',
  '导出': 'Export',
  '任务': 'Jobs',
  '日志': 'Logs',
  '缓存': 'Cache',
  '数据': 'Data',
  '搜索文件名 / 相对路径': 'Search file name / relative path',
  '排序': 'Sort',
  '按路径': 'By path',
  '按大小（大→小）': 'By size (largest first)',
  '按大小（小→大）': 'By size (smallest first)',
  '按时间（新→旧）': 'By modified time (newest first)',
  '按时间（旧→新）': 'By modified time (oldest first)',
  '保留天数': 'Age filter',
  '全部时间': 'Any time',
  '天内': 'days or older',
  '最小大小 (B)': 'Min size (B)',
  '最大大小 (B)': 'Max size (B)',
  '刷新列表': 'Refresh',
  '全选当前页': 'Select page',
  '反选当前页': 'Invert page',
  '清空选择': 'Clear selection',
  '已选': 'Selected',
  '删除所选': 'Delete selected',
  '清理当前类别': 'Clean up category',
  '天前文件': 'days-old files',
  '删除': 'Delete',
  '占用中': 'In use',
  '可删除': 'Removable',
  '相对路径': 'Relative path',
  '大小': 'Size',
  '修改时间': 'Modified',
  '状态': 'Status',
  '操作': 'Actions',
  '上一页': 'Previous',
  '下一页': 'Next',
  '没有匹配的文件': 'No matching files',
  '调整搜索关键词、类别或保留天数后重试。': 'Try changing the search keyword, category or age filter.',
  '无权限访问资源清理': 'No permission to access Storage cleaner',
  '当前身份缺少 资源清理（system.storage）权限，请在「用户角色」中为角色或用户授予该权限。': 'This identity lacks the Storage cleaner (system.storage) permission. Grant it to the role or user in User Roles.',
  '确认删除': 'Confirm delete',
  '取消': 'Cancel',
  '正在计算将删除的文件…': 'Calculating files to delete…',
  '将删除': 'Will delete',
  '释放空间': 'Space to free',
  '不可恢复警告：文件删除后无法恢复！': 'Irreversible warning: deleted files cannot be recovered!',
  '以下文件/条目无法删除': 'The following entries cannot be deleted',
  '确认删除所选文件？': 'Delete selected files?',
  '确认清理当前类别？': 'Clean up the selected category?',
  '确认清理过期文件？': 'Clean up old files?',
  '删除结果': 'Deletion result',
  '已删除': 'Deleted',
  '失败': 'Failed',
  '释放': 'Freed',
  '文件已删除': 'File deleted',
  '已删除文件': 'Files deleted',
  '操作失败': 'Operation failed',
  '删除失败': 'Delete failed',
  '正在删除…': 'Deleting…',
  '正在加载…': 'Loading…',
  '请先选择类别': 'Select a category first',
  '请先勾选要删除的文件': 'Select files to delete first',
  '天前文件数量必须是非负整数': 'Days must be a non-negative integer',
  '刷新页面后数据来自服务端真实文件': 'Data comes from real server-side files after reload',
  '清理中心': 'Cleanup center',
  '清理': 'Clean up',
  '释放空间': 'Space freed',
  '文件仍在被任务使用，无法删除': 'File is in use by a task and cannot be deleted',
  '服务设置': 'Server Settings',
  '目标连接': 'Target connection',
  '目标库 / 模式': 'Target schema / database',
  '通过 POST /api/jobs/start 提交：kind=restore、subtype=sql、upload_id': 'Submitted via POST /api/jobs/start: kind=restore, subtype=sql, upload_id',
  'UVBAK 归档': 'UVBAK archive',
  '目录备份': 'Directory backup',
  'SQL 脚本': 'SQL script',
  '结果导出': 'Result export',
  '表 SQL 导出': 'Table SQL export',
  '库 SQL 导出': 'Database SQL export',
  '原生工具': 'Native tool',
  'UVBAK + 原生': 'UVBAK + Native',
  'SQL 导出': 'SQL export',
  '压缩 ZIP': 'ZIP archive',
  '备份任务': 'Backup jobs',
  '任务已取消：': 'Job cancelled: ',
  '任务失败：': 'Job failed: ',
  '压缩完成：': 'Compression finished: ',
  '备份完成：': 'Backup finished: ',
  '备份任务已创建：': 'Backup job created: ',
  'SQL 导出任务已创建：': 'SQL export job created: ',
  '已开始压缩：': 'Compression started: ',
  '压缩失败：': 'Compression failed: ',
  '已开始下载：': 'Download started: ',
  '请选择连接并填写目标库': 'Choose a connection and enter the target database',
  '没有可用的 SQL 连接': 'No SQL connection available',
  '已提交还原任务：': 'Restore job submitted: ',
  '还原失败：': 'Restore failed: ',
  '上传失败：': 'Upload failed: ',
  '已删除备份：': 'Backup deleted: ',
  '读取已上传文件失败：': 'Failed to load uploaded files: ',
  '读取备份任务失败：': 'Failed to load backup jobs: ',
  '没有可压缩的文件': 'No file to compress',
  '启动压缩任务失败': 'Failed to start compression job',
  '启动备份任务失败': 'Failed to start backup job',
  '备份失败：': 'Backup failed: ',
  'SQL 导出任务启动失败': 'Failed to start SQL export job',
  '目录型备份请使用还原，不支持单文件下载': 'Directory backups must be restored; single-file download is not supported',
  '已恢复默认工具路径': 'Restored default tool paths',
  '校验通过：': 'Validation passed: ',
  '还原完成：': 'Restore completed: ',
  '正在压缩中': 'Compressing',
  '准备中': 'Preparing',
  '正在备份': 'Backing up',
  '已取消': 'Cancelled',
  '任务完成': 'Job completed',
  '还原完成': 'Restore completed',
  '导入完成': 'Import completed',
  '正在还原': 'Restoring',
  '正在导入': 'Importing',
  '正在读取 UVBAK 归档': 'Reading UVBAK archive',
  '正在查询导出数据': 'Querying data for export',
  '正在生成 XLSX': 'Generating XLSX',
  '正在准备原生备份工具': 'Preparing native backup tool',
  '任务已创建，等待工作线程': 'Job created; waiting for worker thread',
  '导出已取消，已清理未完成的输出文件': 'Export cancelled; incomplete output files cleaned up',
  '还原已取消，目标库可能留下部分已还原对象': 'Restore cancelled; partially restored objects may remain in the target database',
  '准备语句失败：': 'Prepare statement failed: ',
  'SQLite 准备语句失败：': 'SQLite prepare statement failed: ',
  '确认停止任务 ': 'Stop job ',
  '读取任务失败：': 'Failed to load jobs: ',
  '任务操作失败': 'Job operation failed',
  '确认停止任务': 'Stop job',

}

/* 动态句子正则（先匹配再走词典） */
const PATTERNS = [
  [/^任务完成$/, 'Job completed'],
  [/^SQLite 准备语句失败：([\s\S]+)$/, 'SQLite prepare statement failed: $1'],
  [/^准备语句失败：([\s\S]+)$/, 'Prepare statement failed: $1'],
  [/^正在导出表 (.+)$/, 'Exporting table $1'],
  [/^已导出表 (.+)$/, 'Exported table $1'],
  [/^正在还原表 (.+)$/, 'Restoring table $1'],
  [/^正在写入 (.+?) \((\d+) 行\)$/, 'Writing $1 ($2 rows)'],
  [/^正在压缩 (.+)$/, 'Compressing $1'],
  [/^准备压缩 (.+)$/, 'Preparing to compress $1'],
  [/^缺少工具 (.+?)（(.+?) 不可Run；Default目录 (.+?)）$/, 'Missing tool $1 ($2 is not executable; default directory $3)'],
  [/^用户（(\d+)）$/g, 'Users ($1)'],
  [/^角色与权限（(\d+)）$/g, 'Roles & Permissions ($1)'],
  [/^(\d+) 个用户$/g, '$1 users'],
  [/^(\d+) 个角色$/g, '$1 roles'],
  [/^共 (\d+) 条/g, '$1 items'],
  [/^第 (\d+) 项/g, 'Item $1'],
  [/由 (\d+) 条日志（(\d+) 字符）/g, ''],
  [/共 (\d+) 条/g, '$1 items'],
  [/第 (\d+) \/ (\d+) 页 · 共 (\d+) 行/g, 'Page $1 / $2 · $3 rows'],
  [/第 (\d+) \/ (\d+) 页/g, 'Page $1 / $2'],
  [/共 (\d+) 行/g, '$1 rows'],
  [/第 (\d+) \/ \? 页 · 统计行数中…/g, 'Page $1 / ? · Counting rows…'],
  [/统计行数中…/g, 'Counting rows…'],
  [/行数统计失败/g, 'Row count failed'],
  [/^(\d+) 行$/g, '$1 rows'],
  [/^查询 (\d+)$/g, 'Query $1'],
  [/共 (\d+) 条匹配，已加载 (\d+) 条/g, '$1 matches, $2 loaded'],
  [/共 (\d+) 条（本页）/g, '$1 items (this page)'],
  [/（(\d+) 列）/g, ' ($1 columns)'],
  [/（(\d+) 行）/g, ' ($1 rows)'],
  [/(\d+) 个连接 · (\d+) 个标签 · PID (\d+)/g, '$1 connections · $2 tabs · PID $3'],
  [/(\d+) 个连接 · (\d+) 个标签/g, '$1 connections · $2 tabs'],
  [/当前连接：(.+)/g, 'Current connection: $1'],
  [/已切换连接：(.+)/g, 'Switched connection: $1'],
  [/已复制 (\d+) 条日志（(\d+) 字符）/g, 'Copied $1 logs ($2 chars)'],
  [/已复制 (.+?)（(\d+) 字符）/g, 'Copied $1 ($2 chars)'],
  [/已复制到剪贴板/g, 'Copied to clipboard'],
  [/已导出：(.+)/g, 'Exported: $1'],
  [/已创建表：(.+?)（(\d+) 列/g, 'Table created: $1 ($2 columns'],
  [/已创建表：(.+)/g, 'Table created: $1'],
  [/已删除触发器：(.+)/g, 'Trigger deleted: $1'],
  [/已创建触发器：(.+)/g, 'Trigger created: $1'],
  [/已启用触发器：(.+)/g, 'Trigger enabled: $1'],
  [/已禁用触发器：(.+)/g, 'Trigger disabled: $1'],
  [/已修改触发器：(.+)/g, 'Trigger updated: $1'],
  [/已复制 (\d+) 条/g, 'Copied $1 items'],
  [/(\d+) 个/g, '$1'],
  [/共 (\d+) 条/g, '$1 items'],
  [/第 (\d+) 行/g, 'Row $1'],
  [/还有 (\d+) 个，共 (\d+) 个对象/g, '($1 more, $2 objects total)'],
  [/显示更多…（还有 (\d+) 个，共 (\d+) 个对象）/g, 'Show more… ($1 more, $2 objects total)'],
  [/无权限：需要 (.+)/g, 'Permission denied: requires $1'],
  [/需要权限：(.+?)（已授权）/g, 'Requires permission: $1 (granted)'],
  [/需要 (.+?) 权限/g, 'Requires $1 permission'],
  [/当前为本地无认证模式/g, 'Local no-auth mode'],
  [/用户名或密码错误/g, 'Invalid username or password'],
  [/已连接/g, 'Connected'],
  [/已断开/g, 'Disconnected']
]

const SKIP_SELECTOR = 'input, textarea, pre, code, script, style, noscript, svg, td, .cell, .grid-cell, .tb-table, .mono, .sql, .ddl, .hljs, .cm-editor, .CodeMirror, [contenteditable="true"], [data-no-i18n]'
const ATTRS = ['placeholder', 'title', 'aria-label', 'alt', 'data-tooltip']

const textState = new Map()
const attrState = new Map()
let applying = false
let observer = null
let started = false

export function translateString(raw, force) {
  if (lang.value !== 'en') return raw
  const s = String(raw == null ? '' : raw)
  if (!s || !/[\u4e00-\u9fff]/.test(s)) return s
  const m = s.match(/^(\s*)([\s\S]*?)(\s*)$/)
  const lead = m ? m[1] : ''
  const body = m ? m[2] : s
  const tail = m ? m[3] : ''
  if (!body) return s
  if (Object.prototype.hasOwnProperty.call(EN, body)) return lead + EN[body] + tail
  // 带变量前缀的固定前缀词典（如「功能 · 12」）
  for (let i = PATTERNS.length - 1; i >= 0; i--) {
    const p = PATTERNS[i]
    if (!Array.isArray(p) || !(p[0] instanceof RegExp)) continue
    try {
      p[0].lastIndex = 0
      if (p[0].test(body)) {
        p[0].lastIndex = 0
        const out = body.replace(p[0], p[1])
        if (!/[\u4e00-\u9fff]/.test(out)) return lead + out + tail
      }
    } catch (e) {}
  }
  // 组合短语：长词优先替换（覆盖动态拼接文案）
  let out = body
  const keys = Object.keys(EN).filter(k => k.length >= 2 && /[\u4e00-\u9fff]/.test(k)).sort((a, b) => b.length - a.length)
  for (let i = 0; i < keys.length; i++) {
    const k = keys[i]
    if (out.indexOf(k) >= 0) {
      const v = EN[k]
      if (!v) { out = out.split(k).join(''); continue }
      out = out.split(k).join(v)
    }
  }
  out = out.replace(/\s{2,}/g, ' ').trim()
  return lead + out + tail
}

export function translateJobMessage(raw) {
  if (lang.value !== 'en') return String(raw == null ? '' : raw)
  const s = String(raw == null ? '' : raw)
  if (!s || !/[\u4e00-\u9fff]/.test(s)) return s
  if (Object.prototype.hasOwnProperty.call(EN, s)) return EN[s]
  for (let i = 0; i < PATTERNS.length; i++) {
    const p = PATTERNS[i]
    if (!Array.isArray(p) || !(p[0] instanceof RegExp)) continue
    try {
      p[0].lastIndex = 0
      if (p[0].test(s)) {
        p[0].lastIndex = 0
        const out = s.replace(p[0], p[1])
        if (!/[\u4e00-\u9fff]/.test(out)) return out
      }
    } catch (e) {}
  }
  return s
}

export function t(zh, en) {
  if (lang.value !== 'en') return zh
  if (en !== undefined) return en
  return translateString(zh)
}

function skipNode(node) {
  if (!node) return true
  const el = node.nodeType === 1 ? node : node.parentElement
  if (!el) return true
  if (el.closest && el.closest(SKIP_SELECTOR)) return true
  return false
}

function translateTextNode(node) {
  if (!node || node.nodeType !== 3 || skipNode(node)) return
  const cur = node.data
  const st = textState.get(node)
  if (st && cur === st.trans) return
  const orig = st && cur === st.orig ? st.orig : cur
  const trans = translateString(orig)
  textState.set(node, { orig, trans })
  if (trans !== cur) {
    const prev = applying; applying = true
    try { node.data = trans } finally { applying = prev }
  }
}

function translateAttrs(el) {
  if (!el || el.nodeType !== 1 || skipNode(el)) return
  let map = attrState.get(el)
  ATTRS.forEach(attr => {
    if (!el.hasAttribute || !el.hasAttribute(attr)) return
    const cur = el.getAttribute(attr)
    const prev = map && map[attr]
    if (prev && cur === prev.trans) return
    const orig = (prev && cur === prev.orig) ? prev.orig : cur
    const trans = translateString(orig)
    if (!map) { map = {}; attrState.set(el, map) }
    map[attr] = { orig, trans }
    if (!trans || trans === cur) return
    const old = applying; applying = true
    try { el.setAttribute(attr, trans) } finally { applying = old }
  })
}

function walk(root) {
  if (!root) return
  if (root.nodeType === 3) { translateTextNode(root); return }
  if (root.nodeType !== 1 && root.nodeType !== 9 && root.nodeType !== 11) return
  if (root.nodeType === 1) {
    translateAttrs(root)
    if (skipNode(root)) return
  }
  const walker = document.createTreeWalker(root, NodeFilter.SHOW_TEXT | NodeFilter.SHOW_ELEMENT, null)
  let n = walker.nextNode()
  while (n) {
    if (n.nodeType === 3) translateTextNode(n)
    else translateAttrs(n)
    n = walker.nextNode()
  }
}

function restoreAll() {
  const old = applying; applying = true
  try {
    textState.forEach((st, node) => {
      if (node.isConnected) { try { node.data = st.orig } catch (e) {} }
    })
    attrState.forEach((map, el) => {
      if (!el.isConnected) return
      Object.keys(map).forEach(attr => {
        try { if (el.getAttribute(attr) === map[attr].trans) el.setAttribute(attr, map[attr].orig) } catch (e) {}
      })
    })
  } finally { applying = old }
}

function onMutations(muts) {
  if (applying || lang.value !== 'en') return
  muts.forEach(m => {
    if (m.type === 'childList') {
      m.addedNodes.forEach(n => { if (n.nodeType === 1 || n.nodeType === 3) walk(n) })
      if (m.target && m.target.nodeType === 3) translateTextNode(m.target)
    } else if (m.type === 'characterData') {
      translateTextNode(m.target)
    } else if (m.type === 'attributes') {
      translateAttrs(m.target)
    }
  })
}

export function startI18nDom() {
  syncDocument()
  if (started || typeof document === 'undefined') return
  started = true
  watch(lang, () => {
    syncDocument()
    if (lang.value === 'zh') restoreAll()
    else walk(document.body)
  })
  if (typeof MutationObserver !== 'undefined' && document.body) {
    observer = new MutationObserver(onMutations)
    observer.observe(document.body, {
      subtree: true, childList: true, characterData: true,
      attributes: true, attributeFilter: ATTRS
    })
  }
  if (lang.value === 'en') walk(document.body)
}

export default { lang, t, getLang, setLang, toggleLang, translateString, translateJobMessage, startI18nDom, isEn }
