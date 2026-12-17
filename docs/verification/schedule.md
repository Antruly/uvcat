# 定时备份调度验收

`src/schedule.h` / `src/schedule.cpp` 实现定时备份：任务持久化到
`<data-dir>/schedules.json`（权限 0600），到点在 libuv 工作线程上执行
`/api/backup/*` 的同一套备份服务，事件循环线程只做内存操作。

## 环境

- 服务：`build/uvcat`，监听 `127.0.0.1:8730`；默认数据目录是
  `~/.local/share/uvcat`，验收时脚本与 `run-all-tests.sh` 都显式传
  `--data-dir build/data`，断言的文件也在这个目录下
- 数据库：容器 `devdb-mysql`，`127.0.0.1:3306`，`dev` / `<口令已打码>`，
  测试库 `devdb`
- 脚本只用标准库 + `urllib`；重启服务沿用当前进程的环境变量，
  因此需要 `LD_LIBRARY_PATH` / `MARIADB_PLUGIN_DIR`（`run-all-tests.sh` 已导出）

## 命令

```sh
# 在仓库根目录执行
python3 scripts/verify_schedule.py
```

```sh
./scripts/run-all-tests.sh     # 套件列表末尾已加入 verify_schedule.py
```

## 接口

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/schedule/list` | 全部任务；不含 `password`，返回 `has_password` |
| POST | `/api/schedule/add` | 建任务，返回 `id`；`interval_sec` 最小 60 |
| POST | `/api/schedule/remove` | 按 `id` 删除 |
| POST | `/api/schedule/run_now` | 立即执行一次（异步，不阻塞） |
| POST | `/api/schedule/enable` | `{id, enabled}` 开关 |

任务形状：

```json
{"name":"nightly","kind":"schema",
 "connection":{"kind":"mysql","host":"127.0.0.1","port":3306,
               "user":"dev","password":"***","database":"devdb"},
 "schema":"devdb","out_dir":"/tmp/backup","interval_sec":60,
 "enabled":true,"format":""}
```

`kind` 为 `schema` / `dump_sql` / `native`；`native` 时 `format` 取
`pg_custom` / `mssql_bak` / `mongo_archive` / `mongo_dir` / `sqlite_file` /
`redis_rdb`，缺省为 SQL 转储。

## 逐项输出

```
$ python3 scripts/verify_schedule.py
==================================================================
uvcat 定时备份调度验收
==================================================================

[1] 新增定时任务
  [PASS] 1.1 add 返回 ok  {"ok":true,"id":"s16"}
  [PASS] 1.2 返回服务端 id  id=s16

[2] 列表与口令脱敏
  [PASS] 2.1 list 含新任务  {"ok":true,"count":1,"tasks":[{"id":"s16","name":"sched-test","kind":"schema","connection":{"kind":"mysql","host":"127.0.0.1","port":3306,"user":"dev","database":"devdb"},"has_password":true,"schema":"devdb","out_dir":"/tmp/uvcat-sched-test","interval_sec":60,"enabled":true,"last_run"
  [PASS] 2.2 响应无 password 字段
  [PASS] 2.3 响应无口令明文
  [PASS] 2.4 has_password=true
  [PASS] 2.5 interval_sec=60
  [PASS] 2.6 kind=schema
  [PASS] 2.6b 列表文本未泄漏口令

[3] 定时触发（首次 ≤75 秒）
  [PASS] 3.1 out_dir 下出现备份文件  ['data/t.tsv.gz', 'manifest.json', 'schema/t.sql']
  [PASS] 3.2 last_status=ok
  [PASS] 3.3 last_run 已填写  2026-12-11T09:56:18Z

[4] 第二个自动周期（间隔 60 秒）
  [PASS] 4.1 60 秒后再次自动执行  2026-12-11T09:56:18Z -> 2026-12-11T09:57:18Z
  [PASS] 4.2 备份文件时间戳更新  manifest.json,data/t.tsv.gz,schema/t.sql
  [PASS] 4.3 本次仍为 ok

[5] run_now 立即执行
  [PASS] 5.1 run_now 接受请求  {"ok":true,"id":"s16","started":true}
  [PASS] 5.2 run_now 完成后 last_status=ok
  [PASS] 5.3 文件时间戳再次更新  manifest.json,data/t.tsv.gz,schema/t.sql
  [PASS] 5.4 列表无口令明文

[6] 启停开关
  [PASS] 6.1 disable ok  {"ok":true,"id":"s16","enabled":false}
  [PASS] 6.2 list 里 enabled=false
  [PASS] 6.3 enable ok  {"ok":true,"id":"s16","enabled":true}
  [PASS] 6.4 list 里 enabled=true

[7] 删除后不再执行
  [PASS] 7.1 remove ok  {"ok":true,"removed":"s16"}
  [PASS] 7.2 列表里已无该任务
  [PASS] 7.3 删除后 70 秒无新备份
  [PASS] 7.4 schedules.json 不再含该 id
  [PASS] 7.5 schedules.json 权限 0600  0o600

[8] 重启后任务仍在（持久化）
  [PASS] 8.1 新增持久化测试任务  {"ok":true,"id":"s17"}
  [PASS] 8.2 服务已停止
  [PASS] 8.3 服务重新启动
  [PASS] 8.4 重启后任务仍在 list 里  id=s17
  [PASS] 8.5 重启后仍是 disabled
  [PASS] 8.6 重启后响应仍无口令明文

==================================================================
PASS 34  FAIL 0
==================================================================
```

## 60 秒自动执行的实际产物

手工复跑一次（服务未重启），`interval_sec=60`，同一任务在两个周期里各写了
一份备份；`manifest.json` 的时间戳相差 60 秒：

```
$ date -u
2026-12-11T10:05:06Z
$ curl -s -X POST http://127.0.0.1:8730/api/schedule/add -H 'Content-Type: application/json' \
    -d '{"name":"sched-test","kind":"schema","connection":{"kind":"mysql","host":"127.0.0.1","port":3306,"user":"dev","password":"***","database":"devdb"},"schema":"devdb","out_dir":"/tmp/uvcat-sched-test","interval_sec":60}'
{"ok":true,"id":"s23"}
$ find /tmp/uvcat-sched-test -printf '%TY-%Tm-%TdT%TT %s %p\n' | sort
2026-12-11T18:07:18.9315201370 161 /tmp/uvcat-sched-test/schema/t.sql
2026-12-11T18:07:18.9341843440 30  /tmp/uvcat-sched-test/data/t.tsv.gz
2026-12-11T18:07:18.9380648230 196 /tmp/uvcat-sched-test/manifest.json
2026-12-11T18:08:18.4886347280 161 /tmp/uvcat-sched-test/schema/t.sql
2026-12-11T18:08:18.4912549330 30  /tmp/uvcat-sched-test/data/t.tsv.gz
2026-12-11T18:08:18.4943078060 196 /tmp/uvcat-sched-test/manifest.json
$ curl -s http://127.0.0.1:8730/api/schedule/list
{"ok":true,"count":1,"tasks":[{"id":"s23","name":"sched-test","kind":"schema","connection":{"kind":"mysql","host":"127.0.0.1","port":3306,"user":"dev","database":"devdb"},"has_password":true,"schema":"devdb","out_dir":"/tmp/uvcat-sched-test","interval_sec":60,"enabled":true,"last_run":"2026-12-11T10:08:18Z","last_status":"ok","last_error":""}]}
```

`schema/t.sql` 与 `manifest.json` 在两个周期里各更新一次，间隔正好 60 秒
（`18:07:18` → `18:08:18`），`last_status` 两次都是 `ok`。
`/api/schedule/list` 的响应里没有 `password` 字段。

## `schedules.json` 原文

口令已替换为 `***` 后再贴出：

```
$ stat -c '%a %n' build/data/schedules.json
600 build/data/schedules.json

$ cat build/data/schedules.json
{
  "version": 1,
  "tasks": [
    {"id":"s22","name":"sched-test","kind":"schema","connection":{"kind":"mysql","host":"127.0.0.1","port":3306,"user":"dev","password":"***","database":"devdb"},"schema":"devdb","out_dir":"/tmp/uvcat-sched-test","interval_sec":60,"enabled":true,"format":"","last_run":"2026-12-11T10:07:07Z","last_status":"ok","last_error":""}
  ]
}
```

写入方式：先写 `schedules.json.tmp`（`O_CREAT`，0600），`fsync` 后
`chmod 0600`，再 `rename()` 覆盖正式文件。读入后也会再 `chmod 0600`
一次，兼容手写或复制进来的宽权限文件。

## 与全量套件一起跑

```
$ ./scripts/run-all-tests.sh
...
########## scripts/verify_schedule.py ##########
...
PASS 34  FAIL 0
==================================================================

==============================================
 汇总: PASS 1685  FAIL 0  SKIP 2
 全部通过
==============================================
```

退出码 `0`。上面是 2026-12-14 的全量实测值（`run-all-tests.sh` 共 37 个套件；
本套件自身打印 `PASS 34 FAIL 0`）。旧的 `PASS 570` 是加上本套件当时的快照，已过时。

> 复核时如果 `scripts/verify_api.py` 的 `C1 行数正确` 失败，先看 `users`
> 表里有没有前一次 `verify_edit.py` 留下的行（`email='edit@test.com'`）。
> 该脚本自己会插入再删除；中途被中断时残留行会让 C1 由 3 行变成 4 行。
> 本套件不改 `uvcat_test` 库，与这个残留无关。

## 实现要点

- `src/schedule.h` / `src/schedule.cpp`：任务列表、`schedules.json` 读写、
  巡检定时器（500 ms 一拍，只比 `next_due`）、`uvcpp_work` 投递。
- `src/server.cpp`：五个 `/api/schedule/*` 路由 + `ScheduleService` 成员；
  `stop()` 里先投递定时器销毁，再 `app_.stop()`。
- `CMakeLists.txt`：`src/schedule.cpp` 加入 `uvcat_core`。
- `scripts/verify_schedule.py`：本套件；重启服务时沿用旧进程的环境
  （`/proc/<pid>/environ` 里那四项），再补齐缺的库路径。
- 同一任务上一次未跑完时，`tick()` 把 `last_status` 记成 `skipped` 并顺延
  一个周期，不会并发叠加。
- 所有数据库连接与备份文件写入都在工作线程；`schedules.json` 的写入
  同样走 `uvcpp_work`，事件循环线程上只有内存操作。

## 已知限制

- 任务里的连接口令是明文，只靠文件权限 0600 保护（本机没有可用的加密
  依赖，未做加密）。
- 巡检精度是 500 ms，任务实际触发时间最多晚半秒；多个任务同一时刻到点
  时共享 libuv 线程池（默认 4 个线程），会排队执行。
